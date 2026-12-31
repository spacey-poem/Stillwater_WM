//! What is behind everything: a look's layers, one over another. What stands still is worked out once, for every px; what
//! moves is soft light, so it is kept small and only stretched and coloured while it moves.

use std::rc::Rc;

use crate::look::{mix, Curve, Drives, Layer, Look, Over, Paint, Rgb, Shape, Side};
use crate::paint::{rect, round_distance, rows, Mask, Rect};

/// What of the clock the light needs: its shapes at their places (px at `scale`), and the box they are in (logical).
pub struct ClockShape {
    pub parts: Vec<(Rc<Mask>, f32, f32)>,
    pub bounds: Rect,
}

struct Soft {
    /// How much light, 0-1, and the colours of it (as it is, and wrong) for each small px.
    on: Vec<f32>,
    color: Vec<[f32; 4]>,
    wrong: Option<Vec<[f32; 4]>>,
}

pub struct Backdrop {
    w: usize,
    h: usize,
    base: Vec<u8>,
    red: Option<Vec<u8>>,
    /// How many layers stand still, and the small size of what moves.
    still: usize,
    soft: Vec<Soft>,
    sw: usize,
    sh: usize,
    out: Vec<u8>,
    of: Option<Drives>,
}

fn noise(x: usize, y: usize) -> f32 {
    let mut n = (x as u32).wrapping_mul(0x9E37_79B1) ^ (y as u32).wrapping_mul(0x85EB_CA77);
    n = (n ^ (n >> 15)).wrapping_mul(0x2C1B_3C6D);
    n = (n ^ (n >> 12)).wrapping_mul(0x297A_2D39);
    ((n ^ (n >> 15)) >> 8) as f32 / 16_777_216.0
}

/// Colours across: worked out ahead, as it is asked for each px.
struct Across {
    table: Vec<[f32; 4]>,
    dx: f32,
    dy: f32,
    from: f32,
}
impl Across {
    fn new(p: &Paint, screen: (f32, f32), clock: Rect) -> Self {
        let n = p.stops.len();
        if n == 1 {
            return Across { table: p.stops.clone(), dx: 0.0, dy: 0.0, from: 0.0 };
        }
        let r = if p.over == Over::Clock { clock } else { rect(0.0, 0.0, screen.0, screen.1) };
        let (dx, dy) = (p.angle.to_radians().cos(), p.angle.to_radians().sin());
        let long = (r.w * dx.abs() + r.h * dy.abs()).max(1.0);
        let (cx, cy) = r.mid();
        const FINE: usize = 512;
        let table = (0..=FINE)
            .map(|i| {
                let t = i as f32 / FINE as f32 * (n - 1) as f32;
                let k = (t as usize).min(n - 2);
                std::array::from_fn(|c| p.stops[k][c] + (p.stops[k + 1][c] - p.stops[k][c]) * (t - k as f32))
            })
            .collect();
        Across { table, dx: dx / long, dy: dy / long, from: 0.5 - (cx * dx + cy * dy) / long }
    }
    #[inline]
    fn at(&self, x: f32, y: f32) -> [f32; 4] {
        let last = (self.table.len() - 1) as f32;
        self.table[((x * self.dx + y * self.dy + self.from).clamp(0.0, 1.0) * last + 0.5) as usize]
    }
}

#[inline]
fn distance(s: &Shape, x: f32, y: f32) -> f32 {
    match s {
        Shape::Circle { x: cx, y: cy, r } => (x - cx).hypot(y - cy) - r,
        Shape::Rect { x: rx, y: ry, w, h, r } => round_distance(x, y, &rect(*rx, *ry, *w, *h), r.min(w / 2.0).min(h / 2.0)),
        Shape::Clock => 0.0,
    }
}
/// How much light a layer has at a place; `px`: one px, in logical ones.
#[inline]
fn light(l: &Layer, x: f32, y: f32, px: f32) -> f32 {
    let Some(shape) = &l.shape else { return 1.0 };
    let d = distance(shape, x, y);
    let inside = (0.5 - d / px).clamp(0.0, 1.0);
    let mut sum = if l.falloff.is_empty() { inside } else { 0.0 };
    for (side, curve, reach, strength, power) in &l.falloff {
        let part = match side {
            Side::Both => 1.0,
            Side::Out => 1.0 - inside,
            Side::In => inside,
            Side::Edge => {
                sum += strength * ((reach / 2.0 - d.abs()) / px + 0.5).clamp(0.0, 1.0);
                continue;
            }
        };
        if part == 0.0 {
            continue;
        }
        let q = match side {
            Side::Out => d.max(0.0),
            Side::In => (-d).max(0.0),
            _ => d.abs(),
        } / reach;
        let v = match curve {
            Curve::Exp => (-q).exp(),
            Curve::Gauss => (-q * q).exp(),
            Curve::Fade => (1.0 - q).max(0.0).powf(*power),
            Curve::Smooth => {
                let t = q.min(1.0);
                1.0 - t * t * (3.0 - 2.0 * t)
            }
            Curve::Flat => {
                if q <= 1.0 { 1.0 } else { 0.0 }
            }
        };
        sum += strength * part * v;
    }
    if let Some(o) = &l.outside {
        sum *= (0.5 + distance(o, x, y) / px).clamp(0.0, 1.0);
    }
    sum.min(1.0)
}

