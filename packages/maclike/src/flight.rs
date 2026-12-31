//! Windows on their way into the dock and back, and the popouts out of their buttons (docs/plugins.md "Bars that
//! animate windows").
//!
//! A window goes as a genie into its lamp: its sides bend into a funnel down to its place in the dock, then it
//! slides down in it. A popout grows out of its button, fading in. Both are run backwards for the way back, so
//! each stands exactly where the window or card is when it is over.

use std::cell::Cell;
use std::f32::consts::TAU;

use crate::stillwater::plugin::draw::{Canvas, Vertex};
use crate::stillwater::plugin::surface::Surface;
use crate::stillwater::plugin::types::{Point, Rect};
use crate::stillwater::plugin::settings;
use crate::stillwater::plugin::types::Value;
use crate::stillwater::plugin::window_motion::{self, Flight, GlassLook};

const COLS: usize = 12;
const ROWS: usize = 40;

thread_local! {
    // Frames drawn: minimizing, restoring, popouts opening, closing (for the tests).
    static SEEN: Cell<[u32; 4]> = const { Cell::new([0; 4]) };
}
pub fn report() -> String {
    let [a, b, c, d] = SEEN.with(|s| s.replace([0; 4]));
    format!("minimize frames={a}; restore frames={b}; popout open={c} close={d}")
}

/// Menus and panels at rest: clear, a lens round them that parts the colours a little, light on the edge.
const REST: GlassLook = GlassLook { band: 20.0, bend: 18.0, curve: 2.6, split: 0.35, light: 1.0, blur: 0.6, brightness: 1.02, saturation: 1.12 };
const TINT: f32 = 0.55;
/// As one starts: a thick drop, that bends and shines more and blurs less.
const DROP: GlassLook = GlassLook { band: 38.0, bend: 36.0, curve: 1.6, split: 0.9, light: 2.2, blur: 0.16, brightness: 1.08, saturation: 1.35 };

/// The setting "glass-menus".
fn glass() -> bool {
    !matches!(settings::get("glass-menus"), Some(Value::Boolean(false)))
}
/// Tells the host what the popouts are made of: with each paint of the bar, it only keeps it.
pub fn dress(bar: &Surface) {
    window_motion::popout_look(bar, glass().then_some(REST), TINT);
}
fn settling(t: f32) -> GlassLook {
    let m = |a, b| mix(a, b, t);
    GlassLook {
        band: m(DROP.band, REST.band), bend: m(DROP.bend, REST.bend), curve: m(DROP.curve, REST.curve), split: m(DROP.split, REST.split),
        light: m(DROP.light, REST.light), blur: m(DROP.blur, REST.blur), brightness: m(DROP.brightness, REST.brightness),
        saturation: m(DROP.saturation, REST.saturation),
    }
}

