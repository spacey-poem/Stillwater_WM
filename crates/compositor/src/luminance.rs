//! The picture level of the primary output for the plugin (adaptive
//! brightness, the Backlight page): at most every `interval_ms`, the frame
//! just drawn is rendered offscreen, halved repeatedly (each pass an exact
//! 2:1 average, so every pixel counts) until it fits 64×64, read back
//! (a few KB) and turned into linear luminance per cell.

use std::time::{Duration, Instant};

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::damage::OutputDamageTracker;
use smithay::backend::renderer::element::{Element, Kind};
use smithay::backend::renderer::gles::{GlesMapping, GlesRenderer, GlesTexture};
use smithay::backend::renderer::{Bind, ExportMem, Frame, Offscreen, Renderer};
use smithay::output::Output;
use smithay::utils::{Buffer, Physical, Rectangle, Scale, Size, Transform};

use crate::render::{OutputElement, CLEAR_COLOR};

const MAX_SIDE: i32 = 64;

/// A reduced frame: `w`×`h` cells of linear luminance (0..1), row-major
/// from the top-left, covering the output's physical `out_w`×`out_h`.
pub struct Grid {
    pub cells: Vec<f32>,
    pub w: u32,
    pub h: u32,
    pub out_w: u32,
    pub out_h: u32,
}

#[derive(Default)]
pub struct Luminance {
    /// 0: off.
    pub interval_ms: u32,
    last: Option<Instant>,
    /// The newest grid, for the plugin (taken after the frame).
    pub grid: Option<Grid>,
    /// Kept between samples: the full-size frame with its own damage
    /// tracker (only what changed since the last sample is drawn again),
    /// the halving chain, and the last sample's readback, mapped at the
    /// next one so the GPU is never waited on.
    reducer: Option<Reducer>,
}

struct Reducer {
    full: Size<i32, Physical>,
    scale: Scale<f64>,
    target: GlesTexture,
    tracker: OutputDamageTracker,
    /// Rendered into `target` at least once (its contents are the last
    /// frame: age 1).
    drawn: bool,
    chain: Vec<GlesTexture>,
    pending: Option<(GlesMapping, i32, i32)>,
}

impl Luminance {
    /// After the primary output's frame: a new grid if one is due. Not
    /// while something on screen is moving (`moving`): each sample draws
    /// the frame a second time, offscreen, and a motion changes nearly every
    /// pixel, so a sample mid-motion costs a whole extra frame for a picture
    /// that's gone a moment later. The first frame at rest takes the one
    /// that came due meanwhile.
    pub fn sample(&mut self, renderer: &mut GlesRenderer, output: &Output, elements: &[OutputElement], moving: bool) {
        if self.interval_ms == 0 {
            self.reducer = None;
            return;
        }
        if moving {
            return;
        }
        if self.last.is_some_and(|t| t.elapsed() < Duration::from_millis(self.interval_ms as u64)) {
            return;
        }
        self.last = Some(Instant::now());
        match reduce(renderer, &mut self.reducer, output, elements) {
            Ok(Some(grid)) => self.grid = Some(grid),
            Ok(None) => {}
            Err(err) => {
                self.reducer = None;
                tracing::debug!("luminance: {err}");
            }
        }
    }
}

fn srgb_to_linear(c: u8) -> f32 {
    let c = c as f32 / 255.0;
    if c <= 0.04045 {
        c / 12.92
    } else {
        ((c + 0.055) / 1.055).powf(2.4)
    }
}

