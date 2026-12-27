//! A window on its way into the bar or back, and our popouts out of their button and back (manifest
//! `windowMotion`, `popoutMotion`). The host has the clock and the window's picture; we say where each
//! point of it is. Here it folds like a sail: the edge nearest the bar goes first.
//!
//! To make it your own, change `Fold::at`: everything else follows it.

use std::cell::Cell;

use crate::stillwater::plugin::draw::{Canvas, Vertex};
use crate::stillwater::plugin::surface::Surface;
use crate::stillwater::plugin::types::{Point, Rect};
use crate::stillwater::plugin::window_motion::{self, Flight};

const COLS: usize = 12;
const ROWS: usize = 24;
const LEAD: f32 = 0.5; // how far the first edge is ahead of the last, of the whole way

thread_local! {
    /// Frames drawn into the bar and out of it, windows' and popouts', for the tests.
    static SEEN: Cell<[u32; 4]> = const { Cell::new([0; 4]) };
}
pub fn report() -> String {
    let [a, b, c, d] = SEEN.with(|s| s.replace([0; 4]));
    format!("flight minimize={a} restore={b} open={d} close={c}")
}

fn mix(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}
fn smooth(t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

struct Fold<'a> {
    from: &'a Rect,
    to: &'a Rect,
    /// 0: at rest where the window is, exactly. 1: in its place on the bar.
    run: f32,
}

impl Fold<'_> {
    /// Where the window's point (u, v), 0..1 across and down it, is now. The bar is below: v = 1 leads.
    /// (A bar on another edge: let the side nearest it lead.)
    fn at(&self, u: f32, v: f32) -> (f32, f32) {
        let gone = (self.run * (1.0 + LEAD) - LEAD * (1.0 - v)).clamp(0.0, 1.0);
        let (w, t) = (self.from, self.to);
        let x = mix(w.x + u * w.w, t.x + u * t.w, smooth(gone));
        let y = mix(w.y + v * w.h, t.y + v * t.h, gone * gone);
        (x, y)
    }

    /// Its edge all the way round, the round corners bent with it: what the host puts glass, rim and shadow on.
    fn outline(&self, radius: f32) -> Vec<Point> {
        let (w, h) = (self.from.w, self.from.h);
        let r = radius.clamp(0.5, w.min(h) / 2.0);
        let mut flat = Vec::new();
        let corners = [(r, r, 2.0), (w - r, r, 3.0), (w - r, h - r, 0.0), (r, h - r, 1.0)];
        for (i, &(x, y, quarter)) in corners.iter().enumerate() {
            flat.extend((0..=8).map(|k| {
                let (s, c) = ((quarter + k as f32 / 8.0) * std::f32::consts::FRAC_PI_2).sin_cos();
                (x + r * c, y + r * s)
            }));
            // The side to the next corner: points close together, on the straight ones too. The host rounds the line
            // into arcs, and next to a corner a long gap would bulge.
            let (a, n) = (*flat.last().unwrap(), if i % 2 == 1 { 48 } else { 32 });
            let b = [(w - r, 0.0), (w, h - r), (r, h), (0.0, r)][i];
            flat.extend((1..n).map(|k| k as f32 / n as f32).map(|t| (mix(a.0, b.0, t), mix(a.1, b.1, t))));
        }
        flat.into_iter().map(|(x, y)| self.at(x / w, y / h)).map(|(x, y)| Point { x, y }).collect()
    }

    /// The picture on it. The host cuts it to the outline, so its rim goes 1.5 px further; that rim is a row
    /// of cells of its own (each end is there twice), or the whole outer cells would be stretched.
    fn mesh(&self) -> (Vec<Vertex>, Vec<u16>) {
        let ends = |n: usize| -> Vec<(f32, f32)> {
            let mut s: Vec<(f32, f32)> = (0..=n).map(|i| (i as f32 / n as f32, 0.0)).collect();
            s.insert(0, (0.0, -1.5));
            s.push((1.0, 1.5));
            s
        };
        let (us, vs) = (ends(COLS), ends(ROWS));
        let mut points = Vec::new();
        for &(v, dy) in &vs {
            for &(u, dx) in &us {
                let (x, y) = self.at(u, v);
                points.push(Vertex { x: x + dx, y: y + dy, u, v, color: 0xffff_ffff });
            }
        }
        let n = us.len();
        let mut triangles = Vec::new();
        for j in 0..vs.len() - 1 {
            for i in 0..n - 1 {
                let (a, b) = ((j * n + i) as u16, ((j + 1) * n + i) as u16);
                triangles.extend_from_slice(&[a, a + 1, b, a + 1, b + 1, b]);
            }
        }
        (points, triangles)
    }
}

pub fn paint(bar: &Surface, c: &Canvas, f: &Flight) {
    let popout = f.app_id.is_empty();
    SEEN.with(|s| {
        let mut n = s.get();
        n[usize::from(popout) * 2 + usize::from(!f.minimizing)] += 1;
        s.set(n);
    });
    // `progress` is even in time. In: gently off, fast in. Out: fast, then it settles.
    let run = if f.minimizing { f.progress.powf(1.3) } else { (1.0 - f.progress).powf(1.8) };
    let fold = Fold { from: &f.window_rect, to: &f.tile, run };
    // The place on the bar shows the app itself: gone when it is there.
    let whole = 1.0 - smooth((run - 0.8) / 0.2);
    if whole <= 0.0 {
        return;
    }
    // The glass first: the picture after it lies in it, under the edge's light, as at rest.
    window_motion::draw_glass(bar, c, &fold.outline(f.window_radius), whole);
    let (points, triangles) = fold.mesh();
    window_motion::draw_window(bar, c, &points, &triangles, whole);
    // An app's icon rides along and comes to its place.
    let shown = smooth((run - 0.35) / 0.25) * whole;
    if !popout && shown > 0.0 {
        let (x, y) = fold.at(0.5, 0.5);
        let side = mix(f.icon_size * 1.6, f.icon_size, run);
        window_motion::draw_icon(bar, c, Rect { x: x - side / 2.0, y: y - side / 2.0, w: side, h: side }, shown);
    }
}