/// `n` box blurs in a row, near enough a Gaussian of `sigma`.
fn blur(px: &mut Vec<f32>, w: usize, h: usize, sigma: f32) {
    if sigma < 0.3 {
        return;
    }
    let r = ((sigma * sigma * 4.0 + 1.0).sqrt() - 1.0) / 2.0; // three boxes of width 2r + 1
    let (whole, part) = (r as usize, r.fract());
    let one = |line: &[f32], out: &mut [f32]| {
        let n = line.len() as i64;
        let at = |i: i64| if i < 0 || i >= n { 0.0 } else { line[i as usize] };
        let k = whole as i64;
        let mut sum: f32 = (-k..=k).map(at).sum();
        for i in 0..n {
            out[i as usize] = (sum + part * (at(i - k - 1) + at(i + k + 1))) / (2.0 * r + 1.0);
            sum += at(i + k + 1) - at(i - k);
        }
    };
    let turn = |px: &[f32], w: usize, h: usize| {
        let mut out = vec![0.0; px.len()];
        for y in 0..h {
            for x in 0..w {
                out[x * h + y] = px[y * w + x];
            }
        }
        out
    };
    let two = |px: &mut Vec<f32>, w: usize| {
        let mut out = vec![0.0; w];
        for line in px.chunks_exact_mut(w) {
            for _ in 0..3 {
                one(line, &mut out);
                line.copy_from_slice(&out);
            }
        }
    };
    two(px, w);
    let mut t = turn(px, w, h);
    two(&mut t, h);
    *px = turn(&t, h, w);
}

impl Backdrop {
    /// `red`: also as it is when something was wrong (made on the first need: `with_red`).
    pub fn new(look: &Look, w: usize, h: usize, scale: f32, clock: &ClockShape) -> Self {
        let still = look.layers.iter().position(|l| l.opacity.moves() || matches!(l.shape, Some(Shape::Clock))).unwrap_or(look.layers.len());
        // A quarter of the screen's px each way is plenty for light; a tiny picture (a card) as it is.
        let small = if w * h > 500_000 { 4 } else { 1 + usize::from(w * h > 100_000) };
        let (sw, sh) = (w.div_ceil(small), h.div_ceil(small));
        let mut b = Backdrop { w, h, base: Vec::new(), red: None, still, soft: Vec::new(), sw, sh, out: Vec::new(), of: None };
        b.base = b.stand(look, scale, false, clock.bounds);
        let z = sw as f32 / w as f32 * scale; // small px a logical one
        let screen = (w as f32 / scale, h as f32 / scale);
        for l in &look.layers[still..] {
            let on = if matches!(l.shape, Some(Shape::Clock)) { spill(clock, sw, sh, sw as f32 / w as f32, l.blur * z) } else { field(sw, sh, |x, y| light(l, x / z, y / z, 1.0 / z)) };
            let paint = |p: &Paint| {
                let a = Across::new(p, screen, clock.bounds);
                (0..sw * sh).map(|i| a.at(((i % sw) as f32 + 0.5) / z, ((i / sw) as f32 + 0.5) / z)).collect()
            };
            b.soft.push(Soft { on, color: paint(&l.color), wrong: l.wrong.as_ref().map(paint) });
        }
        b
    }

    fn stand(&self, look: &Look, scale: f32, red: bool, clock: Rect) -> Vec<u8> {
        let screen = (self.w as f32 / scale, self.h as f32 / scale);
        let layers: Vec<(&Layer, Across, f32)> = look.layers[..self.still]
            .iter()
            .map(|l| (l, Across::new(l.wrong.as_ref().filter(|_| red).unwrap_or(&l.color), screen, clock), l.opacity.at(&Drives::default())))
            .collect();
        let mut out = vec![0; self.w * self.h * 4];
        let px = 1.0 / scale;
        rows(&mut out, self.w, self.h, |yi, row| {
            let y = (yi as f32 + 0.5) * px;
            for (xi, p) in row.chunks_exact_mut(4).enumerate() {
                let x = (xi as f32 + 0.5) * px;
                let mut c: Rgb = [0.0; 3];
                for (l, across, a) in &layers {
                    let on = light(l, x, y, px) * a;
                    if on > 0.0005 {
                        let [r, g, b, alpha] = across.at(x, y);
                        c = mix(c, [r, g, b], on * alpha);
                    }
                }
                let n = noise(xi, yi);
                p[0] = (c[2] + n) as u8;
                p[1] = (c[1] + n) as u8;
                p[2] = (c[0] + n) as u8;
            }
        });
        out
    }