/// Draws the frame into the reducer's target, halves it and starts its
/// readback; the grid returned is the previous sample's (one interval
/// late), None the first time.
fn reduce(renderer: &mut GlesRenderer, slot: &mut Option<Reducer>, output: &Output, elements: &[OutputElement]) -> Result<Option<Grid>, String> {
    let full: Size<i32, Physical> = output.current_mode().map(|m| output.current_transform().transform_size(m.size)).unwrap_or_default();
    if full.w <= 0 || full.h <= 0 {
        return Err("no mode".into());
    }
    let scale = Scale::from(output.current_scale().fractional_scale());
    if slot.as_ref().is_none_or(|r| r.full != full || r.scale != scale) {
        let target: GlesTexture = renderer.create_buffer(Fourcc::Abgr8888, Size::<i32, Buffer>::from((full.w, full.h))).map_err(|e| format!("{e:?}"))?;
        let mut chain = Vec::new();
        let (mut w, mut h) = (full.w, full.h);
        while w > MAX_SIDE || h > MAX_SIDE {
            (w, h) = ((w / 2).max(1), (h / 2).max(1));
            chain.push(renderer.create_buffer(Fourcc::Abgr8888, Size::<i32, Buffer>::from((w, h))).map_err(|e| format!("{e:?}"))?);
        }
        let tracker = OutputDamageTracker::new(full, scale, Transform::Normal);
        *slot = Some(Reducer { full, scale, target, tracker, drawn: false, chain, pending: None });
    }
    let r = slot.as_mut().unwrap();
    // The last sample's readback has had an interval to land.
    let grid = match r.pending.take() {
        Some((mapping, w, h)) => {
            let px = renderer.map_texture(&mapping).map_err(|e| format!("map: {e:?}"))?;
            let mut cells = Vec::with_capacity((w * h) as usize);
            for p in px.chunks_exact(4).take((w * h) as usize) {
                cells.push(0.2126 * srgb_to_linear(p[0]) + 0.7152 * srgb_to_linear(p[1]) + 0.0722 * srgb_to_linear(p[2]));
            }
            Some(Grid { cells, w: w as u32, h: h as u32, out_w: full.w as u32, out_h: full.h as u32 })
        }
        None => None,
    };
    // The frame as drawn (without the pointer): only what changed since
    // the last sample is drawn again.
    let els: Vec<&OutputElement> = elements.iter().filter(|e| e.kind() != Kind::Cursor).collect();
    {
        let mut fb = renderer.bind(&mut r.target).map_err(|e| format!("bind: {e:?}"))?;
        let age = if r.drawn { 1 } else { 0 };
        r.tracker.render_output(renderer, &mut fb, age, &els, CLEAR_COLOR).map_err(|e| format!("render: {e:?}"))?;
        r.drawn = true;
    }
    let (mut w, mut h) = (full.w, full.h);
    for i in 0..r.chain.len() {
        let (nw, nh) = ((w / 2).max(1), (h / 2).max(1));
        let (done, rest) = r.chain.split_at_mut(i);
        let from = done.last().unwrap_or(&r.target);
        let next = &mut rest[0];
        {
            let mut fb = renderer.bind(next).map_err(|e| format!("bind: {e:?}"))?;
            let dst = Rectangle::<i32, Physical>::from_size((nw, nh).into());
            let mut frame = renderer.render(&mut fb, (nw, nh).into(), Transform::Normal).map_err(|e| format!("frame: {e:?}"))?;
            frame
                .render_texture_from_to(from, Rectangle::from_size((w as f64, h as f64).into()), dst, &[dst], &[], Transform::Normal, 1.0, None, &[])
                .map_err(|e| format!("halve: {e:?}"))?;
            let _ = frame.finish().map_err(|e| format!("finish: {e:?}"))?;
        }
        (w, h) = (nw, nh);
    }
    let last = r.chain.last_mut().unwrap_or(&mut r.target);
    let mapping = {
        let fb = renderer.bind(last).map_err(|e| format!("bind: {e:?}"))?;
        renderer.copy_framebuffer(&fb, Rectangle::from_size((w, h).into()), Fourcc::Abgr8888).map_err(|e| format!("readback: {e:?}"))?
    };
    r.pending = Some((mapping, w, h));
    Ok(grid)
}
