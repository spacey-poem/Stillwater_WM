//! Colours, shapes and text for the controls.

use super::*;
use stillwater::plugin::draw::{self, Align, Blend, Cap, Fill, Font, Join, Paint, Pen, Radii, Stop, TextStyle, Weight};
use stillwater::plugin::types::Extent;

pub const WHITE: u32 = 0xffffffff;

pub fn rgba(r: f32, g: f32, b: f32, a: f32) -> u32 {
    let v = |x: f32| (x.clamp(0.0, 1.0) * 255.0 + 0.5) as u32;
    v(a) << 24 | v(r) << 16 | v(g) << 8 | v(b)
}

pub fn faded(c: u32, a: f32) -> u32 {
    let was = (c >> 24) as f32;
    ((was * a.clamp(0.0, 1.0) + 0.5) as u32) << 24 | (c & 0xffffff)
}

/// `a`, so much of the way to `b`; opaque.
pub fn mixed(a: u32, b: u32, much: f32) -> u32 {
    let v = |at: u32| {
        let (x, y) = ((a >> at & 255) as f32, (b >> at & 255) as f32);
        ((x + (y - x) * much + 0.5) as u32) << at
    };
    0xff000000 | v(16) | v(8) | v(0)
}

pub fn rect(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { x, y, w, h }
}

pub fn inset(r: Rect, by: f32) -> Rect {
    rect(r.x + by, r.y + by, r.w - 2.0 * by, r.h - 2.0 * by)
}

pub fn round(r: f32) -> Radii {
    Radii { tl: r, tr: r, br: r, bl: r }
}

pub fn fill(color: u32) -> Paint {
    Paint { color, stroke_width: 0.0 }
}

pub fn stroke(color: u32, stroke_width: f32) -> Paint {
    Paint { color, stroke_width }
}

pub fn pen(color: u32, stroke_width: f32) -> Pen {
    Pen {
        fill: Fill::Solid(color),
        stroke_width,
        cap: Cap::Round,
        join: Join::Round,
        dash: Vec::new(),
        dash_offset: 0.0,
        blend: Blend::Normal,
        antialias: true,
    }
}

/// Black from `top` to `bottom` opacity.
pub fn scrim(c: &Canvas, r: Rect, top: f32, bottom: f32) {
    let shape = polygon(&[(r.x, r.y), (r.x + r.w, r.y), (r.x + r.w, r.y + r.h), (r.x, r.y + r.h)]);
    let stops = vec![Stop { offset: 0.0, color: rgba(0.0, 0.0, 0.0, top) }, Stop { offset: 1.0, color: rgba(0.0, 0.0, 0.0, bottom) }];
    let mut p = pen(0, 0.0);
    p.fill = Fill::Linear((Point { x: r.x, y: r.y }, Point { x: r.x, y: r.y + r.h }, stops));
    c.draw_path(&shape, &p);
}

pub fn polygon(points: &[(f32, f32)]) -> Path {
    let path = Path::new();
    for (i, &(x, y)) in points.iter().enumerate() {
        if i == 0 { path.move_to(Point { x, y }) } else { path.line_to(Point { x, y }) }
    }
    path.close();
    path
}

/// The part of a picture with this shape (width over height), from its middle.
pub fn crop(e: Extent, shape: f32) -> Rect {
    if e.w / e.h.max(1.0) > shape {
        let w = e.h * shape;
        rect((e.w - w) / 2.0, 0.0, w, e.h)
    } else {
        let h = e.w / shape;
        rect(0.0, (e.h - h) / 2.0, e.w, h)
    }
}

