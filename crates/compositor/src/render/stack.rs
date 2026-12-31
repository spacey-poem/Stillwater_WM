//! A stack of windows lying over one another (the floating arrangement; plugin
//! `roles/floating.cpp`): glass seen through glass, and shadows on several heights.
//!
//! The plugin gives every window of the workspace a height of its own between the desktop and the
//! window level, evenly spaced, the active one on top. From those heights alone this file knows the
//! stacks (`Stacks::of`), one per workspace in view; with one height (tiled windows) nothing here is used.
//!
//! Glass (MS_MATERIAL_STACK): each window has a `StackPicture`, what lies below it, blurred: the
//! desktop picture with the lower windows (blurred in camera space, `WindowPicture`) laid over it.
//! It is made again only where something below changed, and blurred again only as far as that
//! reaches. The window crops it. The first time it leaves what its picture covers, the picture is
//! made for the whole workspace: from then on the window is dragged about with no blur at all.
//! With nothing below, a window reads the desktop picture as a tiled one does.
//!
//! Shadows (`Patches`): the shadow of a rounded box is the same round every corner and along every
//! edge, so it is drawn once into a small picture (the box as small as its corners allow) and
//! stretched from its middle over a box of any size: a nine-patch. One picture holds the shadow at
//! each height difference the caster has below it: the desktop's and one per window (four to a
//! picture's channels, two pages at most). Which height falls where is decided as it is drawn, so
//! windows moving, being resized or changing places draw no shadow anew; they are shared by all
//! windows of a height. (The older way, render/shadow_cache.rs, bakes the receivers' boxes in and is
//! made anew whenever one moves against another.)
//!
//! With more than OUTLINE_ABOVE windows the heights are too close for a shadow to part them: each
//! then has a dark line round it too, drawn with its shadow.
//!
//! In C++ terms: `StackPicture` is a member of each window's effect state, `Patches` one
//! std::unordered_map from a shadow's numbers to a texture.

use std::collections::HashMap;

use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture, Uniform};
use smithay::backend::renderer::{Bind, Color32F, Frame, Renderer, Texture};
use smithay::utils::{Buffer, Physical, Point, Rectangle, Size, Transform};

use super::windows_damage::WindowsDamage;
use super::*;

type Rect = Rectangle<i32, Physical>;

/// More windows than this: a dark line round each.
const OUTLINE_ABOVE: usize = 4;
/// That line: logical px, darkness.
const OUTLINE: (f32, f32) = (1.0, 0.42);
/// Heights a window's own parts (its titlebar's nodes) are within.
pub const SAME: f32 = 0.005;
/// Windows, from the top, with a picture of what is below them; the ones deeper see the desktop.
const MAX_PICTURES: usize = 12;
/// Receivers and heights (the desktop's too) one shadow tells apart.
pub const MAX_STACK_RECEIVERS: usize = 7;
const MAX_LEVELS: usize = 8;
/// Shadow pictures kept.
const MAX_PATCHES: usize = 48;

/// The heights of one workspace's windows at or under the window level, lowest first.
#[derive(Default, Clone, PartialEq, Debug)]
pub struct Stack {
    pub heights: Vec<f32>,
}

/// The stack of each workspace in view, with its workspace index and where that is on the screen.
#[derive(Default)]
pub struct Stacks(Vec<(usize, [f32; 4], Stack)>);

impl Stacks {
    pub fn of(scene: &[Entry], wm: &Wm, window_z: f32) -> Stacks {
        let mut found: Vec<(usize, Vec<f32>, bool)> = Vec::new();
        for e in scene {
            let What::Window(id) = e.what else { continue };
            if e.z <= 0.0 || e.z > window_z + SAME || e.alpha <= 0.004 {
                continue;
            }
            let Some(ws) = wm.get(id).map(|w| w.ws) else { continue };
            let is_stack = e.material == crate::scene::Material::Stack;
            match found.iter_mut().find(|(k, _, _)| *k == ws) {
                Some((_, h, s)) => {
                    h.push(e.z);
                    *s |= is_stack;
                }
                None => found.push((ws, vec![e.z], is_stack)),
            }
        }
        let screen = [0.0, 0.0, wm.output.size.w as f32, wm.output.size.h as f32];
        Stacks(
            found
                .into_iter()
                .map(|(ws, h, has_stack_mat)| (ws, wm.to_screen(ws, screen), Stack::from(h), has_stack_mat))
                .filter(|(_, _, s, has_stack_mat)| s.on() || (*has_stack_mat && !s.heights.is_empty()))
                .map(|(ws, rect, s, _)| (ws, rect, s))
                .collect(),
        )
    }

