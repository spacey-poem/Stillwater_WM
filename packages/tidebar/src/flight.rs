//! Tidebar's own minimize and restore (docs/plugins.md "Bars that animate windows"): the window is water.
//!
//! Minimizing, it pours into its place on the bar: the edge nearest the bar goes first, narrowing and swaying,
//! the rest is drawn after it; it takes the tide's colour on the way, with a line of foam at its front, and the
//! place it lands in rings. Coming back it is the same run backwards, so it stands exactly where the window is
//! when it is over. The popouts, the launcher and the menus (a flight with no app id) pour out of their button on the
//! bar and back the same way. The host hands over the window's picture to bend, never to read.

use std::cell::Cell;
use std::f32::consts::TAU;

use crate::stillwater::plugin::draw::{Blend, Canvas, Sampling, Vertex};
use crate::stillwater::plugin::surface::Surface;
use crate::stillwater::plugin::types::{Point, Rect};
use crate::stillwater::plugin::window_motion::{self, Flight};
use crate::stillwater::plugin::theme;

const COLS: usize = 16;
const ROWS: usize = 28;
const LEAD: f32 = 0.55; // how far the first edge is ahead of the last, of the whole time

thread_local! {
    // Popouts' frames, opening and closing, for the tests.
    static POPPED: Cell<(u32, u32)> = const { Cell::new((0, 0)) };
    // Frames drawn minimizing and restoring, and how far each got.
    static SEEN: Cell<(u32, f32, u32, f32)> = Cell::new((0, 0.0, 0, 0.0));
}

pub fn report() -> String {
    let (a, b, c, d) = SEEN.with(|s| s.replace((0, 0.0, 0, 0.0)));
    let (o, z) = POPPED.with(|s| s.replace((0, 0)));
    format!("minimize frames={a} last={b:.2}; restore frames={c} last={d:.2}; popout open={o} close={z}")
}

fn smooth(t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}
fn mix(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}
fn ramp(t: f32, from: f32, to: f32) -> f32 {
    smooth((t - from) / (to - from))
}
/// 0xAARRGGBB: `a` to `b`, at `alpha`.
fn blend(a: u32, b: u32, t: f32, alpha: f32) -> u32 {
    let part = |shift: u32| mix((a >> shift & 255) as f32, (b >> shift & 255) as f32, t).round() as u32;
    (((alpha.clamp(0.0, 1.0) * 255.0).round() as u32) << 24) | part(16) << 16 | part(8) << 8 | part(0)
}

/// The window as water, `run` of the way into its tile (0: at rest).
struct Pour<'a> {
    f: &'a Flight,
    run: f32,
    vertical: bool, // it moves up or down (a bar along the top or bottom), else sideways
    forward: bool,  // toward larger coordinates
}

