//! Text: the fonts the lock hands over, open (it asks fontconfig; this program can open no file), shaped and drawn into masks.

use std::cell::RefCell;
use std::collections::HashMap;
use std::fs::File;
use std::os::unix::fs::FileExt;
use std::rc::Rc;

use ab_glyph_rasterizer::{point, Point, Rasterizer};
use rustybuzz::{ttf_parser, Face, UnicodeBuffer};
use serde::Deserialize;
use zeroize::Zeroize;

use crate::paint::{glyph, Glyph, Mask};

/// The largest font file read, and the most of them.
const FILE: u64 = 64 << 20;
const FONTS: usize = 40;

#[derive(Deserialize, Clone, Debug, PartialEq)]
pub struct FontUse {
    /// Which file (`Text::file`).
    pub id: u32,
    #[serde(default)]
    pub index: u32,
    /// Of the theme's family, for this weight; 0: for what the family hasn't got.
    #[serde(default)]
    pub weight: u32,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Style {
    pub px: f32, // logical
    pub weight: f32,
    pub stretch: f32,
}
pub fn style(px: f32, weight: f32) -> Style {
    Style { px, weight, stretch: 100.0 }
}

/// Read once a character is wanted from it.
enum Data {
    File(File),
    Read(Option<Rc<Vec<u8>>>),
}
#[derive(Clone)]
pub struct Run {
    pub mask: Rc<Mask>,
    pub w: f32, // logical
}

#[derive(Default)]
pub struct Text {
    fonts: RefCell<Vec<FontUse>>,
    files: RefCell<HashMap<u32, Data>>,
    runs: RefCell<HashMap<(String, [u32; 5]), (Run, u32)>>,
    widths: RefCell<HashMap<(String, [u32; 5]), f32>>,
    glyphs: RefCell<HashMap<(Glyph, u32), Rc<Mask>>>,
    age: std::cell::Cell<u32>,
}

struct Lines<'a> {
    r: &'a mut Rasterizer,
    z: f32,
    skew: (f32, f32),
    from: Point,
    at: Point,
}
impl Lines<'_> {
    fn p(&self, x: f32, y: f32) -> Point {
        point(self.skew.0 + x * self.z, self.skew.1 - y * self.z)
    }
}
impl ttf_parser::OutlineBuilder for Lines<'_> {
    fn move_to(&mut self, x: f32, y: f32) {
        self.at = self.p(x, y);
        self.from = self.at;
    }
    fn line_to(&mut self, x: f32, y: f32) {
        let to = self.p(x, y);
        self.r.draw_line(self.at, to);
        self.at = to;
    }
    fn quad_to(&mut self, x1: f32, y1: f32, x: f32, y: f32) {
        let (c, to) = (self.p(x1, y1), self.p(x, y));
        self.r.draw_quad(self.at, c, to);
        self.at = to;
    }
    fn curve_to(&mut self, x1: f32, y1: f32, x2: f32, y2: f32, x: f32, y: f32) {
        let (a, b, to) = (self.p(x1, y1), self.p(x2, y2), self.p(x, y));
        self.r.draw_cubic(self.at, a, b, to);
        self.at = to;
    }
    fn close(&mut self) {
        if self.at != self.from {
            self.r.draw_line(self.at, self.from);
            self.at = self.from;
        }
    }
}

fn read(f: &File) -> Option<Vec<u8>> {
    let len = f.metadata().ok()?.len();
    let mut data = vec![0; if len > FILE { return None } else { len as usize }];
    f.read_exact_at(&mut data, 0).ok()?;
    Some(data)
}

struct Laid {
    font: usize,
    glyph: u16,
    x: f32,
    y: f32,
}