    /// The workspace and stack a box is over (its middle in that workspace, else the nearest).
    pub fn ws_at(&self, r: [f32; 4]) -> Option<(usize, &Stack)> {
        let (x, y) = (r[0] + r[2] / 2.0, r[1] + r[3] / 2.0);
        let far = |b: &[f32; 4]| (b[0] - x).max(x - b[0] - b[2]).max(0.0) + (b[1] - y).max(y - b[1] - b[3]).max(0.0);
        self.0.iter().min_by(|a, b| far(&a.1).total_cmp(&far(&b.1))).map(|(ws, _, s)| (*ws, s))
    }

    /// The one a box is over (its middle in that workspace, else the nearest); none: an empty one.
    pub fn at(&self, r: [f32; 4]) -> &Stack {
        static NONE: Stack = Stack { heights: Vec::new() };
        self.ws_at(r).map_or(&NONE, |(_, s)| s)
    }
}

impl From<Vec<f32>> for Stack {
    fn from(mut h: Vec<f32>) -> Stack {
        h.sort_by(f32::total_cmp);
        h.dedup_by(|a, b| (*a - *b).abs() < SAME);
        Stack { heights: h }
    }
}

impl Stack {
    /// Windows lie over one another.
    pub fn on(&self) -> bool {
        self.heights.len() > 1
    }

    /// Whether something at `z` is one of its windows or a part of one.
    pub fn holds(&self, z: f32) -> bool {
        self.on() && z > 0.0 && z >= self.heights[0] - SAME && z <= self.heights[self.heights.len() - 1] + SAME
    }

    /// How many windows are above the one at `z`.
    fn above(&self, z: f32) -> usize {
        self.heights.iter().filter(|h| **h > z + SAME).count()
    }

    /// The line round a window: (px, darkness).
    fn outline(&self, z: f32) -> (f32, f32) {
        if self.heights.len() > OUTLINE_ABOVE && self.holds(z) { OUTLINE } else { (0.0, 0.0) }
    }
}

/// Receivers as a stack's shadow wants them: a window's own parts (its titlebar over its slab) are
/// one body, the largest, with the widest rim band among them.
pub fn merge_parts(found: Vec<(f32, Under)>) -> Vec<(f32, Under)> {
    let holds = |a: &Under, b: &Under| {
        (a.z - b.z).abs() < SAME
            && a.rect[0] <= b.rect[0] + 0.5
            && a.rect[1] <= b.rect[1] + 0.5
            && a.rect[0] + a.rect[2] >= b.rect[0] + b.rect[2] - 0.5
            && a.rect[1] + a.rect[3] >= b.rect[1] + b.rect[3] - 0.5
    };
    let mut out: Vec<(f32, Under)> = Vec::with_capacity(found.len());
    for (area, u) in found {
        if let Some((a, o)) = out.iter_mut().find(|(_, o)| holds(o, &u) || holds(&u, o)) {
            let (ri, ro) = (o.ring_in.max(u.ring_in), o.ring_out.max(u.ring_out));
            if !holds(o, &u) {
                (*a, *o) = (area, u);
            }
            (o.ring_in, o.ring_out) = (ri, ro);
        } else {
            out.push((area, u));
        }
    }
    out
}

// ---- what is below a window ----

/// Everything below one window, blurred.
pub struct StackPicture {
    windows: blur::WindowPicture,
    damage: WindowsDamage,
    /// The desktop with them over it: what the glass reads.
    both: Option<GlesTexture>,
    /// What that was laid from: the windows' serial, the desktop picture's, the camera's origin,
    /// the coverage; and the part of it laid.
    laid: Option<(u64, u64, Point<i32, Physical>, Rect, Rect)>,
    serial: u64,
    /// Where the last lay changed it (screen); None: anywhere.
    changed: Option<Rect>,
    /// Its part on screen, and whether it hides what is under it.
    region: Rect,
    opaque: bool,
    /// Something is below the window this frame, and the picture shows it.
    ready: bool,
    /// The crops at rest, kept through the overview (the window's glass, its bloom).
    at_rest: [Option<Rectangle<f64, Buffer>>; 2],
}

impl Default for StackPicture {
    fn default() -> Self {
        StackPicture {
            windows: blur::WindowPicture::in_parts(),
            damage: WindowsDamage::default(),
            both: None,
            laid: None,
            serial: 0,
            changed: None,
            region: Rect::default(),
            opaque: false,
            ready: false,
            at_rest: [None, None],
        }
    }
}

impl StackPicture {
    pub fn recycle(&mut self, pool: &mut blur::TexturePool) {
        self.windows.recycle(pool);
        if let Some(t) = self.both.take() {
            pool.release(t);
        }
        self.laid = None;
        self.ready = false;
    }

    fn crop(&self, area: Rect) -> Rectangle<f64, Buffer> {
        let f = blur::WINDOW_FACTOR;
        let o = area.loc - self.region.loc;
        Rectangle::new((o.x as f64 * f, o.y as f64 * f).into(), (area.size.w as f64 * f, area.size.h as f64 * f).into())
    }
}

