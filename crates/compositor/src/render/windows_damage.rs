//! One damage tracker for the windows layer (`items[desktop_end..ui_start]`:
//! every window on a visible workspace with its shadow, rim, glass and
//! content), kept in camera space: each element's rect is taken relative to
//! the camera's origin (workspace 0's corner), so a workspace slide, which
//! carries every window with the camera, damages nothing, while a window
//! moving on its own, a commit, a window coming, going or restacking does.
//!
//! It spans all of the layer, partly visible windows included: a window
//! half off the screen (through a slide, a spring off the edge, the
//! neighbouring workspace) is tracked whole, so what slides in next is
//! already known. Run once per primary frame; readers (the window picture,
//! the debug overlay) ask what changed since the serial they last saw.
//!
//! Damage is kept by region: a client's commit adds only the rects it
//! damaged (`damage_since`); an element is marked whole only when its
//! place changed, it came or went, or the stack order changed.
//!
//! The overlay (`DamageOverlay`, Settings > Experiments) draws two things.
//! With "Show window damage" (`myshell-core msg damage-overlay on`) it
//! flashes each frame's damage, coloured by kind, and outlines the span.
//! With "Show blur boxes" (`msg blur-boxes on`) it outlines what the blurs
//! cache (`BlurBoxes`, filled by `resolve_live` each frame) and flashes
//! where one was redone, so the two can be seen coinciding.

use std::collections::VecDeque;
use std::time::{Duration, Instant};

use smithay::backend::renderer::element::{Element, Id};
use smithay::backend::renderer::gles::Uniform;
use smithay::backend::renderer::utils::CommitCounter;
use smithay::utils::{Logical, Physical, Point, Rectangle, Scale};

use super::elements::FxPixel;
use super::shaders::Shaders;
use super::OutputElement;

type Rect = Rectangle<i32, Physical>;

/// Damaged frames kept apart for readers that look less often than every
/// frame; older ones are folded together (coarser, never lost).
const HISTORY: usize = 32;
/// Most rects one frame keeps apart before they are merged into their bounds.
const MAX_RECTS: usize = 32;

/// A compositor-drawn effect (glass, shadow, fill): its commit moves with
/// its place and the casters over it, not only its content. A client's
/// surface commits only content.
fn is_effect(e: &OutputElement) -> bool {
    matches!(e.ungained(), OutputElement::Texture(_) | OutputElement::Pixel(_))
}

/// Every edge within a pixel (elements are placed rounded; the camera
/// isn't). Edges, not corner and size: an effect's rect from fractional
/// logical coords rounds its two edges apart, so through a slide its width
/// flips a pixel (716/717) while nothing moved in camera space; a size
/// check marked that damaged nearly every frame.
///
/// "Within a pixel" is in logical units: at a fractional scale an edge
/// jitters by the scale rounded up, plus one (1.5 measured 2 px of flip on
/// shadows through a slide), so the tolerance is that many physical pixels.
fn near_rect(a: Rect, b: Rect, tol: i32) -> bool {
    let near = |p: i32, q: i32| (p - q).abs() <= tol;
    near(a.loc.x, b.loc.x)
        && near(a.loc.y, b.loc.y)
        && near(a.loc.x + a.size.w, b.loc.x + b.size.w)
        && near(a.loc.y + a.size.h, b.loc.y + b.size.h)
}

fn bounds(rects: &[Rect]) -> Option<Rect> {
    let (first, rest) = rects.split_first()?;
    Some(rest.iter().fold(*first, |a, b| a.merge(*b)))
}

/// Why a rect was damaged (the overlay colours each kind).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DamageKind {
    /// Part of an element a client's commit damaged.
    Region,
    /// A commit that damaged the whole element (the client redrew all of
    /// it, or its history was too old to say what changed).
    WholeCommit,
    /// The whole element, old and new place: it moved, came, went or
    /// the stack order changed.
    Moved,
}

/// Most rects of one frame kept with their kinds for the overlay.
const MAX_KINDS: usize = 256;

fn capped(mut rects: Vec<Rect>) -> Vec<Rect> {
    if rects.len() > MAX_RECTS {
        rects = bounds(&rects).into_iter().collect();
    }
    rects
}