impl Text {
    pub fn file(&self, id: u32, f: File) {
        let mut files = self.files.borrow_mut();
        if files.len() < FONTS || files.contains_key(&id) {
            files.insert(id, Data::File(f));
        }
    }
    pub fn set(&self, fonts: Vec<FontUse>) {
        *self.fonts.borrow_mut() = fonts.into_iter().take(FONTS).collect();
        self.runs.borrow_mut().clear();
        self.widths.borrow_mut().clear();
    }
    fn data(&self, i: usize) -> Option<(Rc<Vec<u8>>, u32)> {
        let fonts = self.fonts.borrow();
        let f = fonts.get(i)?;
        let mut files = self.files.borrow_mut();
        let d = files.get_mut(&f.id)?;
        if let Data::File(file) = d {
            *d = Data::Read(read(file).map(Rc::new));
        }
        match d {
            Data::Read(Some(d)) => Some((d.clone(), f.index)),
            _ => None,
        }
    }
    /// The family's nearest weight first, then what stands in for it.
    fn order(&self, weight: f32) -> Vec<usize> {
        let fonts = self.fonts.borrow();
        let own = (0..fonts.len()).filter(|i| fonts[*i].weight > 0).min_by_key(|i| (fonts[*i].weight as f32 - weight).abs() as u32);
        own.into_iter().chain((0..fonts.len()).filter(|i| fonts[*i].weight == 0)).collect()
    }
    fn face<'a>(data: &'a [u8], index: u32, s: &Style) -> Option<Face<'a>> {
        let mut f = Face::from_slice(data, index & 0xffff)?;
        for (axis, v) in [(b"wght", s.weight), (b"wdth", s.stretch)] {
            f.set_variation(ttf_parser::Tag::from_bytes(axis), v);
        }
        Some(f)
    }

    /// Glyphs in px at `scale`, on a baseline at 0.
    fn lay(&self, text: &str, s: &Style, scale: f32) -> (Vec<Laid>, f32) {
        let order = self.order(s.weight);
        let mut out = Vec::new();
        let mut x = 0.0;
        // Runs of one font each: the first that has the character.
        let mut parts: Vec<(usize, String)> = Vec::new();
        for c in text.chars() {
            let has = |i: usize| self.data(i).is_some_and(|(d, n)| ttf_parser::Face::parse(&d, n & 0xffff).is_ok_and(|f| f.glyph_index(c).is_some()));
            let font = match parts.last() {
                Some((f, _)) if c == ' ' || c == '\u{200d}' || c == '\u{fe0f}' => Some(*f),
                _ => order.iter().copied().find(|i| has(*i)).or(order.first().copied()),
            };
            let Some(font) = font else { continue };
            match parts.last_mut() {
                Some((f, t)) if *f == font => t.push(c),
                _ => parts.push((font, c.to_string())),
            }
        }
        for (font, mut t) in parts {
            let Some((d, n)) = self.data(font) else { continue };
            let Some(face) = Self::face(&d, n, s) else { continue };
            let z = s.px * scale / face.units_per_em() as f32;
            let mut b = UnicodeBuffer::new();
            b.push_str(&t);
            t.zeroize();
            b.guess_segment_properties();
            let laid = rustybuzz::shape(&face, &[], b);
            for (i, p) in laid.glyph_infos().iter().zip(laid.glyph_positions()) {
                out.push(Laid { font, glyph: i.glyph_id as u16, x: x + p.x_offset as f32 * z, y: -p.y_offset as f32 * z });
                x += p.x_advance as f32 * z;
            }
        }
        (out, x)
    }
    fn draw(&self, laid: &[Laid], s: &Style, scale: f32) -> Mask {
        // Where it all is, first.
        let mut place = Vec::new();
        let (mut x0, mut y0, mut x1, mut y1) = (f32::MAX, f32::MAX, f32::MIN, f32::MIN);
        for g in laid {
            let Some((d, n)) = self.data(g.font) else { continue };
            let Some(face) = Self::face(&d, n, s) else { continue };
            let z = s.px * scale / face.units_per_em() as f32;
            let Some(b) = face.glyph_bounding_box(ttf_parser::GlyphId(g.glyph)) else { continue };
            (x0, x1) = (x0.min(g.x + b.x_min as f32 * z), x1.max(g.x + b.x_max as f32 * z));
            (y0, y1) = (y0.min(g.y - b.y_max as f32 * z), y1.max(g.y - b.y_min as f32 * z));
            place.push((g, z));
        }
        if place.is_empty() || x1 <= x0 {
            return Mask::default();
        }
        let (x0, y0) = (x0.floor() - 1.0, y0.floor() - 1.0);
        let (w, h) = (((x1 - x0).ceil() as usize + 2).min(16384), ((y1 - y0).ceil() as usize + 2).min(8192));
        let mut sum = vec![0f32; w * h];
        for (g, z) in place {
            let Some((d, n)) = self.data(g.font) else { continue };
            let Some(face) = Self::face(&d, n, s) else { continue };
            // Each by itself: two that touch add up, they don't cut each other out.
            let Some(b) = face.glyph_bounding_box(ttf_parser::GlyphId(g.glyph)) else { continue };
            let left = (g.x + b.x_min as f32 * z - x0).floor() - 1.0;
            let top = (g.y - b.y_max as f32 * z - y0).floor() - 1.0;
            let gw = ((b.x_max - b.x_min) as f32 * z).ceil() as usize + 4;
            let gh = ((b.y_max - b.y_min) as f32 * z).ceil() as usize + 4;
            let mut r = Rasterizer::new(gw, gh);
            face.outline_glyph(ttf_parser::GlyphId(g.glyph), &mut Lines { r: &mut r, z, skew: (g.x - x0 - left, g.y - y0 - top), from: point(0.0, 0.0), at: point(0.0, 0.0) });
            r.for_each_pixel_2d(|x, y, a| {
                let (x, y) = (x as i64 + left as i64, y as i64 + top as i64);
                if x >= 0 && y >= 0 && (x as usize) < w && (y as usize) < h {
                    let p = &mut sum[y as usize * w + x as usize];
                    *p = p.max(a.min(1.0));
                }
            });
        }
        Mask { x: x0 as i32, y: y0 as i32, w, px: sum.iter().map(|v| (v * 255.0 + 0.5) as u8).collect() }
    }

    fn key(s: &Style, scale: f32, width: f32) -> [u32; 5] {
        [s.px, s.weight, s.stretch, scale, width].map(f32::to_bits)
    }
    pub fn wide(&self, text: &str, s: &Style) -> f32 {
        let key = (text.to_owned(), Self::key(s, 1.0, 0.0));
        if let Some(w) = self.widths.borrow().get(&key) {
            return *w;
        }
        let w = self.lay(text, s, 1.0).1;
        let mut all = self.widths.borrow_mut();
        if all.len() > 500 {
            all.clear();
        }
        all.insert(key, w);
        w
    }
    /// One line on its baseline, cut with an ellipsis where it is wider than `width` (logical).
    pub fn line(&self, text: &str, s: &Style, scale: f32, width: f32) -> Run {
        let clean: String = text.chars().take(400).map(|c| if c.is_control() { ' ' } else { c }).collect();
        let key = (clean, Self::key(s, scale, width));
        if let Some((run, age)) = self.runs.borrow_mut().get_mut(&key) {
            *age = self.age.get();
            return run.clone();
        }
        let (mut laid, mut w) = self.lay(&key.0, s, scale);
        if w > width * scale {
            let ends: Vec<usize> = key.0.char_indices().map(|(i, _)| i).collect();
            let (mut lo, mut hi) = (0, ends.len());
            while lo < hi {
                let mid = (lo + hi).div_ceil(2);
                let cut = format!("{}…", key.0[..ends.get(mid).copied().unwrap_or(key.0.len())].trim_end());
                if self.lay(&cut, s, scale).1 <= width * scale { lo = mid } else { hi = mid - 1 }
            }
            (laid, w) = self.lay(&format!("{}…", key.0[..ends.get(lo).copied().unwrap_or(0)].trim_end()), s, scale);
        }
        let run = Run { mask: Rc::new(self.draw(&laid, s, scale)), w: w / scale };
        self.runs.borrow_mut().insert(key, (run.clone(), self.age.get()));
        run
    }
    /// The typed password, while its eye is open: kept nowhere. Its newest end where it is wider than `width`.
    pub fn secret(&self, text: &str, s: &Style, scale: f32, width: f32) -> (Mask, f32) {
        let (mut laid, w) = self.lay(text, s, scale);
        let past = w - width * scale;
        if past > 0.0 {
            laid.retain(|g| g.x >= past);
            let from = laid.first().map_or(0.0, |g| g.x);
            laid.iter_mut().for_each(|g| g.x -= from);
            return (self.draw(&laid, s, scale), (w - from) / scale);
        }
        (self.draw(&laid, s, scale), w / scale)
    }
    pub fn glyph(&self, g: Glyph, px: f32) -> Rc<Mask> {
        self.glyphs.borrow_mut().entry((g, px.to_bits())).or_insert_with(|| glyph(g, px)).clone()
    }
    /// How high a digit stands, of the size.
    pub fn digit_height(&self, s: &Style) -> f32 {
        let first = self.order(s.weight).first().copied();
        let tall = first.and_then(|i| self.data(i)).and_then(|(d, n)| {
            let f = Self::face(&d, n, s)?;
            let b = f.glyph_bounding_box(f.glyph_index('0')?)?;
            Some(b.y_max as f32 / f.units_per_em() as f32)
        });
        tall.unwrap_or(0.71) * s.px
    }
    /// A frame is done: what none of the last ones used goes.
    pub fn aged(&self) {
        let now = self.age.get().wrapping_add(1);
        self.age.set(now);
        let mut runs = self.runs.borrow_mut();
        if runs.len() > 120 {
            runs.retain(|_, (_, age)| now.wrapping_sub(*age) < 60);
        }
    }
}
