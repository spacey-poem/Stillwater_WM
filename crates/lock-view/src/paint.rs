//! A picture being drawn: rows of BGRX, what is under always opaque, sizes in logical px. No GPU: a lock screen stands still
//! nearly always, and this has nothing to load at sign-in.

use std::rc::Rc;

use crate::look::Rgb;

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Rect {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}
pub fn rect(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}
impl Rect {
    pub fn right(&self) -> f32 {
        self.x + self.w
    }
    pub fn bottom(&self) -> f32 {
        self.y + self.h
    }
    pub fn mid(&self) -> (f32, f32) {
        (self.x + self.w / 2.0, self.y + self.h / 2.0)
    }
    pub fn grown(&self, d: f32) -> Rect {
        rect(self.x - d, self.y - d, self.w + d * 2.0, self.h + d * 2.0)
    }
    pub fn has(&self, x: f32, y: f32) -> bool {
        x >= self.x && x < self.right() && y >= self.y && y < self.bottom()
    }
    /// A disc, or a square box, around a point.
    pub fn around(x: f32, y: f32, d: f32) -> Rect {
        rect(x - d / 2.0, y - d / 2.0, d, d)
    }
}

/// How much of each pixel something covers; `x`, `y`: where its corner goes from where it is put, in px.
#[derive(Default)]
pub struct Mask {
    pub x: i32,
    pub y: i32,
    pub w: usize,
    pub px: Vec<u8>,
}
/// RGBA, premultiplied.
pub struct Image {
    pub w: usize,
    pub h: usize,
    pub px: Vec<u8>,
}

pub struct Canvas {
    pub w: usize,
    pub h: usize,
    pub scale: f32,
    pub px: Vec<u8>,
    /// All that is drawn is this much of itself.
    pub alpha: f32,
}

#[inline]
fn over(px: &mut [u8], c: [u32; 3], a: u32) {
    // a: 0-256
    for (p, v) in px.iter_mut().zip(c) {
        *p = ((*p as u32 * (256 - a) + v * a + 128) >> 8) as u8;
    }
}
fn bgr(c: Rgb) -> [u32; 3] {
    [c[2], c[1], c[0]].map(|v| (v + 0.5).clamp(0.0, 255.0) as u32)
}
/// How far (x, y) is from a rounded rectangle's edge; inside is negative.
#[inline]
pub fn round_distance(x: f32, y: f32, r: &Rect, k: f32) -> f32 {
    let qx = (x - r.x - r.w / 2.0).abs() - r.w / 2.0 + k;
    let qy = (y - r.y - r.h / 2.0).abs() - r.h / 2.0 + k;
    qx.max(0.0).hypot(qy.max(0.0)) + qx.max(qy).min(0.0) - k
}

impl Canvas {
    pub fn new(w: usize, h: usize, scale: f32) -> Self {
        Canvas { w, h, scale, px: vec![0; w * h * 4], alpha: 1.0 }
    }

    /// Every px of `r` (logical) with how much of it a shape covers: `f(x, y)` in px.
    fn cover(&mut self, r: Rect, mut f: impl FnMut(f32, f32, &mut [u8])) {
        let s = self.scale;
        let x0 = ((r.x * s).floor() - 1.0).max(0.0) as usize;
        let y0 = ((r.y * s).floor() - 1.0).max(0.0) as usize;
        let x1 = (((r.right() * s).ceil() + 1.0).max(0.0) as usize).min(self.w);
        let y1 = (((r.bottom() * s).ceil() + 1.0).max(0.0) as usize).min(self.h);
        if x0 >= x1 {
            return;
        }
        for y in y0..y1 {
            let row = &mut self.px[(y * self.w + x0) * 4..(y * self.w + x1) * 4];
            for (i, p) in row.chunks_exact_mut(4).enumerate() {
                f((x0 + i) as f32 + 0.5, y as f32 + 0.5, p);
            }
        }
    }
    fn scaled(&self, r: Rect) -> Rect {
        let s = self.scale;
        rect(r.x * s, r.y * s, r.w * s, r.h * s)
    }