fn smooth(t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}
fn mix(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

/// Points of a round box of `w` x `h`, all the way round, as fractions of it; close together along the sides.
fn ring(w: f32, h: f32, radius: f32) -> Vec<(f32, f32)> {
    let r = radius.clamp(0.5, w.min(h) / 2.0);
    let mut out = Vec::new();
    let corners = [(r, r), (w - r, r), (w - r, h - r), (r, h - r)];
    for (k, (cx, cy)) in corners.into_iter().enumerate() {
        for i in 0..=8 {
            let a = (k as f32 + 2.0 + i as f32 / 8.0) * TAU / 4.0;
            out.push(((cx + r * a.cos()) / w, (cy + r * a.sin()) / h));
        }
        let side = [(r, 0.0, w - r, 0.0), (w, r, w, h - r), (w - r, h, r, h), (0.0, h - r, 0.0, r)][k];
        let n = if k % 2 == 1 { 60 } else { 6 };
        out.extend((1..n).map(|i| i as f32 / n as f32).map(|t| (mix(side.0, side.2, t) / w, mix(side.1, side.3, t) / h)));
    }
    out
}

fn draw(bar: &Surface, c: &Canvas, f: &Flight, at: &dyn Fn(f32, f32) -> (f32, f32), alpha: f32) {
    let w = &f.window_rect;
    let line: Vec<Point> = ring(w.w, w.h, f.window_radius).into_iter().map(|(u, v)| at(u, v)).map(|(x, y)| Point { x, y }).collect();
    window_motion::draw_glass(bar, c, &line, alpha);
    // The picture reaches a little past the outline: the host cuts it there.
    let mut vs = Vec::with_capacity((COLS + 3) * (ROWS + 3));
    let step = |i: usize, n: usize| (i.max(1) - 1).min(n) as f32 / n as f32;
    for j in 0..ROWS + 3 {
        for i in 0..COLS + 3 {
            let (u, v) = (step(i, COLS), step(j, ROWS));
            let (x, y) = at(u, v);
            let over = |i: usize, n: usize| if i == 0 { -1.5 } else if i == n + 2 { 1.5 } else { 0.0 };
            vs.push(Vertex { x: x + over(i, COLS), y: y + over(j, ROWS), u, v, color: 0xffff_ffff });
        }
    }
    let n = (COLS + 3) as u16;
    let is: Vec<u16> = (0..(ROWS + 2) as u16).flat_map(|j| (0..n - 1).map(move |i| j * n + i)).flat_map(|a| [a, a + 1, a + n, a + 1, a + n + 1, a + n]).collect();
    window_motion::draw_window(bar, c, &vs, &is, alpha);
}

pub fn paint(bar: &Surface, c: &Canvas, f: &Flight) {
    let popout = f.app_id.is_empty();
    SEEN.with(|s| {
        let mut v = s.get();
        v[usize::from(popout) * 2 + usize::from(popout == f.minimizing)] += 1;
        s.set(v);
    });
    let (w, t) = (&f.window_rect, &f.tile);
    // 0 at rest, 1 in the bar.
    let run = if f.minimizing { f.progress } else { 1.0 - f.progress };
    if popout {
        if glass() {
            window_motion::flight_look(bar, settling(1.0 - smooth(run)));
        }
        // Out of the button's edge that faces it.
        let run = if f.minimizing { smooth(run) } else { run.powi(3) };
        let from = (t.x + t.w / 2.0, if t.y + t.h / 2.0 < w.y + w.h / 2.0 { t.y + t.h } else { t.y });
        let size = 1.0 - 0.28 * run;
        let at = |u: f32, v: f32| (mix(from.0, w.x + u * w.w, size), mix(from.1, w.y + v * w.h, size));
        return draw(bar, c, f, &at, 1.0 - smooth(run * 1.05));
    }
    // The funnel first, then down it; they overlap.
    let bend = smooth(run / 0.45);
    let slide = ((run - 0.18) / 0.82).clamp(0.0, 1.0);
    let slide = slide * slide * (3.0 - 2.0 * slide);
    let end = t.y + t.h * 0.5;
    let neck = (t.x + t.w * 0.12, t.w * 0.76);
    let at = |u: f32, v: f32| {
        let rest = w.y + v * w.h;
        // In the end all of it is at the dock; a part that came there waits.
        let y = (rest + slide * (end - w.y)).min(mix((w.y + w.h).max(end), end, bend));
        let way = smooth((y - w.y) / (end - w.y).max(1.0)) * bend;
        (mix(w.x, neck.0, way) + u * mix(w.w, neck.1, way), y)
    };
    draw(bar, c, f, &at, 1.0 - smooth((run - 0.88) / 0.12));
    // Its icon stands in the dock as the last of it goes in.
    let shown = smooth((run - 0.62) / 0.3);
    if shown > 0.0 && run < 1.0 {
        let side = f.icon_size;
        let (x, y) = (t.x + (t.w - side) / 2.0, t.y + (t.h - side) / 2.0);
        window_motion::draw_icon(bar, c, Rect { x, y, w: side, h: side }, shown);
    }
}