/// A picture for the glass or the bloom of a window: its texture, serial, source, whether it is
/// opaque, and what changed in it since the last (screen; None: anything).
pub struct StackCrop {
    pub tex: GlesTexture,
    pub serial: u64,
    pub src: Rectangle<f64, Buffer>,
    pub opaque: bool,
    pub changed: Option<Rect>,
}

/// How far past a glass's box its bloom and lens read.
const PAD: i32 = 24;

impl Ctx<'_> {
    /// Brings the picture of what is below `g` up to date (once per frame and window). False: there
    /// is nothing below it (or no picture could be made): its glass is the desktop's.
    ///
    /// Elements strictly above all resting windows in a floating workspace (dragging windows,
    /// symbolics, minimize/restore/maximize flights) share one pre-blurred top-of-stack picture
    /// per workspace (`fx.top_stacks`), so they switch cleanly on frame 0 and share the blur.
    pub(super) fn stack_update(&mut self, g: &GlassLook) -> bool {
        let Some((ws, stack)) = self.stacks.ws_at(g.rect).map(|(ws, s)| (ws, s.clone())) else {
            if let Some(slot) = self.fx.slots.get_mut(&g.key) {
                slot.stack_ws = None;
            }
            return false;
        };
        if !self.wm.effects.blur || g.desktop || stack.heights.is_empty() {
            if let Some(slot) = self.fx.slots.get_mut(&g.key) {
                slot.stack_ws = None;
            }
            return false;
        }
        let is_top = g.at > self.window_z + SAME || g.at > stack.heights[stack.heights.len() - 1] + SAME;
        if !is_top && !stack.on() {
            if let Some(slot) = self.fx.slots.get_mut(&g.key) {
                slot.stack_ws = None;
            }
            return false;
        }
        let rest = self.slidebox_on();
        if !rest {
            // Zoomed out: what it was at rest, cropped as then.
            let ready = if is_top {
                self.fx.top_stacks.get(&ws).is_some_and(|s| s.ready && s.at_rest[0].is_some())
            } else {
                self.fx.slots.get(&g.key).and_then(|s| s.stack.as_ref()).is_some_and(|s| s.ready && s.at_rest[0].is_some())
            };
            if ready && is_top {
                self.fx.top_stacks_used.insert(ws);
                self.fx.slots.entry(g.key).or_default().stack_ws = Some(ws);
            }
            return ready;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return false };
        let above = if is_top { 0 } else { stack.above(g.at) };
        let (rect, _, _) = self.glass_geometry(g);
        let screen = Rect::from_size(self.out_size);
        if above >= MAX_PICTURES || !rect.overlaps(screen) || (!is_top && stack.heights[0] >= g.at - SAME) {
            let fx = &mut *self.fx;
            if let Some(slot) = fx.slots.get_mut(&g.key) {
                slot.stack_ws = None;
                if let Some(mut s) = slot.stack.take() {
                    s.recycle(&mut fx.tex_pool);
                }
            }
            return false;
        }
        // If another top-of-stack element already updated this workspace's shared picture this
        // frame, just point this slot at it and reuse it.
        if is_top && self.fx.top_stacks_used.contains(&ws) {
            let ready = self.fx.top_stacks.get(&ws).is_some_and(|s| s.ready);
            if ready {
                let fx = &mut *self.fx;
                let slot = fx.slots.entry(g.key).or_default();
                slot.stack_ws = Some(ws);
                if let Some(mut old) = slot.stack.take() {
                    old.recycle(&mut fx.tex_pool);
                }
            }
            return ready;
        }
        let Some((desk, desk_serial, opaque)) = self.fx.picture(false, false) else { return false };
        // What is below: the lower windows with their shadows, less their glass (the desktop shows
        // through them here, as through the windows in the bars' picture) and less their blooms,
        // which are lit anew as the window over them moves.
        let mut left_out = backdrop_ids(&self.fx.slots);
        left_out.extend(self.fx.slots.values().map(|s| s.rim.id().clone()));
        let cutoff = if is_top { self.stack_top_from } else { self.stack_from };
        let elements = windows_layer(&self.items, &left_out, self.desktop_end, Some(cutoff), &self.fixed, &self.unseen, false);
        let origin = self.camera_origin();
        let o = Point::<i32, Physical>::from((origin.x.round() as i32, origin.y.round() as i32));
        let (passes, radius) = (self.fx.blur_cfg.passes, self.fx.blur_cfg.radius);
        let reach = (blur::window_sigma(passes, radius) * 3.0).ceil() as i32 + PAD;
        let near = Rect::new((rect.loc.x - reach, rect.loc.y - reach).into(), (rect.size.w + 2 * reach, rect.size.h + 2 * reach).into());
        let sc = Scale::from(self.scale);
        let padded = Rect::new((rect.loc.x - PAD, rect.loc.y - PAD).into(), (rect.size.w + 2 * PAD, rect.size.h + 2 * PAD).into());
        // The whole of its workspace: where it can be dragged to.
        let (w, h) = (self.wm.output.size.w as f32, self.wm.output.size.h as f32);
        let room = {
            let r = self.slidebox_coverage();
            let mid = Point::<i32, Physical>::from((rect.loc.x + rect.size.w / 2, rect.loc.y + rect.size.h / 2));
            let of_ws = self.wm.visible_workspaces().into_iter().map(|ws| phys_rect(self.wm.to_screen(ws, [0.0, 0.0, w, h]), self.scale)).find(|r| r.contains(mid));
            of_ws.unwrap_or(r)
        };
        let any = if is_top {
            elements.iter().any(|e| e.geometry(sc).overlaps(room))
        } else {
            elements.iter().any(|e| e.geometry(sc).overlaps(near))
        };
        let serial = self.fx.serial + 1;
        let fx = &mut *self.fx;
        if is_top {
            fx.top_stacks_used.insert(ws);
            let slot = fx.slots.entry(g.key).or_default();
            slot.stack_ws = Some(ws);
            if let Some(mut old) = slot.stack.take() {
                old.recycle(&mut fx.tex_pool);
            }
        } else {
            fx.slots.entry(g.key).or_default().stack_ws = None;
        }
        let s = if is_top {
            fx.top_stacks.entry(ws).or_insert_with(Default::default)
        } else {
            fx.slots.entry(g.key).or_default().stack.get_or_insert_with(Default::default)
        };
        s.damage.track(&elements, origin, self.scale);
        if !any {
            s.ready = false;
            return false;
        }
        let want = if is_top { room } else { padded.intersection(room).unwrap_or(rect) };
        let in_camera = |r: Rect| Rect::new(r.loc - o, r.size);
        let coverage = match s.windows.whole() {
            None => want,
            Some((_, c)) => {
                let on_screen = Rect::new(c.loc + o, c.size);
                let area = |r: Rect| r.size.w as i64 * r.size.h as i64;
                if !is_top && above > 0 && area(c) > 2 * area(want) {
                    // No longer the one that is dragged: only what it shows.
                    s.recycle(&mut fx.tex_pool);
                    want
                } else if c.contains_rect(in_camera(want)) {
                    on_screen
                } else if is_top || above == 0 {
                    room.merge(want)
                } else {
                    want
                }
            }
        };
        let t0 = Instant::now();
        let mut trace = blur_trace::scope("stack glass", || self.names.get(&g.key).cloned().unwrap_or_default());
        trace.rect(coverage);
        let done = s.windows.update(self.renderer, &shaders, &elements, &s.damage, origin, coverage, self.scale, passes, radius, serial, &[want], &mut fx.tex_pool);
        let Some(redone) = done else {
            s.ready = false;
            trace.outcome("failed");
            return false;
        };
        if redone {
            fx.serial = serial;
        }
        // Laid over the desktop: where it is seen.
        let laid = (|| -> Option<bool> {
            let (win, c) = s.windows.whole()?;
            let (win, region) = (win.clone(), Rect::new(c.loc + o, c.size));
            let seen = region.intersection(screen)?;
            let now = (s.windows.serial, desk_serial, o, c);
            let same = s.both.is_some() && s.laid.is_some_and(|l| (l.1, l.2, l.3) == (now.1, now.2, now.3) && l.4.contains_rect(seen));
            if same && s.laid.is_some_and(|l| l.0 == now.0) {
                s.changed = None;
                return Some(false);
            }
            let f = blur::WINDOW_FACTOR;
            let size = win.size();
            // Only what the windows' blur changed, if nothing else did.
            let part = s.windows.changed().filter(|_| same && redone);
            let to_tex = |r: Rect| {
                let lo = |v: i32| (v as f64 * f).floor() as i32;
                let hi = |v: i32| (v as f64 * f).ceil() as i32;
                let l = r.loc - region.loc;
                Rect::new((lo(l.x), lo(l.y)).into(), (hi(l.x + r.size.w) - lo(l.x), hi(l.y + r.size.h) - lo(l.y)).into())
            };
            let all = Rect::from_size((size.w, size.h).into());
            let draw = match part {
                Some(p) => p.intersection(all),
                None => to_tex(seen).intersection(all),
            };
            if s.both.as_ref().map(|t| t.size()) != Some(size) {
                if let Some(old) = s.both.take() {
                    fx.tex_pool.release(old);
                }
                s.both = fx.tex_pool.acquire(self.renderer, size);
            }
            let both = s.both.as_mut()?;
            if let Some(draw) = draw {
                let ds = desk.size();
                let (kx, ky) = (ds.w as f64 / self.out_size.w.max(1) as f64, ds.h as f64 / self.out_size.h.max(1) as f64);
                // (The texture's own px: its size rounds the region's half up.)
                let src = Rectangle::<f64, Buffer>::new(
                    (region.loc.x as f64 * kx, region.loc.y as f64 * ky).into(),
                    (size.w as f64 / f * kx, size.h as f64 / f * ky).into(),
                );
                let mut fb = self.renderer.bind(both).ok()?;
                let mut frame = self.renderer.render(&mut fb, (size.w, size.h).into(), Transform::Normal).ok()?;
                frame.clear(Color32F::TRANSPARENT, &[draw]).ok()?;
                frame.render_texture_from_to(&desk, src, all, &[draw], &[], Transform::Normal, 1.0, None, &[]).ok()?;
                frame.render_texture_from_to(&win, Rectangle::from_size((size.w as f64, size.h as f64).into()), all, &[draw], &[], Transform::Normal, 1.0, None, &[]).ok()?;
                let _ = frame.finish().ok()?;
            }
            s.changed = part.map(|p| {
                let up = |v: i32| (v as f64 / f).round() as i32;
                Rect::new((region.loc.x + up(p.loc.x) - 2, region.loc.y + up(p.loc.y) - 2).into(), (up(p.size.w) + 4, up(p.size.h) + 4).into())
            });
            s.laid = Some((now.0, now.1, now.2, now.3, if part.is_some() { s.laid.map_or(seen, |l| l.4) } else { seen }));
            s.region = region;
            Some(true)
        })();
        match laid {
            Some(fresh) => {
                if fresh {
                    fx.serial += 1;
                    s.serial = fx.serial;
                }
                (s.opaque, s.ready) = (opaque, true);
                trace.outcome(if redone { if s.windows.changed().is_some() { "damaged" } else { "redone" } } else if fresh { "laid" } else { "held" });
            }
            None => {
                (s.ready, s.laid) = (false, None);
                trace.outcome("failed");
            }
        }
        let ready = s.ready;
        drop(trace);
        self.fx.effects_time += t0.elapsed();
        ready
    }

    /// The part of that picture under `area` (screen); `bloom`: for the edge's glow, else the glass.
    pub(super) fn stack_crop(&mut self, key: u64, area: Rect, bloom: bool) -> Option<StackCrop> {
        let rest = self.slidebox_on();
        let stack_ws = self.fx.slots.get(&key)?.stack_ws;
        let s = if let Some(ws) = stack_ws {
            self.fx.top_stacks.get_mut(&ws).filter(|s| s.ready)?
        } else {
            self.fx.slots.get_mut(&key)?.stack.as_mut().filter(|s| s.ready)?
        };
        let tex = s.both.clone()?;
        let src = if rest {
            let c = s.crop(area);
            s.at_rest[bloom as usize] = Some(c);
            c
        } else {
            s.at_rest[bloom as usize]?
        };
        Some(StackCrop { tex, serial: s.serial | 1 << 61, src, opaque: s.opaque, changed: s.changed.filter(|_| rest) })
    }

    /// The shadow of `g` from its nine-patch. False: it isn't a plain rounded box over a stack, or is
    /// too small for one: the older way.
    pub(super) fn stack_shadow(&mut self, g: &GlassLook) -> bool {
        let stack = self.stacks.at(g.rect).clone();
        if !stack.on() || g.outline.is_some() || g.edge.is_some() || g.extent.is_some() || g.z <= stack.heights[0] - SAME {
            return false;
        }
        let Some(shaders) = self.fx.shaders.clone() else { return false };
        let s = self.scale as f32;
        let rounding = self.wm.effects.rounding;
        let radius = if rounding { g.radius.min(0.5 * g.rect[2].min(g.rect[3])) * s } else { 0.0 };
        let (heights, level_of) = levels(&stack.heights, &g.receivers, g.z);
        let cfg = self.fx.shadow_cfg.clone();
        let looks: Vec<[f32; 5]> = heights
            .iter()
            .map(|z| {
                let d = shadow::cast(&cfg, g.z, *z, 1.0, g.zoom);
                let a = shadow::occlude(&cfg, g.z, *z, 1.0, g.zoom);
                [d.blur_px / 2.0 * s, d.offset_y * s, d.alpha, a.blur_px / 2.0 * s, a.alpha]
            })
            .collect();
        let patch = PatchLook::new(radius, looks, cfg.to_light);
        // Its corners must not meet.
        if g.rect[2] * s < 2.0 * patch.inner || g.rect[3] * s < 2.0 * patch.inner {
            return false;
        }
        let tex = {
            let fx = &mut *self.fx;
            match fx.patches.get(self.renderer, &shaders, &patch) {
                Some(t) => t,
                None => return false,
            }
        };
        let (line, dark) = stack.outline(g.z);
        let r = [g.rect[0] * s, g.rect[1] * s, g.rect[2] * s, g.rect[3] * s];
        let m = patch.outer.max(line * s + 1.0);
        let area = {
            let (x0, y0) = ((r[0] - m).floor() as i32, (r[1] - m).floor() as i32);
            let (x1, y1) = ((r[0] + r[2] + m).ceil() as i32, (r[1] + r[3] + m).ceil() as i32);
            Rect::new((x0, y0).into(), (x1 - x0, y1 - y0).into())
        };
        let (ax, ay) = (area.loc.x as f32, area.loc.y as f32);
        let at = |b: [f32; 4]| [b[0] * s - ax, b[1] * s - ay, b[2] * s, b[3] * s];
        let round = |v: f32| if rounding { v * s } else { 0.0 };
        let n = g.receivers.len().min(MAX_STACK_RECEIVERS);
        let np = g.peers.len().min(MAX_PEERS);
        let mut cut_radii = [[0.0f32; 4]; MAX_PEERS / 4];
        self.u_buf.clear();
        self.u_buf.extend([
            Uniform::new("px", [area.size.w as f32, area.size.h as f32]),
            Uniform::new("caster", at(g.rect)),
            Uniform::new("radius", radius),
            Uniform::new("patch_px", [patch.inner, patch.outer, patch.side as f32, patch.pages() as f32]),
            Uniform::new("line", [line * s, dark]),
            Uniform::new("nrecv", n as f32),
            Uniform::new("npeer", np as f32),
        ]);
        for k in 0..MAX_STACK_RECEIVERS {
            let (b, i) = g.receivers.get(k).map_or(([0.0; 4], [0.0; 4]), |u| (at(u.rect), [round(u.radius), u.ring_in * s, u.ring_out * s, level_of[k] as f32]));
            self.u_buf.push(Uniform::new(RECV[k], b));
            self.u_buf.push(Uniform::new(RECV_INFO[k], i));
        }
        for k in 0..MAX_PEERS {
            let b = g.peers.get(k).map_or([0.0; 4], |u| {
                cut_radii[k / 4][k % 4] = round(u.radius);
                at(u.rect)
            });
            self.u_buf.push(Uniform::new(PEER_NAMES[k], b));
        }
        self.u_buf.push(Uniform::new("peer_radius0", cut_radii[0]));
        self.u_buf.push(Uniform::new("peer_radius1", cut_radii[1]));
        // Nothing is drawn under the caster.
        let c = at(g.rect);
        let k = (0.3 * radius).ceil() + 1.0;
        let (x0, y0) = ((c[0] + k).ceil() as i32, (c[1] + k).ceil() as i32);
        let (x1, y1) = ((c[0] + c[2] - k).floor() as i32, (c[1] + c[3] - k).floor() as i32);
        let hole = (x1 > x0 && y1 > y0 && fx_holes()).then(|| Rect::new((x0, y0).into(), (x1 - x0, y1 - y0).into()));
        let edge = g.receivers.iter().map(|u| u.ring_out).fold(0.0, f32::max) * s + 1.0;
        let boxes: Vec<(&'static str, f32)> = RECV.iter().map(|n| (*n, edge)).chain(PEER_NAMES.iter().map(|n| (*n, 1.0))).collect();
        let radii = [
            ("peer_radius0", [PEER_NAMES[0], PEER_NAMES[1], PEER_NAMES[2], PEER_NAMES[3]]),
            ("peer_radius1", [PEER_NAMES[4], PEER_NAMES[5], PEER_NAMES[6], PEER_NAMES[7]]),
        ];
        let mut trace = blur_trace::scope("shadow", || self.key_name(g.key));
        let uniforms = std::mem::take(&mut self.u_buf);
        let slot = self.fx.slot(g.key);
        let before = slot.patch.current_commit();
        slot.patch.set_hole(hole);
        let src = Rectangle::from_size((tex.size().w as f64, tex.size().h as f64).into());
        // (Which picture it is stands in for a serial: a texture of ours never changes.)
        slot.patch.update_hinted(&tex, tex.tex_id() as u64, src, area, g.alpha * g.shadow_alpha, Some(&shaders.shadow_patch), &uniforms, false,
                                 DamageHints { boxes: &boxes, radii: &radii, shape: None });
        trace.outcome(if slot.patch.current_commit() == before { "held" } else { "patch" });
        trace.rect(area);
        let e = slot.patch.clone();
        self.u_buf = uniforms;
        self.push(e);
        true
    }
}