#[derive(Default)]
pub struct WindowsDamage {
    /// Each element as last seen: id, commit, camera-space rect (an anchor:
    /// kept while the element stays within a pixel of it).
    seen: Vec<(Id, CommitCounter, Rect)>,
    /// The damaged frames (camera space, physical): the serial and rects.
    /// An entry folded from older ones carries the newest one's serial
    /// (a reader between them gets a little more than it needs).
    history: VecDeque<(u64, Vec<Rect>)>,
    /// The last tracked frame's serial (0: none yet).
    serial: u64,
    /// Readers that last looked before this serial can't be told what
    /// changed (a frame went untracked: the desktop hidden by the lock).
    epoch: u64,
    /// Whether `seen` is the last frame's (false after `lost`).
    tracking: bool,
    /// Camera-space bounds of every element this frame.
    span: Option<Rect>,
    /// The camera's origin on screen (physical, rounded) this frame.
    origin: Point<i32, Physical>,
    /// The last frame's damage with each rect's kind, unmerged (camera space).
    kinds: Vec<(Rect, DamageKind)>,
    /// Its elements are canvases, whose repaints count (`stand_ins`).
    canvases: bool,
}

impl WindowsDamage {
    /// For the stand-ins of what is in flight: each a canvas painted anew as it goes.
    pub fn stand_ins() -> Self {
        WindowsDamage { canvases: true, ..Default::default() }
    }

    /// One frame of the windows layer, bottom first, with the camera's
    /// origin on screen now (physical). Marks what changed since the last
    /// frame, in camera space.
    pub fn track(&mut self, elements: &[&OutputElement], origin: Point<f64, Physical>, scale: f64) {
        let sc = Scale::from(scale);
        let tol = scale.ceil() as i32 + i32::from(scale.fract() > 1e-6);
        let o = Point::<i32, Physical>::from((origin.x.round() as i32, origin.y.round() as i32));
        let now: Vec<(&OutputElement, Rect)> = elements
            .iter()
            .map(|e| {
                let g = e.geometry(sc);
                (*e, Rectangle::new(g.loc - o, g.size))
            })
            .collect();
        let mut damage: Vec<Rect> = Vec::new();
        let mut kinds: Vec<(Rect, DamageKind)> = Vec::new();
        let mut mark = |damage: &mut Vec<Rect>, r: Rect, k: DamageKind| {
            damage.push(r);
            if kinds.len() < MAX_KINDS {
                kinds.push((r, k));
            }
        };
        // Each element's rect to remember: within a pixel of the last one,
        // the last one is kept (an anchor), so a pixel's rounding jitter
        // never marks but a slow move adding up past it does. Updating it
        // every frame let a 1 px/frame move (a spring's tail, a slow drag)
        // through unmarked.
        let mut keep: Vec<Rect> = now.iter().map(|(_, g)| *g).collect();
        if !self.tracking {
            // Nothing known before: everything is new.
            for (_, g) in &now {
                mark(&mut damage, *g, DamageKind::Moved);
            }
        } else {
            let mut found = vec![false; self.seen.len()];
            // Where each element was among the ones still here (restacks).
            let mut last_pos: Option<usize> = None;
            let mut restacked = false;
            for (i, (e, g)) in now.iter().enumerate() {
                let pos = if self.seen.get(i).is_some_and(|(id, ..)| id == e.id()) {
                    Some(i)
                } else {
                    self.seen.iter().position(|(id, ..)| id == e.id())
                };
                match pos {
                    None => mark(&mut damage, *g, DamageKind::Moved),
                    Some(k) => {
                        found[k] = true;
                        let (_, commit, old) = &self.seen[k];
                        if last_pos.is_some_and(|p| k < p) {
                            restacked = true;
                        }
                        last_pos = Some(k);
                        if !near_rect(*old, *g, tol) {
                            mark(&mut damage, *old, DamageKind::Moved);
                            mark(&mut damage, *g, DamageKind::Moved);
                        } else {
                            keep[i] = *old;
                            if *commit != e.current_commit() && (self.canvases || !is_effect(e)) {
                                // An effect element (a window's shadow, rim)
                                // is tracked by its place only: it commits
                                // when it moves on screen (carried with the
                                // camera, that is the move) and when the
                                // casters over its rim move. Unknown history
                                // comes back as the whole element.
                                for d in e.damage_since(sc, Some(*commit)).iter() {
                                    let r = Rectangle::new(d.loc + g.loc, d.size);
                                    let whole = r.contains_rect(Rectangle::new(g.loc + Point::from((1, 1)), ((g.size.w - 2).max(0), (g.size.h - 2).max(0)).into()));
                                    mark(&mut damage, r, if whole { DamageKind::WholeCommit } else { DamageKind::Region });
                                }
                            }
                        }
                    }
                }
            }
            for (k, (_, _, old)) in self.seen.iter().enumerate() {
                if !found[k] {
                    mark(&mut damage, *old, DamageKind::Moved);
                }
            }
            if restacked {
                for (_, g) in &now {
                    mark(&mut damage, *g, DamageKind::Moved);
                }
            }
        }
        self.seen = now.iter().zip(keep).map(|((e, _), r)| (e.id().clone(), e.current_commit(), r)).collect();
        self.span = now.iter().map(|(_, g)| *g).reduce(|a, b| a.merge(b));
        self.origin = o;
        self.kinds = kinds;
        self.serial += 1;
        self.tracking = true;
        if !damage.is_empty() {
            self.history.push_back((self.serial, capped(damage)));
        }
        while self.history.len() > HISTORY {
            let (Some((_, mut a)), Some((sb, b))) = (self.history.pop_front(), self.history.pop_front()) else { break };
            a.extend(b);
            self.history.push_front((sb, capped(a)));
        }
    }

