//! A compose canvas (MS_NODE_CANVAS with canvas_backdrop, the xp stage):
//! the sharp capture of what is under it, handed to the plugin's
//! canvas_compose as a GL texture, redone only when damage reaches it.

use smithay::backend::renderer::element::Element;
use smithay::backend::renderer::gles::{ffi, GlesRenderer, GlesTexture};
use smithay::backend::renderer::Texture;
use smithay::utils::{Buffer, Physical, Rectangle, Scale, Size};

use super::blur::{bucket, damaged_within, Signature, TexturePool};
use super::blur_trace;
use super::OutputElement;

/// A compose canvas as the frame being built has it: what its plugin draws
/// into (the canvas's own texture) and what it asked to draw from.
pub struct ComposeReq {
    pub node: u64,
    pub fbo: u32,
    pub tex: GlesTexture,
    /// Names the texture (a new one is drawn whole).
    pub serial: u64,
    /// Texture px.
    pub size: (i32, i32),
    /// Where the canvas is on the output.
    pub rect: Rectangle<i32, Physical>,
    /// What canvas_paint (the recording) changed, as Canvas keeps it.
    pub generation: u64,
    pub history: std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
    /// canvas_backdrop(): texture px that need what's below, and the reach.
    pub extent: [i32; 4],
    pub margin: i32,
}

/// A compose canvas's state between frames: the sharp capture of what is
/// under it (handed to the plugin as a GL texture, no copy), and what the
/// plugin's canvas_compose drew, for the element's damage.
#[derive(Default)]
pub struct ComposeLayer {
    capture: Option<GlesTexture>,
    region: Option<Rectangle<i32, Physical>>,
    signature: Signature,
    /// The canvas texture and the recording last drawn.
    tex_serial: u64,
    content_gen: u64,
    drawn: bool,
    /// As Canvas's: bumped by every compose, with the rects it drew.
    pub generation: u64,
    pub history: std::collections::VecDeque<(u64, Vec<[i32; 4]>)>,
    /// The last update captured the backdrop again (for the blur boxes overlay).
    pub backdrop_redone: bool,
}

impl ComposeLayer {
    /// The backdrop's capture region (screen, physical; None: no backdrop).
    pub fn backdrop_region(&self) -> Option<Rectangle<i32, Physical>> {
        self.region
    }