    pub fn fill(&mut self, r: Rect, k: f32, c: Rgb, a: f32) {
        self.sweep(r, k, &[c], a);
    }
    /// A rounded rectangle in several colours, corner to corner.
    pub fn sweep(&mut self, r: Rect, k: f32, c: &[Rgb], a: f32) {
        let (q, a) = (self.scaled(r), (self.alpha * a).clamp(0.0, 1.0) * 256.0);
        if a < 1.0 || r.w <= 0.0 || r.h <= 0.0 {
            return;
        }
        let k = (k * self.scale).min(q.w / 2.0).min(q.h / 2.0);
        let one = bgr(c[0]);
        self.cover(r, |x, y, p| {
            let d = (0.5 - round_distance(x, y, &q, k)).clamp(0.0, 1.0);
            if d > 0.0 {
                let v = if c.len() < 2 {
                    one
                } else {
                    let t = (((x - q.x) / q.w + (y - q.y) / q.h) / 2.0).clamp(0.0, 1.0) * (c.len() - 1) as f32;
                    let i = (t as usize).min(c.len() - 2);
                    bgr(crate::look::mix(c[i], c[i + 1], t - i as f32))
                };
                over(p, v, (a * d) as u32);
            }
        });
    }
    /// Its outline, `line` wide, inside its edge.
    pub fn ring(&mut self, r: Rect, k: f32, line: f32, c: Rgb, a: f32) {
        let (q, a, line) = (self.scaled(r), (self.alpha * a).clamp(0.0, 1.0) * 256.0, line * self.scale);
        if a < 1.0 {
            return;
        }
        let k = (k * self.scale).min(q.w / 2.0).min(q.h / 2.0);
        let v = bgr(c);
        self.cover(r, |x, y, p| {
            let d = round_distance(x, y, &q, k);
            let on = (0.5 - d).clamp(0.0, 1.0) - (0.5 - d - line).clamp(0.0, 1.0);
            if on > 0.0 {
                over(p, v, (a * on) as u32);
            }
        });
    }
    pub fn disc(&mut self, x: f32, y: f32, d: f32, c: Rgb, a: f32) {
        self.fill(Rect::around(x, y, d), d / 2.0, c, a);
    }

    /// `m` with its place at (x, y), logical px, set on a whole px.
    pub fn mask(&mut self, m: &Mask, x: f32, y: f32, c: Rgb, a: f32) {
        let a = ((self.alpha * a).clamp(0.0, 1.0) * 256.0) as u32;
        let (x, y) = ((x * self.scale).round() as i64 + m.x as i64, (y * self.scale).round() as i64 + m.y as i64);
        let v = bgr(c);
        let from = (-x).max(0) as usize;
        let to = (self.w as i64 - x).clamp(0, m.w as i64) as usize;
        if a == 0 || from >= to {
            return;
        }
        for (j, line) in m.px.chunks_exact(m.w).enumerate() {
            let at = y + j as i64;
            if at < 0 || at >= self.h as i64 {
                continue;
            }
            let start = (at as usize * self.w + (x + from as i64) as usize) * 4;
            for (p, on) in self.px[start..].chunks_exact_mut(4).zip(&line[from..to]) {
                if *on > 0 {
                    over(p, v, a * (*on as u32 + 1) >> 8);
                }
            }
        }
    }

    /// A picture filling `r` (cut at its sides where it has another form), its corners round.
    pub fn image(&mut self, i: &Image, r: Rect, k: f32, a: f32) {
        let (q, alpha) = (self.scaled(r), (self.alpha * a).clamp(0.0, 1.0));
        if i.w == 0 || i.h == 0 || q.w <= 0.0 || alpha <= 0.0 {
            return;
        }
        let k = (k * self.scale).min(q.w / 2.0).min(q.h / 2.0);
        let z = (i.w as f32 / q.w).min(i.h as f32 / q.h);
        let (ox, oy) = ((i.w as f32 - q.w * z) / 2.0, (i.h as f32 - q.h * z) / 2.0);
        // Made smaller: so many of its px, evenly, for each of ours.
        let n = (z.ceil() as usize).clamp(1, 8);
        self.cover(r, |x, y, p| {
            let on = (0.5 - round_distance(x, y, &q, k)).clamp(0.0, 1.0);
            if on <= 0.0 {
                return;
            }
            let mut sum = [0.0f32; 4];
            for j in 0..n {
                for l in 0..n {
                    let u = (x - 0.5 + (l as f32 + 0.5) / n as f32 - q.x) * z + ox - 0.5;
                    let v = (y - 0.5 + (j as f32 + 0.5) / n as f32 - q.y) * z + oy - 0.5;
                    let (u, v) = (u.clamp(0.0, (i.w - 1) as f32), v.clamp(0.0, (i.h - 1) as f32));
                    let (iu, iv) = (u as usize, v as usize);
                    let (fu, fv) = (u - iu as f32, v - iv as f32);
                    for (dx, dy, w) in [(0, 0, (1.0 - fu) * (1.0 - fv)), (1, 0, fu * (1.0 - fv)), (0, 1, (1.0 - fu) * fv), (1, 1, fu * fv)] {
                        let at = ((iv + dy).min(i.h - 1) * i.w + (iu + dx).min(i.w - 1)) * 4;
                        for (s, c) in sum.iter_mut().zip(&i.px[at..at + 4]) {
                            *s += *c as f32 * w;
                        }
                    }
                }
            }
            let k = on * alpha / (n * n) as f32;
            let keep = 1.0 - sum[3] * k / 255.0;
            for (c, s) in [(0, 2), (1, 1), (2, 0)] {
                p[c] = (p[c] as f32 * keep + sum[s] * k + 0.5).min(255.0) as u8;
            }
        });
    }