    /// A primary frame went by without the layer (the desktop hidden):
    /// what changed meanwhile is unknown.
    pub fn lost(&mut self) {
        if !self.tracking && self.seen.is_empty() {
            return;
        }
        self.seen.clear();
        self.history.clear();
        self.kinds.clear();
        self.span = None;
        self.tracking = false;
        self.epoch = self.serial + 1;
    }

    /// The last tracked frame's serial.
    pub fn serial(&self) -> u64 {
        self.serial
    }

    /// Everything that changed after frame `since` up to now (camera
    /// space); None when that is unknown (before the first frame, or a
    /// frame went untracked since): the reader takes it all as changed.
    pub fn since(&self, since: u64) -> Option<Vec<Rect>> {
        if since >= self.serial {
            return Some(Vec::new());
        }
        if since < self.epoch || since == 0 {
            return None;
        }
        let out: Vec<Rect> = self.history.iter().filter(|(s, _)| *s > since).flat_map(|(_, r)| r.iter().copied()).collect();
        Some(capped(out))
    }

    /// The last frame's damage with each rect's kind (camera space, not
    /// merged: what the overlay flashes).
    pub fn last_kinds(&self) -> &[(Rect, DamageKind)] {
        &self.kinds
    }

    /// The camera-space bounds of the whole layer this frame (None: empty).
    pub fn span(&self) -> Option<Rect> {
        self.span
    }
}

/// What the blurs cache this frame (screen, physical), for the overlay;
/// filled by `resolve_live` while the blur boxes overlay is on.
#[derive(Default)]
pub struct BlurBoxes {
    /// The slidebox: what the window picture covers.
    pub coverage: Option<Rect>,
    /// High glass reading the window picture (only these redo it).
    pub needed: Vec<Rect>,
    /// Each live blur's capture region (the glass and the blur's margin).
    pub live: Vec<Rect>,
    /// Each compose canvas's backdrop region (popouts, widgets).
    pub canvases: Vec<Rect>,
    /// What a blur was redone over this frame.
    pub redone: Vec<Rect>,
}

impl BlurBoxes {
    pub fn clear(&mut self) {
        *self = BlurBoxes::default();
    }
}

/// How long a flash stays on the overlay, fading out.
const FLASH: Duration = Duration::from_millis(450);
/// Most flashes shown at once (the oldest go first).
const MAX_FLASHES: usize = 192;

type Rgba = [f32; 4];

/// Premultiplied.
fn pm(r: f32, g: f32, b: f32, a: f32) -> Rgba {
    [r * a, g * a, b * a, a]
}