impl Pour<'_> {
    /// How far the part of it `v` down (or across) is on its way: the part nearest the bar leads.
    fn gone(&self, v: f32) -> f32 {
        let behind = if self.forward { 1.0 - v } else { v };
        ((self.run * (1.0 + LEAD)) - LEAD * behind).clamp(0.0, 1.0)
    }
    /// Where its point (u, v), 0..1 along the bar and toward it, is now.
    fn at(&self, u: f32, v: f32) -> (f32, f32) {
        let (w, t) = (&self.f.window_rect, &self.f.tile);
        let (along, across, t_along, t_across) = if self.vertical {
            ((w.x, w.w), (w.y, w.h), (t.x, t.w), (t.y, t.h))
        } else {
            ((w.y, w.h), (w.x, w.w), (t.y, t.h), (t.x, t.w))
        };
        let g = self.gone(v);
        let narrow = smooth(g);
        // It ends as a drop in the middle of its tile.
        let drop = (t_along.0 + t_along.1 * 0.2, t_along.1 * 0.6);
        let sway = (v * 1.3 + self.run * 1.6) * TAU;
        let a = mix(along.0 + u * along.1, drop.0 + u * drop.1, narrow) + sway.sin() * along.1.min(420.0) * 0.045 * (4.0 * g * (1.0 - g));
        let c = mix(across.0 + v * across.1, t_across.0 + t_across.1 * (0.25 + 0.5 * v), g * g * (1.6 - 0.6 * g));
        if self.vertical {
            (a, c)
        } else {
            (c, a)
        }
    }
    /// Its edge, all the way round: the round corners at rest, bent with the rest of it.
    fn outline(&self, radius: f32) -> Vec<Point> {
        let w = &self.f.window_rect;
        let (along, across) = if self.vertical { (w.w, w.h) } else { (w.h, w.w) };
        let r = radius.clamp(0.5, along.min(across) / 2.0);
        let mut out = Vec::new();
        // Each corner's quarter circle, then the side after it.
        for (k, (cu, cv)) in [(r, r), (along - r, r), (along - r, across - r), (r, across - r)].into_iter().enumerate() {
            for i in 0..=10 {
                let a = (k as f32 + 2.0 + i as f32 / 10.0) * TAU / 4.0;
                out.push((cu + r * a.cos(), cv + r * a.sin()));
            }
            let (from, to) = [((r, 0.0), (along - r, 0.0)), ((along, r), (along, across - r)), ((along - r, across), (r, across)), ((0.0, across - r), (0.0, r))][k];
            let n = if k % 2 == 1 { 48 } else { 8 };
            out.extend((1..n).map(|i| i as f32 / n as f32).map(|t| (mix(from.0, to.0, t), mix(from.1, to.1, t))));
        }
        out.into_iter().map(|(u, v)| self.at(u / along, v / across)).map(|(x, y)| Point { x, y }).collect()
    }
    /// The picture on it, its edge drawn on a pixel and a half further all round: the host cuts it to the
    /// outline. (`us`, `vs`: with the ends twice, `overlapped`.)
    fn mesh(&self, us: &[f32], vs: &[f32], ink: impl Fn(f32) -> u32) -> (Vec<Vertex>, Vec<u16>) {
        let mut out = Vec::with_capacity(us.len() * vs.len());
        let away = |a: (f32, f32), b: (f32, f32)| {
            let (dx, dy) = (a.0 - b.0, a.1 - b.1);
            let k = 1.5 / dx.hypot(dy).max(0.01);
            (dx * k, dy * k)
        };
        for (j, &v) in vs.iter().enumerate() {
            for (i, &u) in us.iter().enumerate() {
                let (mut x, mut y) = self.at(u, v);
                if i == 0 || i + 1 == us.len() {
                    let d = away((x, y), self.at(us[if i == 0 { 2 } else { i - 2 }], v));
                    (x, y) = (x + d.0, y + d.1);
                }
                if j == 0 || j + 1 == vs.len() {
                    let d = away(self.at(u, v), self.at(u, vs[if j == 0 { 2 } else { j - 2 }]));
                    (x, y) = (x + d.0, y + d.1);
                }
                let (tu, tv) = if self.vertical { (u, v) } else { (v, u) };
                out.push(Vertex { x, y, u: tu, v: tv, color: ink(self.gone(v)) });
            }
        }
        let n = us.len();
        let mut tris = Vec::with_capacity((n - 1) * (vs.len() - 1) * 6);
        for j in 0..vs.len() - 1 {
            for i in 0..n - 1 {
                let a = (j * n + i) as u16;
                let b = a + n as u16;
                tris.extend_from_slice(&[a, a + 1, b, a + 1, b + 1, b]);
            }
        }
        (out, tris)
    }
}

fn steps(n: usize) -> Vec<f32> {
    (0..=n).map(|i| i as f32 / n as f32).collect()
}

/// `n` steps, each end twice.
fn overlapped(n: usize) -> Vec<f32> {
    std::iter::once(0.0).chain(steps(n)).chain(std::iter::once(1.0)).collect()
}

fn ring(c: &Canvas, x: f32, y: f32, r: f32, thick: f32, color: u32, alpha: f32) {
    const N: u16 = 48;
    let mut vs = Vec::new();
    let mut is = Vec::new();
    for i in 0..=N {
        let (s, k) = (i as f32 / N as f32 * TAU).sin_cos();
        for (d, a) in [(-thick, 0.0), (0.0, alpha), (thick, 0.0)] {
            let q = (r + d).max(0.0);
            vs.push(Vertex { x: x + k * q, y: y + s * q, u: 0.0, v: 0.0, color: blend(color, color, 0.0, a) });
        }
        if i < N {
            let a = i * 3;
            is.extend_from_slice(&[a, a + 1, a + 3, a + 1, a + 4, a + 3, a + 1, a + 2, a + 4, a + 2, a + 5, a + 4]);
        }
    }
    c.draw_mesh(None, &vs, &is, 1.0, Blend::Normal, Sampling::Linear);
}

/// What the next flights do wrong ("slow", "trap", "hang"), for the tests.
#[cfg(feature = "faults")]
pub mod faults {
    use std::cell::RefCell;
    thread_local! { static WHAT: RefCell<String> = RefCell::new(String::new()); }
    pub fn set(what: &str) {
        WHAT.with(|w| *w.borrow_mut() = what.into());
    }
    pub fn strike(progress: f32) {
        let what = WHAT.with(|w| w.borrow().clone());
        let from = crate::stillwater::plugin::host::now_ms();
        match what.as_str() {
            "slow" => while crate::stillwater::plugin::host::now_ms() - from < 25 {},
            "trap" if progress > 0.3 => panic!("on purpose"),
            "hang" if progress > 0.3 => loop {
                std::hint::black_box(from);
            },
            _ => {}
        }
    }
}

