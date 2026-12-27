//! The wall, the numerals and the light behind them.
//!
//! The light is the numerals blurred twice, close and far. The blurs are made small, once a minute, as white
//! shapes; a frame only stretches and colours them, so any swell of the light costs two pictures.

use crate::panels::Pen;
use crate::stillwater::plugin::draw::{self, Blend, Canvas, Cap, Effect, Fill, Font, Image, Join, Path, Raster, Sampling, Stop, Vertex};
use crate::stillwater::plugin::draw::Pen as Ink;
use crate::stillwater::plugin::types::{Point, Rect};
use crate::{local, Item};

#[derive(Default)]
pub struct Light {
    lit: f32,  // how much is typed
    key: f32,  // a key just went down
    busy: f32, // checking
    red: f32,  // it was wrong
    up: f32,   // unlocking
    breath: f32,
    last: f64,
    presses: i32,
    tries: i32,
    started: bool,
    want: (f32, f32), // lit, busy: where they go
    leaving: bool,
    glow: Option<Glow>,
}

struct Glow {
    of: (String, u32, u32),
    near: Option<(Image, Rect)>,
    far: Option<(Image, Rect)>,
}

const WIDTH: u8 = 7;
const WEIGHT: u16 = 860;

fn mix(a: u32, b: u32, t: f32) -> u32 {
    let one = |s: u32| {
        let (x, y) = ((a >> s & 255) as f32, (b >> s & 255) as f32);
        ((x + (y - x) * t.clamp(0.0, 1.0)) as u32) << s
    };
    one(24) | one(16) | one(8) | one(0)
}
fn at(c: u32, alpha: f32) -> u32 {
    ((alpha.clamp(0.0, 1.0) * 255.0) as u32) << 24 | c & 0xff_ffff
}
fn ink(fill: Fill) -> Ink {
    Ink { fill, stroke_width: 0.0, cap: Cap::Butt, join: Join::Miter, dash: Vec::new(), dash_offset: 0.0, blend: Blend::Normal, antialias: true }
}

/// The numerals: each digit in a cell of its own width, so the clock never shifts.
struct Digits {
    font: Font,
    cells: Vec<(String, Point)>, // on the baseline
    bounds: Rect,
}

impl Digits {
    fn new(pen: &Pen, text: &str) -> Self {
        let narrow = pen.narrow;
        let size = pen.h * if narrow { 0.21 } else { 0.43 };
        let mut font = Font { family: String::new(), size, weight: WEIGHT, width: WIDTH, italic: false };
        let wide = |f: &Font| (0..10).map(|d| draw::measure_run(&d.to_string(), f).last().copied().unwrap_or(0.0)).fold(1.0, f32::max);
        // Beside the column on a wide screen, across it on a narrow one.
        let most = if narrow { pen.w * 0.8 } else { (pen.w * 0.93 - pen.column - pen.w * 0.06) * 0.92 };
        let mut cell = wide(&font) * 0.96;
        if cell * 2.0 > most {
            font.size *= most / (cell * 2.0);
            cell = most / 2.0;
        }
        let m = draw::metrics_of(&font);
        let line = font.size * 0.84;
        let cap = m.ascent * 0.76; // a digit's height, near enough for any face
        let (x, mid) = (pen.w * 0.06, pen.h * if narrow { 0.24 } else { 0.5 });
        let first = mid + (cap - line) / 2.0;
        let mut cells = Vec::new();
        for (i, c) in text.chars().enumerate() {
            let s = c.to_string();
            let own = draw::measure_run(&s, &font).last().copied().unwrap_or(cell);
            cells.push((s, Point { x: x + cell * (i % 2) as f32 + (cell - own) / 2.0, y: first + line * (i / 2) as f32 }));
        }
        Digits { font, cells, bounds: Rect { x, y: first - cap, w: cell * 2.0, h: line + cap } }
    }
    fn draw(&self, c: &Canvas, color: u32) {
        let p = ink(Fill::Solid(color));
        for (s, at) in &self.cells {
            c.draw_run(s, *at, &self.font, &p);
        }
    }
    /// White, blurred by `sigma`, in a picture `small` times the size: where it belongs.
    fn blurred(&self, sigma: f32, small: f32) -> Option<(Image, Rect)> {
        let pad = sigma * 3.0;
        let r = Rect { x: self.bounds.x - pad, y: self.bounds.y - pad, w: self.bounds.w + pad * 2.0, h: self.bounds.h + pad * 2.0 };
        let raster = Raster::new(((r.w * small).ceil() as u32).clamp(1, 4096), ((r.h * small).ceil() as u32).clamp(1, 4096));
        let c = raster.canvas();
        c.save();
        c.scale(small, small);
        c.translate(-r.x, -r.y);
        c.save();
        c.layer(None, 1.0, Blend::Normal, &[Effect::Blur((sigma, sigma))]);
        self.draw(&c, 0xffff_ffff);
        c.restore();
        c.restore();
        raster.snapshot().ok().map(|i| (i, r))
    }
}

impl Light {
    pub fn step(&mut self, lock: &Item, now: f64) {
        let dt = if self.last > 0.0 { (now - self.last).min(0.05) as f32 } else { 0.0 };
        let (presses, tries) = (lock.num("presses") as i32, lock.num("tries") as i32);
        if self.started && presses != self.presses {
            self.key = 1.0;
        }
        if self.started && tries != self.tries {
            self.red = 1.0;
        }
        let first = !self.started;
        (self.presses, self.tries, self.started) = (presses, tries, true);
        let phase = lock.get("phase");
        self.want = ((lock.num("length") / 12.0).min(1.0), if phase == "checking" { 1.0 } else { 0.0 });
        self.leaving = phase == "unlocking";
        if first {
            self.lit = self.want.0;
        }
        let to = |a: f32, b: f32, rate: f32| if (b - a).abs() < 0.004 { b } else { a + (b - a) * (dt * rate).min(1.0) };
        self.lit = to(self.lit, self.want.0, 6.0);
        self.busy = to(self.busy, self.want.1, 8.0);
        self.key = (self.key - dt * 1.1).max(0.0);
        self.red = (self.red - dt * 0.6).max(0.0);
        self.breath = if self.busy > 0.01 { self.breath + dt } else { 0.0 };
        if self.leaving {
            self.up = (self.up + dt * 1.6).min(1.0);
        }
        self.last = if self.moving() { now } else { 0.0 };
    }