/// What a pooled element draws: a fill, a ring or both.
struct Look {
    ring: Rgba,
    fill: Rgba,
    width: f32,
}

/// The overlays drawn over the screen (Settings > Experiments): the
/// windows tracker's damage, flashed by kind and riding the camera as the
/// damage does (magenta: a client's damaged region; red: a commit that
/// damaged the whole element; orange: an element that moved, came, went
/// or restacked) with its span as a cyan frame; and the blur boxes (blue:
/// the slidebox; green: glass reading it; teal: live blurs; lime: canvas
/// backdrops) with a yellow flash
/// where a blur was redone.
#[derive(Default)]
pub struct DamageOverlay {
    pub damage: bool,
    pub boxes: bool,
    /// Camera-space rect, its kind and when it was damaged.
    flashes: VecDeque<(Rect, DamageKind, Instant)>,
    /// Screen rects a blur was redone over and when.
    redone: VecDeque<(Rect, Instant)>,
    /// The tracker serial last taken in.
    taken: u64,
    pool: Vec<FxPixel>,
}

impl DamageOverlay {
    /// Whether anything is drawn.
    pub fn on(&self) -> bool {
        self.damage || self.boxes
    }

    /// Turns the damage overlay on or off; true if that changed.
    pub fn set_damage(&mut self, on: bool) -> bool {
        if self.damage == on {
            return false;
        }
        self.damage = on;
        self.flashes.clear();
        true
    }

    /// Turns the blur boxes overlay on or off; true if that changed.
    pub fn set_boxes(&mut self, on: bool) -> bool {
        if self.boxes == on {
            return false;
        }
        self.boxes = on;
        self.redone.clear();
        true
    }