const RECV: [&str; MAX_STACK_RECEIVERS] = ["recv0", "recv1", "recv2", "recv3", "recv4", "recv5", "recv6"];
const RECV_INFO: [&str; MAX_STACK_RECEIVERS] = ["info0", "info1", "info2", "info3", "info4", "info5", "info6"];

/// The heights a caster at `z` has a shadow for, the desktop (0) first, and which of them each
/// receiver's is. Every window of the stack below it has one, under the caster now or not, so that
/// dragging it over them asks for no other picture; more than there is room for share the nearest.
fn levels(stack: &[f32], receivers: &[Under], z: f32) -> (Vec<f32>, Vec<usize>) {
    let mut h: Vec<f32> = stack.iter().copied().chain(receivers.iter().map(|r| r.z)).filter(|v| *v > SAME && *v < z - SAME).collect();
    h.sort_by(f32::total_cmp);
    h.dedup_by(|a, b| (*a - *b).abs() < SAME);
    const ROOM: usize = MAX_LEVELS - 1;
    if h.len() > ROOM {
        h = (0..ROOM).map(|k| h[(k * (h.len() - 1) + (ROOM - 1) / 2) / (ROOM - 1)]).collect();
    }
    h.insert(0, 0.0);
    let nearest = |v: f32| (0..h.len()).min_by(|a, b| (h[*a] - v).abs().total_cmp(&(h[*b] - v).abs())).unwrap_or(0);
    let of = receivers.iter().map(|r| nearest(r.z)).collect();
    (h, of)
}