    pub fn moving(&self) -> bool {
        self.key > 0.0 || self.red > 0.0 || self.busy > 0.0 || self.lit != self.want.0 || (self.leaving && self.up < 1.0)
    }

    pub fn paint(&mut self, c: &Canvas, pen: &Pen) {
        let (_, h, m) = local();
        let h = if pen.half_day { (h + 11) % 12 + 1 } else { h };
        let text = format!("{h:02}{m:02}");
        let digits = Digits::new(pen, &text);
        let of = (text, pen.w as u32, pen.h as u32);
        if self.glow.as_ref().is_none_or(|g| g.of != of) {
            let (near, far) = (pen.w * 0.008, pen.w * 0.045);
            self.glow = Some(Glow { of, near: digits.blurred(near, (8.0 / near).min(1.0)), far: digits.blurred(far, (8.0 / far).min(1.0)) });
        }
        // Red at once, then slowly back.
        let red = (self.red * 1.8).min(1.0);
        #[allow(unused_mut)]
        let mut s = pen.glow.map(|g| mix(g, pen.red, red));
        #[cfg(feature = "faults")]
        if let Some(ok) = crate::faults::VERDICT.with(|v| v.get()) {
            s = [if ok { 0xff00_ff00 } else { 0xffff_0000 }; 3];
        }
        let breath = self.busy * (0.5 - 0.5 * (self.breath * std::f32::consts::TAU / 1.6).cos());

        // The wall.
        c.clear(pen.wall);
        let level = 0.55 + 0.3 * self.lit + 0.35 * self.key + 0.4 * self.up + 0.3 * breath;
        let (w, h) = (pen.w, pen.h);
        let x = if pen.narrow { w * 0.4 } else { digits.bounds.x + digits.bounds.w * 0.5 };
        let r = w.max(h * 0.9) * 0.42;
        for (dx, y, s) in [(-0.1, if pen.narrow { 0.14 } else { 0.3 }, s[0]), (0.0, if pen.narrow { 0.24 } else { 0.5 }, s[1]), (0.12, if pen.narrow { 0.36 } else { 0.72 }, s[2])] {
            let a = 0.34 * level * if pen.dark { 1.0 } else { 1.15 };
            // Many stops along a falling curve: no edge where the light ends.
            let stops = (0..=12).map(|i| i as f32 / 12.0).map(|t| Stop { offset: t, color: at(s, a * (1.0 - t).powf(2.2)) }).collect();
            let centre = Point { x: x + dx * w, y: y * h };
            let p = Path::new();
            let (l, t, rr, b) = ((centre.x - r).max(0.0), (centre.y - r).max(0.0), (centre.x + r).min(w), (centre.y + r).min(h));
            p.move_to(Point { x: l, y: t });
            p.line_to(Point { x: rr, y: t });
            p.line_to(Point { x: rr, y: b });
            p.line_to(Point { x: l, y: b });
            p.close();
            c.draw_path(&p, &ink(Fill::Radial((centre, r, stops))));
        }

        // The lamp.
        if let Some(g) = &self.glow {
            let far = (0.5 + 0.35 * self.lit + 0.4 * self.key + 0.3 * breath + 0.3 * self.up).min(1.0);
            let near = (0.55 + 0.3 * self.lit + 0.45 * self.key + 0.3 * breath + 0.3 * self.up).min(1.0);
            for (picture, a) in [(&g.far, far), (&g.near, near)] {
                if let Some((image, r)) = picture {
                    coloured(c, image, *r, digits.bounds, s, a);
                }
            }
        }
        digits.draw(c, pen.numerals);
    }
}

/// `image` (white) stretched over `r`, in the three colours along a slant across `of`.
fn coloured(c: &Canvas, image: &Image, r: Rect, of: Rect, s: [u32; 3], alpha: f32) {
    const N: usize = 20;
    let (dx, dy) = (0.866, 0.5);
    let long = of.w * dx + of.h * dy;
    let (cx, cy) = (of.x + of.w / 2.0, of.y + of.h / 2.0);
    let mut vs = Vec::with_capacity((N + 1) * (N + 1));
    let mut is = Vec::with_capacity(N * N * 6);
    for j in 0..=N {
        for i in 0..=N {
            let (u, v) = (i as f32 / N as f32, j as f32 / N as f32);
            let (x, y) = (r.x + r.w * u, r.y + r.h * v);
            let t = (((x - cx) * dx + (y - cy) * dy) / long + 0.5).clamp(0.0, 1.0) * 2.0;
            let color = if t < 1.0 { mix(s[0], s[1], t) } else { mix(s[1], s[2], t - 1.0) };
            vs.push(Vertex { x, y, u, v, color: color | 0xff00_0000 });
            if i < N && j < N {
                let a = (j * (N + 1) + i) as u16;
                let n = N as u16 + 1;
                is.extend([a, a + 1, a + n, a + 1, a + n + 1, a + n]);
            }
        }
    }
    c.draw_mesh(Some(image), &vs, &is, alpha, Blend::Normal, Sampling::Smooth);
}