/// The play triangle (`playing` 0) turning into the two bars (1), corners rounded.
pub fn play_pause(c: &Canvas, r: Rect, playing: f32, color: u32) {
    const TRIANGLE: [(f32, f32); 4] = [(28.0, 22.0), (78.0, 50.0), (78.0, 50.0), (28.0, 78.0)];
    const LEFT: [(f32, f32); 4] = [(22.0, 22.0), (42.0, 22.0), (42.0, 78.0), (22.0, 78.0)];
    const RIGHT: [(f32, f32); 4] = [(58.0, 22.0), (78.0, 22.0), (78.0, 78.0), (58.0, 78.0)];
    const CORNER: f32 = 6.0;
    let alpha = (color >> 24) as f32 / 255.0;
    let solid = color | 0xff000000;
    c.layer(Some(r), alpha, Blend::Normal, &[]);
    for bar in [&LEFT, &RIGHT] {
        let mut at = [(0.0, 0.0); 4];
        let (mut cx, mut cy) = (0.0, 0.0);
        for i in 0..4 {
            let (a, b) = (TRIANGLE[i], bar[i]);
            at[i] = (a.0 + (b.0 - a.0) * playing, a.1 + (b.1 - a.1) * playing);
            cx += at[i].0 / 4.0;
            cy += at[i].1 / 4.0;
        }
        // Drawn smaller by the round line that goes round it.
        for p in &mut at {
            p.0 += (cx - p.0).clamp(-CORNER, CORNER);
            p.1 += (cy - p.1).clamp(-CORNER, CORNER);
            *p = (r.x + p.0 / 100.0 * r.w, r.y + p.1 / 100.0 * r.h);
        }
        let shape = polygon(&at);
        c.draw_path(&shape, &pen(solid, 0.0));
        c.draw_path(&shape, &pen(solid, 2.0 * CORNER / 100.0 * r.w));
    }
    c.restore();
}

/// The baseline that puts text of this size in the middle of `y .. y + h`.
pub fn middle(y: f32, h: f32, size: f32) -> f32 {
    y + h / 2.0 + size * 0.355
}

pub fn paragraph(c: &Canvas, t: &str, at: Point, width: f32, lines: u32, color: u32) {
    let style = TextStyle { size: 11.0, weight: Weight::Regular, color, align: Align::Start, max_width: Some(width), max_lines: lines };
    c.text(t, at, style);
}

/// Text on a baseline. What was measured is kept: most of it is the same in each paint.
#[derive(Default)]
pub struct Texts {
    widths: HashMap<(String, u32, u16), f32>,
    cut: HashMap<(String, u32, u16, u32), String>,
}

fn font(size: f32, weight: u16) -> Font {
    Font { family: String::new(), size, weight, width: 5, italic: false }
}

impl Texts {
    pub fn draw(&mut self, c: &Canvas, t: &str, x: f32, baseline: f32, size: f32, weight: u16, color: u32) {
        if !t.is_empty() && color >> 24 != 0 {
            c.draw_run(t, Point { x, y: baseline }, &font(size, weight), &pen(color, 0.0));
        }
    }

    pub fn width(&mut self, t: &str, size: f32, weight: u16) -> f32 {
        if self.widths.len() > 300 {
            self.widths.clear();
        }
        *self
            .widths
            .entry((t.to_string(), size as u32, weight))
            .or_insert_with(|| draw::measure_run(t, &font(size, weight)).last().copied().unwrap_or(0.0))
    }

    pub fn elided(&mut self, t: &str, size: f32, weight: u16, most: f32) -> String {
        if self.cut.len() > 300 {
            self.cut.clear();
        }
        let key = (t.to_string(), size as u32, weight, most as u32);
        if let Some(s) = self.cut.get(&key) {
            return s.clone();
        }
        let ends = draw::measure_run(t, &font(size, weight));
        let s = if ends.last().map_or(true, |w| *w <= most) {
            t.to_string()
        } else {
            let room = most - self.width("\u{2026}", size, weight);
            let n = ends.iter().take_while(|x| **x <= room).count();
            t.chars().take(n).collect::<String>().trim_end().to_string() + "\u{2026}"
        };
        self.cut.insert(key, s.clone());
        s
    }
}