// ---- shadows as nine-patches ----

/// A shadow picture's numbers (physical px).
#[derive(Clone, Debug)]
pub struct PatchLook {
    radius: f32,
    /// Per height: drop sigma, drop offset, drop alpha, occlusion sigma and alpha.
    looks: Vec<[f32; 5]>,
    to_light: [f32; 2],
    /// How far inside an edge the corners reach, and outside it the shadow.
    inner: f32,
    outer: f32,
    side: i32,
}

impl PatchLook {
    fn new(radius: f32, looks: Vec<[f32; 5]>, to_light: [f32; 2]) -> PatchLook {
        let sigma = looks.iter().map(|l| l[0].max(l[3])).fold(0.5, f32::max);
        let off = looks.iter().map(|l| l[1].abs()).fold(0.0, f32::max);
        let outer = (3.2 * sigma + off).ceil() + 1.0;
        let inner = outer + radius.ceil();
        // (A pixel in the middle: what is stretched.)
        PatchLook { radius, looks, to_light, inner, outer, side: (2.0 * (inner + outer)) as i32 + 1 }
    }

    fn pages(&self) -> i32 {
        if self.looks.len() > 4 { 2 } else { 1 }
    }

    fn key(&self) -> Vec<i32> {
        let q = |v: f32| (v * 64.0).round() as i32;
        let mut k = vec![q(self.radius), q(self.to_light[0]), q(self.to_light[1])];
        k.extend(self.looks.iter().flatten().map(|v| q(*v)));
        k
    }
}