pub fn paint(bar: &Surface, c: &Canvas, f: &Flight) {
    #[cfg(feature = "faults")]
    faults::strike(f.progress);
    if f.app_id.is_empty() {
        POPPED.with(|s| s.set((s.get().0 + u32::from(!f.minimizing), s.get().1 + u32::from(f.minimizing))));
    } else {
        SEEN.with(|s| {
            let v = s.get();
            s.set(if f.minimizing { (v.0 + 1, f.progress, v.2, v.3) } else { (v.0, v.1, v.2 + 1, f.progress) });
        });
    }
    let p = theme::current_palette();
    let (w, t) = (&f.window_rect, &f.tile);
    let (tx, ty) = (t.x + t.w / 2.0, t.y + t.h / 2.0);
    // Out it goes gently and lands fast; back it comes fast and settles.
    let time = if f.minimizing { f.progress } else { 1.0 - f.progress };
    let run = if f.minimizing { time.powf(1.35) } else { time.powf(1.7) };
    // Which way the bar is from the window: by where the tile is on the canvas.
    let (dx, dy) = (tx - (w.x + w.w / 2.0), ty - (w.y + w.h / 2.0));
    let vertical = ty > w.y + w.h || ty < w.y || (dy.abs() > dx.abs() && tx > w.x && tx < w.x + w.w);
    let pour = Pour { f, run, vertical, forward: if vertical { dy >= 0.0 } else { dx >= 0.0 } };
    // At the end it is in its tile, which shows the app itself: gone by then.
    let whole = 1.0 - ramp(run, 0.84, 1.0);
    let water = p.primary & 0xff_ffff;

    if whole > 0.0 {
        window_motion::draw_glass(bar, c, &pour.outline(f.window_radius), whole);
        // The window, in the tide's colour more and more: in the glass, its edge light over it.
        let (v, i) = pour.mesh(&overlapped(COLS), &overlapped(ROWS), |g| blend(0xff_ffff, water, 0.55 * smooth(g), 1.0));
        window_motion::draw_window(bar, c, &v, &i, whole);
        // Foam along its front.
        let foam = ramp(run, 0.03, 0.2) * whole;
        if foam > 0.0 {
            let front = if pour.forward { 1.0 } else { 0.0 };
            let mut fv = Vec::new();
            let mut fi: Vec<u16> = Vec::new();
            for i in 0..=COLS {
                let u = i as f32 / COLS as f32;
                let (x, y) = pour.at(u, front);
                let ends = (4.0 * u * (1.0 - u)).sqrt();
                let bob = (u * 3.0 + run * 5.0) * TAU;
                let thick = (3.0 + 1.5 * bob.sin()) * ends + 0.5;
                for (d, a) in [(-thick, 0.0), (0.0, 0.9 * ends), (thick, 0.0)] {
                    let (x, y) = if vertical { (x, y + d) } else { (x + d, y) };
                    fv.push(Vertex { x, y, u: 0.0, v: 0.0, color: blend(p.primary, 0xff_ffff, 0.45, a) });
                }
                if i < COLS {
                    let a = (i * 3) as u16;
                    fi.extend_from_slice(&[a, a + 1, a + 3, a + 1, a + 4, a + 3, a + 1, a + 2, a + 4, a + 2, a + 5, a + 4]);
                }
            }
            c.draw_mesh(None, &fv, &fi, foam, Blend::Normal, Sampling::Linear);
        }
        // The app's icon rides in the middle of it and comes to its place on the bar.
        let shown = ramp(run, 0.35, 0.6) * whole;
        if shown > 0.0 && !f.app_id.is_empty() {
            let (x, y) = pour.at(0.5, 0.5);
            let k = ramp(run, 0.6, 1.0);
            let side = mix(f.icon_size * 1.9, f.icon_size, k);
            let (x, y) = (mix(x, tx, k), mix(y, ty, k));
            window_motion::draw_icon(bar, c, Rect { x: x - side / 2.0, y: y - side / 2.0, w: side, h: side }, shown);
        }
    }
    // Rings where it went in (or came out).
    for delay in [0.0, 0.14] {
        let k = ((time - 0.68 - delay) / 0.3).clamp(0.0, 1.0);
        if k > 0.0 && k < 1.0 {
            ring(c, tx, ty, mix(t.h * 0.3, t.h * 0.95, k), 2.4, p.primary, 0.7 * (1.0 - k) * (1.0 - k).sqrt());
        }
    }
}