    /// Has the plugin draw the canvas if its recording changed or what is
    /// under its extent did: one damage set, the recording's rects and, for
    /// a new backdrop, the extent. Some(true): drawn; Some(false): what the
    /// texture holds still stands; None: it could not be drawn (hide it).
    pub fn update(
        &mut self,
        renderer: &mut GlesRenderer,
        req: &ComposeReq,
        out_size: Size<i32, Physical>,
        below: &[&OutputElement],
        scale: f64,
        compose: (crate::plugin::ComposeFn, *mut std::ffi::c_void),
        pool: &mut TexturePool,
    ) -> Option<bool> {
        use crate::plugin::abi::{MsCanvasBackdrop, MsCanvasTarget, MsRect, MsTexture};
        let (w, h) = req.size;
        if w <= 0 || h <= 0 || req.rect.size.w <= 0 || req.rect.size.h <= 0 {
            return None;
        }
        // Canvas px to output px (1 unless the plugin sized it otherwise).
        let kx = req.rect.size.w as f64 / w as f64;
        let ky = req.rect.size.h as f64 / h as f64;
        let [ex, ey, ew, eh] = req.extent;
        let m = req.margin as f64;
        let x0 = req.rect.loc.x + ((ex as f64 - m) * kx).floor() as i32;
        let y0 = req.rect.loc.y + ((ey as f64 - m) * ky).floor() as i32;
        let x1 = req.rect.loc.x + (((ex + ew) as f64 + m) * kx).ceil() as i32;
        let y1 = req.rect.loc.y + (((ey + eh) as f64 + m) * ky).ceil() as i32;
        let region = (ew > 0 && eh > 0)
            .then(|| Rectangle::<i32, Physical>::new((x0, y0).into(), (x1 - x0, y1 - y0).into()).intersection(Rectangle::from_size(out_size)))
            .flatten();
        let sc = Scale::from(scale);
        let reaching: Vec<(&OutputElement, Rectangle<i32, Physical>)> = match region {
            Some(region) => below
                .iter()
                .filter_map(|e| {
                    let g = e.geometry(sc);
                    g.overlaps(region).then_some((*e, g))
                })
                .collect(),
            None => Vec::new(),
        };
        let signature: Signature = reaching.iter().map(|(e, g)| (e.id().clone(), e.current_commit(), *g)).collect();
        let fresh = !self.drawn || self.tex_serial != req.serial;
        self.backdrop_redone = false;
        let backdrop_changed = match region {
            Some(region) => self.capture.is_none() || self.region != Some(region) || damaged_within(&self.signature, &reaching, sc, &[region]),
            None => self.region.is_some(),
        };
        // What the recording changed since the last compose; a gap in the
        // history (or a new texture): everything.
        let reaches = !fresh && self.content_gen > 0 && (req.generation == self.content_gen || req.history.front().is_some_and(|(g, _)| *g <= self.content_gen + 1));
        let mut rects: Vec<[i32; 4]> = Vec::new();
        let whole = !reaches;
        if reaches {
            for (_, paint) in req.history.iter().filter(|(g, _)| *g > self.content_gen) {
                rects.extend(paint.iter().copied());
            }
            if backdrop_changed {
                let cx0 = ex.clamp(0, w);
                let cy0 = ey.clamp(0, h);
                let cx1 = (ex + ew).clamp(0, w);
                let cy1 = (ey + eh).clamp(0, h);
                if cx1 > cx0 && cy1 > cy0 {
                    rects.push([cx0, cy0, cx1 - cx0, cy1 - cy0]);
                }
            }
            if rects.is_empty() {
                self.signature = signature;
                self.content_gen = req.generation;
                return Some(false);
            }
        } else {
            rects.push([0, 0, w, h]);
        }
        // The backdrop: drawn into a pooled texture at the output's own
        // resolution (all the filtering is the plugin's).
        let mut used = Size::<i32, Buffer>::from((0, 0));
        if let Some(region) = region {
            used = Size::from((region.size.w.max(1), region.size.h.max(1)));
            if backdrop_changed {
                let fits = self.capture.as_ref().map(|t| t.size()).is_some_and(|ts| {
                    let b = bucket(used);
                    ts.w >= used.w && ts.h >= used.h && (ts.w as i64 * ts.h as i64) <= 2 * (b.w as i64 * b.h as i64)
                });
                if !fits {
                    if let Some(old) = self.capture.take() {
                        pool.release(old);
                    }
                    self.capture = pool.acquire(renderer, bucket(used));
                }
                let capture = self.capture.as_mut()?;
                super::blur::capture(renderer, capture, region, 1.0, below, scale, None)?;
            }
        } else if let Some(old) = self.capture.take() {
            pool.release(old);
        }
        let backdrop = match (region, self.capture.as_ref()) {
            (Some(region), Some(t)) => {
                let ts = t.size();
                MsCanvasBackdrop {
                    texture: MsTexture { texture: t.tex_id(), format: ffi::RGBA8, width: ts.w, height: ts.h, reserved: [0; 2] },
                    rect: MsRect {
                        x: ((region.loc.x - req.rect.loc.x) as f64 / kx).round() as i32,
                        y: ((region.loc.y - req.rect.loc.y) as f64 / ky).round() as i32,
                        w: (region.size.w as f64 / kx).round() as i32,
                        h: (region.size.h as f64 / ky).round() as i32,
                    },
                    used_w: used.w,
                    used_h: used.h,
                    changed: backdrop_changed as u32,
                    reserved: 0,
                }
            }
            _ => MsCanvasBackdrop::default(),
        };
        let damage: Vec<MsRect> = rects.iter().map(|r| MsRect { x: r[0], y: r[1], w: r[2], h: r[3] }).collect();
        let target = MsCanvasTarget {
            fbo: req.fbo,
            texture: req.tex.tex_id(),
            format: ffi::RGBA8,
            fresh: fresh as u32,
            width: w,
            height: h,
            ndamage: damage.len() as u32,
            reserved: 0,
            damage: damage.as_ptr(),
            wait_sync: 0,
        };
        let _ = renderer.with_context(|gl| unsafe {
            gl.BindFramebuffer(ffi::FRAMEBUFFER, req.fbo);
            gl.Viewport(0, 0, w, h);
            gl.Disable(ffi::SCISSOR_TEST);
        });
        let t0 = super::drawstats::thread_cpu();
        let (f, this) = compose;
        let mut t = blur_trace::scope("plugin compose", String::new);
        t.rect(region.unwrap_or(req.rect));
        t.outcome(if backdrop_changed { "backdrop" } else if whole { "whole" } else { "redraw" });
        let ok = unsafe { f(this, req.node, &target, &backdrop) };
        drop(t);
        let t1 = super::drawstats::thread_cpu();
        let _ = renderer.with_context(|gl| unsafe { crate::plugin::reset_gl(gl) });
        super::drawstats::canvas_paint_time(t1 - t0, super::drawstats::thread_cpu() - t1);
        if ok == 0 {
            self.drawn = false;
            return None;
        }
        self.drawn = true;
        self.backdrop_redone = backdrop_changed;
        self.tex_serial = req.serial;
        self.content_gen = req.generation;
        self.region = region;
        self.signature = signature;
        self.generation += 1;
        if whole {
            self.history.clear();
        }
        self.history.push_back((self.generation, rects));
        while self.history.len() > crate::scene::CANVAS_HISTORY {
            self.history.pop_front();
        }
        tracing::debug!(target: "compose", "canvas {} composed: backdrop {} whole {}", req.node, backdrop_changed, whole);
        Some(true)
    }

    /// The texture was drawn by another frame: the next update draws it whole.
    pub fn invalidate(&mut self) {
        self.drawn = false;
    }

    pub fn recycle(&mut self, pool: &mut TexturePool) {
        if let Some(old) = self.capture.take() {
            pool.release(old);
        }
    }
}