    /// Another whole picture stretched into `r`, its corners round (a card growing into the screen).
    pub fn picture(&mut self, from: &Canvas, r: Rect, k: f32, a: f32) {
        let (q, a) = (self.scaled(r), (self.alpha * a).clamp(0.0, 1.0) * 256.0);
        if q.w < 1.0 || q.h < 1.0 || a < 1.0 {
            return;
        }
        let k = (k * self.scale).min(q.w / 2.0).min(q.h / 2.0);
        let (zx, zy) = (from.w as f32 / q.w, from.h as f32 / q.h);
        let (w, h) = (self.w, self.h);
        rows(&mut self.px, w, h, |y, row| {
            let y = y as f32 + 0.5;
            if y < q.y - 1.0 || y > q.bottom() + 1.0 {
                return;
            }
            let v = ((y - q.y) * zy - 0.5).clamp(0.0, (from.h - 1) as f32);
            let (iv, fv) = (v as usize, (v.fract() * 256.0) as u32);
            let top = &from.px[iv * from.w * 4..][..from.w * 4];
            let low = &from.px[(iv + 1).min(from.h - 1) * from.w * 4..][..from.w * 4];
            let x0 = (q.x - 1.0).max(0.0) as usize;
            let x1 = ((q.right() + 1.0).max(0.0) as usize).min(w);
            for i in x0..x1.max(x0) {
                let x = i as f32 + 0.5;
                let on = (0.5 - round_distance(x, y, &q, k)).clamp(0.0, 1.0);
                if on <= 0.0 {
                    continue;
                }
                let u = ((x - q.x) * zx - 0.5).clamp(0.0, (from.w - 1) as f32);
                let (iu, fu) = (u as usize * 4, (u.fract() * 256.0) as u32);
                let ju = (iu + 4).min((from.w - 1) * 4);
                let c = std::array::from_fn(|n| {
                    let t = top[iu + n] as u32 * (256 - fu) + top[ju + n] as u32 * fu;
                    let l = low[iu + n] as u32 * (256 - fu) + low[ju + n] as u32 * fu;
                    (t * (256 - fv) + l * fv) >> 16
                });
                over(&mut row[i * 4..i * 4 + 3], c, (a * on) as u32);
            }
        });
    }
}

/// Every row of a picture, by as many threads as help.
pub fn rows(px: &mut [u8], w: usize, h: usize, f: impl Fn(usize, &mut [u8]) + Sync) {
    let n = if w * h < 100_000 { 1 } else { std::thread::available_parallelism().map_or(2, |n| n.get()).min(8) };
    let part = h.div_ceil(n).max(1);
    if n == 1 {
        return px.chunks_exact_mut(w * 4).enumerate().for_each(|(y, row)| f(y, row));
    }
    std::thread::scope(|s| {
        for (i, band) in px.chunks_mut(part * w * 4).enumerate() {
            let f = &f;
            s.spawn(move || band.chunks_exact_mut(w * 4).enumerate().for_each(|(y, row)| f(i * part + y, row)));
        }
    });
}