    /// The whole of it as things are.
    pub fn at(&mut self, look: &Look, d: &Drives, scale: f32, clock: Rect) -> &[u8] {
        if self.soft.is_empty() && d.wrong <= 0.0 {
            return &self.base;
        }
        if self.of == Some(*d) {
            return &self.out;
        }
        self.of = Some(*d);
        let turns_red = look.layers[..self.still].iter().any(|l| l.wrong.is_some());
        if d.wrong > 0.0 && self.red.is_none() && turns_red {
            self.red = Some(self.stand(look, scale, true, clock));
        }
        // The moving light, together: its colour, and how much of what is under it stays.
        let (sw, sh) = (self.sw, self.sh);
        let mut all = vec![[0.0f32; 4]; sw * sh];
        for (s, l) in self.soft.iter().zip(&look.layers[self.still..]) {
            let a = l.opacity.at(d);
            if a <= 0.0 {
                continue;
            }
            for (i, p) in all.iter_mut().enumerate() {
                let on = s.on[i] * a;
                if on > 0.0 {
                    let mut c = s.color[i];
                    if let Some(red) = s.wrong.as_ref().filter(|_| d.wrong > 0.0) {
                        c = std::array::from_fn(|n| c[n] + (red[i][n] - c[n]) * d.wrong);
                    }
                    let on = on * c[3];
                    for n in 0..3 {
                        p[n] = p[n] * (1.0 - on) + c[n] * on;
                    }
                    p[3] = p[3] + on - p[3] * on;
                }
            }
        }
        let (base, red) = (&self.base, if d.wrong > 0.0 { self.red.as_ref() } else { None });
        let (w, h) = (self.w, self.h);
        let (zx, zy) = (sw as f32 / w as f32, sh as f32 / h as f32);
        let none = self.soft.is_empty();
        self.out.resize(w * h * 4, 0);
        rows(&mut self.out, w, h, |y, row| {
            let from = y * w * 4;
            let v = ((y as f32 + 0.5) * zy - 0.5).clamp(0.0, (sh - 1) as f32);
            let (iv, fv) = (v as usize, v.fract());
            let (top, low) = (&all[iv * sw..][..sw], &all[(iv + 1).min(sh - 1) * sw..][..sw]);
            for (x, p) in row.chunks_exact_mut(4).enumerate() {
                let i = from + x * 4;
                let mut c: [f32; 3] = std::array::from_fn(|n| base[i + n] as f32);
                if let Some(r) = red {
                    c = std::array::from_fn(|n| c[n] + (r[i + n] as f32 - c[n]) * d.wrong);
                }
                if !none {
                    let u = ((x as f32 + 0.5) * zx - 0.5).clamp(0.0, (sw - 1) as f32);
                    let (iu, fu) = (u as usize, u.fract());
                    let ju = (iu + 1).min(sw - 1);
                    let q: [f32; 4] = std::array::from_fn(|n| {
                        let t = top[iu][n] + (top[ju][n] - top[iu][n]) * fu;
                        let l = low[iu][n] + (low[ju][n] - low[iu][n]) * fu;
                        t + (l - t) * fv
                    });
                    c = [c[0] * (1.0 - q[3]) + q[2], c[1] * (1.0 - q[3]) + q[1], c[2] * (1.0 - q[3]) + q[0]];
                }
                let n = noise(x, y);
                for k in 0..3 {
                    p[k] = (c[k] + n).min(255.0) as u8;
                }
            }
        });
        &self.out
    }
    /// Nothing moves: what was only for that goes.
    pub fn rest(&mut self) {
        self.red = None;
    }
}

fn field(w: usize, h: usize, f: impl Fn(f32, f32) -> f32) -> Vec<f32> {
    (0..w * h).map(|i| f((i % w) as f32 + 0.5, (i / w) as f32 + 0.5)).collect()
}
/// The clock's shapes made small and blurred. `z`: small px a px.
fn spill(clock: &ClockShape, w: usize, h: usize, z: f32, sigma: f32) -> Vec<f32> {
    let mut out = vec![0.0f32; w * h];
    for (m, x, y) in &clock.parts {
        for (j, line) in m.px.chunks_exact(m.w.max(1)).enumerate() {
            let v = ((y + m.y as f32 + j as f32 + 0.5) * z) as i64;
            if v < 0 || v >= h as i64 {
                continue;
            }
            for (i, on) in line.iter().enumerate() {
                let u = ((x + m.x as f32 + i as f32 + 0.5) * z) as i64;
                if *on > 0 && u >= 0 && u < w as i64 {
                    out[v as usize * w + u as usize] += *on as f32 / 255.0 * z * z;
                }
            }
        }
    }
    out.iter_mut().for_each(|v| *v = v.min(1.0));
    blur(&mut out, w, h, sigma);
    out
}