    /// The overlay's elements for this frame, front-most last, and whether
    /// a flash is still fading (the next frame is wanted).
    pub fn elements(
        &mut self,
        shaders: &Shaders,
        tracker: &WindowsDamage,
        boxes: &BlurBoxes,
        origin: Point<f64, Physical>,
        scale: f64,
        screen: Rect,
    ) -> (Vec<OutputElement>, bool) {
        if !self.on() {
            return (Vec::new(), false);
        }
        let now = Instant::now();
        let o = Point::<i32, Physical>::from((origin.x.round() as i32, origin.y.round() as i32));
        let thin = (1.5 * scale) as f32;
        // Each box to draw: the screen rect and its look, bottom first.
        let mut shown: Vec<(Rect, f32, Look)> = Vec::new();
        let frame = |shown: &mut Vec<(Rect, f32, Look)>, r: Rect, ring: Rgba, width: f32| {
            // Grown by a pixel so the ring sits on the box's edge.
            let g = Rectangle::new((r.loc.x - 1, r.loc.y - 1).into(), (r.size.w + 2, r.size.h + 2).into());
            if let Some(v) = g.intersection(screen) {
                shown.push((v, 1.0, Look { ring, fill: [0.0; 4], width }));
            }
        };

        if self.boxes {
            for (r, t) in boxes.redone.iter().map(|r| (*r, now)) {
                self.redone.retain(|(f, _)| *f != r);
                self.redone.push_back((r, t));
            }
            while self.redone.front().is_some_and(|(_, t)| now.duration_since(*t) >= FLASH) || self.redone.len() > MAX_FLASHES {
                self.redone.pop_front();
            }
            // A big box drawn whole would damage the screen each time it
            // changes; as four strips it damages only its edges.
            if let Some(c) = boxes.coverage {
                let t = (3.0 * scale).round().max(1.0) as i32;
                for strip in strips(c, t) {
                    if let Some(v) = strip.intersection(screen) {
                        shown.push((v, 1.0, Look { ring: [0.0; 4], fill: pm(0.25, 0.45, 1.0, 0.85), width: 0.0 }));
                    }
                }
            }
            for r in &boxes.canvases {
                frame(&mut shown, *r, pm(0.7, 1.0, 0.2, 0.9), thin * 1.5);
            }
            for r in &boxes.live {
                frame(&mut shown, *r, pm(0.1, 0.85, 0.75, 0.9), thin * 1.5);
            }
            for r in &boxes.needed {
                frame(&mut shown, *r, pm(0.2, 1.0, 0.35, 0.95), thin * 1.5);
            }
            for (r, t) in &self.redone {
                let fade = 1.0 - now.duration_since(*t).as_secs_f32() / FLASH.as_secs_f32();
                if let Some(v) = r.intersection(screen) {
                    shown.push((v, fade.clamp(0.0, 1.0), Look { ring: pm(1.0, 0.9, 0.1, 0.9), fill: pm(1.0, 0.9, 0.1, 0.18), width: thin }));
                }
            }
        }

        if self.damage {
            if tracker.serial() != self.taken {
                self.taken = tracker.serial();
                // A rect damaged again restarts its flash rather than
                // stacking another (a client drawing every frame reads as
                // one steady box, not 27 layers of fill gone solid).
                for (r, k) in tracker.last_kinds() {
                    self.flashes.retain(|(f, _, _)| f != r);
                    self.flashes.push_back((*r, *k, now));
                }
            }
            while self.flashes.front().is_some_and(|(_, _, t)| now.duration_since(*t) >= FLASH) || self.flashes.len() > MAX_FLASHES {
                self.flashes.pop_front();
            }
            if let Some(span) = tracker.span() {
                let s = Rectangle::new(span.loc + o, span.size);
                let t = (2.0 * scale).round().max(1.0) as i32;
                for strip in strips(s, t) {
                    if let Some(v) = strip.intersection(screen) {
                        shown.push((v, 1.0, Look { ring: [0.0; 4], fill: pm(0.1, 0.8, 0.95, 0.9), width: 0.0 }));
                    }
                }
            }
            for (r, k, t) in &self.flashes {
                let on_screen = Rectangle::new(r.loc + o, r.size);
                let g = Rectangle::new((on_screen.loc.x - 1, on_screen.loc.y - 1).into(), (on_screen.size.w + 2, on_screen.size.h + 2).into());
                let Some(v) = g.intersection(screen) else { continue };
                let fade = (1.0 - now.duration_since(*t).as_secs_f32() / FLASH.as_secs_f32()).clamp(0.0, 1.0);
                let (cr, cg, cb) = match k {
                    DamageKind::Region => (0.95, 0.15, 0.65),
                    DamageKind::WholeCommit => (1.0, 0.15, 0.15),
                    DamageKind::Moved => (1.0, 0.55, 0.1),
                };
                shown.push((v, fade, Look { ring: pm(cr, cg, cb, 0.9), fill: pm(cr, cg, cb, 0.22), width: thin }));
            }
        }

        while self.pool.len() < shown.len() {
            self.pool.push(FxPixel::default());
        }
        self.pool.truncate(shown.len().max(16));
        let program = &shaders.outline;
        let to_logical = |r: Rect| -> Rectangle<i32, Logical> { r.to_f64().to_logical(scale).to_i32_round() };
        let mut out = Vec::with_capacity(shown.len());
        for (px, (r, alpha, look)) in self.pool.iter_mut().zip(&shown) {
            px.update(
                program,
                to_logical(*r),
                *alpha,
                &[
                    Uniform::new("ring_c", look.ring),
                    Uniform::new("halo_c", if look.width > 0.0 { [0.0f32, 0.0, 0.0, 0.45] } else { [0.0; 4] }),
                    Uniform::new("fill_c", look.fill),
                    Uniform::new("geom", [0.0f32, look.width, if look.width > 0.0 { 1.0 } else { 0.0 }]),
                ],
            );
            out.push(OutputElement::Pixel(px.clone()));
        }
        (out, !self.flashes.is_empty() || !self.redone.is_empty())
    }
}

/// A box's four sides as strips `t` thick.
fn strips(s: Rect, t: i32) -> [Rect; 4] {
    let (x0, y0, x1, y1) = (s.loc.x, s.loc.y, s.loc.x + s.size.w, s.loc.y + s.size.h);
    [
        Rectangle::new((x0, y0).into(), (s.size.w, t).into()),
        Rectangle::new((x0, y1 - t).into(), (s.size.w, t).into()),
        Rectangle::new((x0, y0).into(), (t, s.size.h).into()),
        Rectangle::new((x1 - t, y0).into(), (t, s.size.h).into()),
    ]
}