// ---- the small pictures ------------------------------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub enum Glyph {
    Power,
    Sleep,
    ScreenOff,
    Restart,
    Eye,
    EyeOff,
    Previous,
    Play,
    Pause,
    Next,
    Up,
    Down,
    Cup,
    People,
    Close,
    Apps,
    Note,
    Plug,
    Bolt,
    Wifi,
    NoWifi,
}

/// Drawn with lines in a box of 24, as large as `px`.
pub fn glyph(g: Glyph, px: f32) -> Rc<Mask> {
    use tiny_skia::{FillRule, LineCap, LineJoin, Paint, PathBuilder, Pixmap, Stroke, Transform};
    const FINE: usize = 4;
    let side = (px.ceil() as usize).clamp(1, 512);
    let mut p = PathBuilder::new();
    let line = |p: &mut PathBuilder, pts: &[(f32, f32)], close: bool| {
        for (i, (x, y)) in pts.iter().enumerate() {
            if i == 0 { p.move_to(*x, *y) } else { p.line_to(*x, *y) }
        }
        if close {
            p.close();
        }
    };
    let arc = |p: &mut PathBuilder, x: f32, y: f32, r: f32, from: f32, to: f32, go_on: bool| {
        for i in 0..=48 {
            let a = from + (to - from) * i as f32 / 48.0;
            let (x, y) = (x + r * a.cos(), y + r * a.sin());
            if i == 0 && !go_on { p.move_to(x, y) } else { p.line_to(x, y) }
        }
    };
    const TAU: f32 = std::f32::consts::TAU;
    let (mut width, mut fill) = (1.9, false);
    match g {
        Glyph::Power => {
            arc(&mut p, 12.0, 13.0, 7.5, -TAU / 4.0 + 0.75, TAU * 0.75 - 0.75, false);
            line(&mut p, &[(12.0, 3.5), (12.0, 11.5)], false);
        }
        Glyph::Sleep => {
            arc(&mut p, 11.5, 12.5, 8.0, 0.35, TAU * 0.75 - 0.10, false);
            p.cubic_to(7.5, 9.5, 12.5, 17.5, 19.0, 15.2);
            p.close();
        }
        Glyph::ScreenOff => {
            line(&mut p, &[(5.0, 4.5), (19.0, 4.5), (21.0, 6.5), (21.0, 14.5), (19.0, 16.5), (5.0, 16.5), (3.0, 14.5), (3.0, 6.5)], true);
            line(&mut p, &[(9.0, 20.0), (15.0, 20.0)], false);
            line(&mut p, &[(4.0, 2.5), (20.0, 19.0)], false);
        }
        Glyph::Restart => {
            arc(&mut p, 12.0, 12.5, 7.5, 0.0, TAU - 0.75, false);
            line(&mut p, &[(18.2, 3.2), (18.2, 7.4), (14.0, 7.4)], false);
        }
        Glyph::Eye | Glyph::EyeOff => {
            p.move_to(2.5, 12.0);
            p.cubic_to(6.0, 3.7, 18.0, 3.7, 21.5, 12.0);
            p.cubic_to(18.0, 20.3, 6.0, 20.3, 2.5, 12.0);
            p.close();
            arc(&mut p, 12.0, 12.0, 3.0, 0.0, TAU, false);
            if g == Glyph::EyeOff {
                line(&mut p, &[(4.5, 4.5), (19.5, 19.5)], false);
            }
        }
        Glyph::Previous => {
            line(&mut p, &[(18.0, 6.5), (18.0, 17.5), (9.5, 12.0)], true);
            line(&mut p, &[(6.0, 6.5), (6.0, 17.5)], false);
        }
        Glyph::Next => {
            line(&mut p, &[(6.0, 6.5), (6.0, 17.5), (14.5, 12.0)], true);
            line(&mut p, &[(18.0, 6.5), (18.0, 17.5)], false);
        }
        Glyph::Play => {
            line(&mut p, &[(8.5, 6.0), (8.5, 18.0), (18.0, 12.0)], true);
            fill = true;
        }
        Glyph::Pause => {
            width = 2.6;
            line(&mut p, &[(9.0, 7.0), (9.0, 17.0)], false);
            line(&mut p, &[(15.0, 7.0), (15.0, 17.0)], false);
        }
        Glyph::Up => line(&mut p, &[(6.0, 14.5), (12.0, 8.5), (18.0, 14.5)], false),
        Glyph::Down => line(&mut p, &[(6.0, 9.5), (12.0, 15.5), (18.0, 9.5)], false),
        Glyph::People => {
            arc(&mut p, 9.0, 8.5, 3.5, 0.0, TAU, false);
            p.move_to(2.5, 19.5);
            p.cubic_to(2.5, 12.8, 15.5, 12.8, 15.5, 19.5);
            p.move_to(15.2, 5.4);
            p.cubic_to(19.4, 5.6, 19.4, 11.4, 15.2, 11.6);
            p.move_to(17.6, 14.3);
            p.cubic_to(20.2, 15.0, 21.5, 16.8, 21.5, 19.5);
        }
        Glyph::Cup => {
            line(&mut p, &[(4.5, 9.0), (16.5, 9.0), (16.5, 14.0)], false);
            p.cubic_to(16.5, 20.5, 4.5, 20.5, 4.5, 14.0);
            p.close();
            p.move_to(16.5, 10.5);
            p.cubic_to(21.5, 10.0, 21.5, 16.0, 16.2, 15.6);
            line(&mut p, &[(8.5, 3.0), (8.5, 5.5)], false);
            line(&mut p, &[(12.5, 3.0), (12.5, 5.5)], false);
        }
        Glyph::Close => {
            line(&mut p, &[(6.5, 6.5), (17.5, 17.5)], false);
            line(&mut p, &[(17.5, 6.5), (6.5, 17.5)], false);
        }
        Glyph::Apps => {
            for (x, y) in [(4.0, 4.0), (13.5, 4.0), (4.0, 13.5), (13.5, 13.5)] {
                line(&mut p, &[(x, y), (x + 6.5, y), (x + 6.5, y + 6.5), (x, y + 6.5)], true);
            }
        }
        Glyph::Note => {
            arc(&mut p, 8.5, 17.0, 3.0, 0.0, TAU, false);
            line(&mut p, &[(11.5, 17.0), (11.5, 4.5), (17.5, 4.5), (17.5, 8.0), (11.5, 8.0)], false);
        }
        Glyph::Plug => {
            line(&mut p, &[(5.0, 4.0), (19.0, 4.0), (19.0, 13.0), (5.0, 13.0)], true);
            line(&mut p, &[(9.5, 7.5), (9.5, 9.5)], false);
            line(&mut p, &[(14.5, 7.5), (14.5, 9.5)], false);
            line(&mut p, &[(12.0, 13.0), (12.0, 20.0)], false);
        }
        Glyph::Bolt => {
            line(&mut p, &[(13.5, 3.5), (6.5, 13.0), (11.5, 13.0), (10.5, 20.5), (17.5, 11.0), (12.5, 11.0)], true);
            (fill, width) = (true, 1.0);
        }
        Glyph::Wifi | Glyph::NoWifi => {
            for r in [5.0, 9.5, 14.0] {
                arc(&mut p, 12.0, 18.5, r, -TAU / 4.0 - 0.75, -TAU / 4.0 + 0.75, false);
            }
            arc(&mut p, 12.0, 18.5, 0.6, 0.0, TAU, false);
            if g == Glyph::NoWifi {
                line(&mut p, &[(4.0, 4.0), (20.0, 20.0)], false);
            }
        }
    }
    let mut out = Mask { x: -(side as i32) / 2, y: -(side as i32) / 2, w: side, px: vec![0; side * side] };
    let (Some(path), Some(mut map)) = (p.finish(), Pixmap::new((side * FINE) as u32, (side * FINE) as u32)) else { return Rc::new(out) };
    let mut paint = Paint::default();
    paint.set_color_rgba8(255, 255, 255, 255);
    let z = px * FINE as f32 / 24.0;
    let t = Transform::from_scale(z, z);
    if fill {
        map.fill_path(&path, &paint, FillRule::Winding, t, None);
    }
    map.stroke_path(&path, &paint, &Stroke { width, line_cap: LineCap::Round, line_join: LineJoin::Round, ..Default::default() }, t, None);
    let (fine, row) = (map.data(), side * FINE);
    for y in 0..side {
        for x in 0..side {
            let sum: u32 = (0..FINE * FINE).map(|i| fine[((y * FINE + i / FINE) * row + x * FINE + i % FINE) * 4 + 3] as u32).sum();
            out.px[y * side + x] = (sum / (FINE * FINE) as u32) as u8;
        }
    }
    Rc::new(out)
}