/// The shadow pictures, by their numbers.
#[derive(Default)]
pub struct Patches {
    made: HashMap<Vec<i32>, (GlesTexture, u64)>,
    clock: u64,
}

impl Patches {
    /// The picture for `p`, drawn if there is none yet.
    fn get(&mut self, renderer: &mut GlesRenderer, shaders: &Shaders, p: &PatchLook) -> Option<GlesTexture> {
        self.clock += 1;
        let key = p.key();
        if let Some((t, used)) = self.made.get_mut(&key) {
            *used = self.clock;
            blur_trace::cache_hit("shadow_patch");
            return Some(t.clone());
        }
        blur_trace::cache_miss("shadow_patch");
        let mut trace = blur_trace::scope("shadow patch", String::new);
        let size = Size::<i32, Buffer>::from((p.side, p.side * p.pages()));
        trace.work(size.w as i64 * size.h as i64);
        if !blur::time_for(size) {
            trace.outcome("no time");
            return None;
        }
        let mut tex = blur::new_texture(renderer, size)?;
        let whole = Rect::from_size((size.w, size.h).into());
        let look = |k: usize| p.looks.get(k).map_or([0.0; 4], |l| [l[0], l[1], l[2], l[3]]);
        let ao = |k: usize| p.looks.get(k).map_or(0.0, |l| l[4]);
        let mut uniforms = vec![
            Uniform::new("caster", [p.outer, p.outer, p.side as f32 - 2.0 * p.outer, p.side as f32 - 2.0 * p.outer]),
            Uniform::new("radius", p.radius),
            Uniform::new("side", p.side as f32),
            Uniform::new("to_light", p.to_light),
            Uniform::new("ao0", [ao(0), ao(1), ao(2), ao(3)]),
            Uniform::new("ao1", [ao(4), ao(5), ao(6), ao(7)]),
        ];
        for (k, name) in ["look0", "look1", "look2", "look3", "look4", "look5", "look6", "look7"].into_iter().enumerate() {
            uniforms.push(Uniform::new(name, look(k)));
        }
        (|| -> Option<()> {
            let mut fb = renderer.bind(&mut tex).ok()?;
            let mut frame = renderer.render(&mut fb, (size.w, size.h).into(), Transform::Normal).ok()?;
            frame.clear(Color32F::TRANSPARENT, &[whole]).ok()?;
            let src = Rectangle::<f64, Buffer>::from_size((size.w as f64, size.h as f64).into());
            frame.render_pixel_shader_to(&shaders.shadow_patch_make, src, whole, size, Some(&[whole]), 1.0, &uniforms).ok()?;
            let _ = frame.finish().ok()?;
            Some(())
        })()?;
        trace.outcome("made");
        if self.made.len() >= MAX_PATCHES {
            if let Some(old) = self.made.iter().min_by_key(|(_, (_, used))| *used).map(|(k, _)| k.clone()) {
                self.made.remove(&old);
            }
        }
        self.made.insert(key, (tex.clone(), self.clock));
        Some(tex)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn under(rect: [f32; 4], z: f32, ring_in: f32) -> Under {
        Under { rect, radius: 12.0, z, ring_in, ring_out: 0.0 }
    }

    #[test]
    fn a_shadow_has_a_height_for_every_window_below_and_the_desktop() {
        let stack = [0.25, 0.5, 0.75, 1.0];
        // The top one over only one of them: all three, and the desktop.
        let (h, of) = levels(&stack, &[under([0.0; 4], 0.5, 0.0)], 1.0);
        assert_eq!(h, vec![0.0, 0.25, 0.5, 0.75]);
        assert_eq!(of, vec![2]);
        // The lowest: the desktop alone.
        assert_eq!(levels(&stack, &[], 0.25).0, vec![0.0]);
        // A popout over four windows: n + 1.
        assert_eq!(levels(&stack, &[], 2.0).0.len(), 5);
    }

    #[test]
    fn many_heights_share_the_nearest() {
        let stack: Vec<f32> = (1..=20).map(|k| k as f32 / 20.0).collect();
        let below: Vec<Under> = stack[..19].iter().map(|z| under([0.0; 4], *z, 0.0)).collect();
        let (h, of) = levels(&stack, &below, 1.0);
        assert_eq!(h.len(), MAX_LEVELS);
        assert_eq!((h[0], h[1], h[7]), (0.0, 0.05, 0.95));
        for (u, k) in below.iter().zip(of) {
            assert!((h[k] - u.z).abs() < 0.09, "{} at {}", u.z, h[k]);
        }
    }

    #[test]
    fn a_titlebar_and_its_window_are_one_body() {
        let slab = under([10.0, 10.0, 300.0, 252.0], 0.498, 0.0);
        let content = under([10.0, 62.0, 300.0, 200.0], 0.5, 1.0);
        let other = under([40.0, 40.0, 100.0, 100.0], 0.25, 0.0);
        let out = merge_parts(vec![(1.0, content), (2.0, slab), (3.0, other)]);
        assert_eq!(out.len(), 2);
        assert_eq!((out[0].1.rect, out[0].1.ring_in), (slab.rect, 1.0));
        assert_eq!(out[1].1.rect, other.rect);
    }

    #[test]
    fn a_patch_does_not_depend_on_a_windows_size() {
        let look = vec![[12.0, 8.0, 0.45, 10.0, 0.1]; 3];
        let p = PatchLook::new(16.0, look.clone(), [0.0, -1.0]);
        assert_eq!(p.key(), PatchLook::new(16.0, look, [0.0, -1.0]).key());
        assert!(p.side < 300, "{}", p.side);
        assert_eq!(p.pages(), 1);
        assert_eq!(PatchLook::new(16.0, vec![[12.0, 8.0, 0.45, 10.0, 0.1]; 5], [0.0, -1.0]).pages(), 2);
    }

    #[test]
    fn a_line_parts_the_windows_once_there_are_many() {
        let s = Stack { heights: vec![0.25, 0.5, 0.75, 1.0] };
        assert_eq!(s.outline(1.0), (0.0, 0.0));
        let s = Stack { heights: vec![0.2, 0.4, 0.6, 0.8, 1.0] };
        assert_eq!(s.outline(0.2), OUTLINE);
        assert_eq!(s.outline(2.0), (0.0, 0.0)); // a popout has none
        assert!(!Stack { heights: vec![1.0] }.on());
    }

    #[test]
    fn a_box_is_over_the_stack_of_its_workspace() {
        let two = Stacks(vec![
            (0, [0.0, 0.0, 100.0, 100.0], Stack::from(vec![1.0, 0.5, 0.501])),
            (1, [110.0, 0.0, 100.0, 100.0], Stack::from(vec![0.25, 0.75, 0.5, 1.0])),
        ]);
        assert_eq!(two.at([10.0, 10.0, 20.0, 20.0]).heights, vec![0.5, 1.0]);
        assert_eq!(two.at([120.0, 10.0, 20.0, 20.0]).heights.len(), 4);
        assert_eq!(two.at([190.0, 10.0, 200.0, 20.0]).heights.len(), 4); // half off the screen
        assert!(!Stacks::default().at([0.0; 4]).on());
    }
}
