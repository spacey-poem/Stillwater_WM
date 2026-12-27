//! Pictures as PNG, and what is done to a screenshot's pixels before: a part cut out, what was drawn on it laid over.

use png::Compression;
use std::fs::File;
use std::io;
use std::os::unix::fs::FileExt;

use crate::image::{Image, Rect};

/// The part `r` of the `w` x `h` picture in `file`, `stride` bytes from row to row.
pub fn read(file: &File, stride: u64, r: Rect) -> io::Result<Image> {
    let mut out = Image::new(r.w, r.h);
    let at = |y: i32| (r.y + y) as u64 * stride + r.x as u64 * 4;
    if stride == r.w as u64 * 4 {
        file.read_exact_at(&mut out.px, at(0))?;
    } else {
        for y in 0..r.h {
            file.read_exact_at(out.row_mut(y), at(y))?;
        }
    }
    Ok(out)
}

/// `layer` laid over `p` with its top left at (x, y) of it, both premultiplied; what lies outside is left out.
pub fn lay_over(p: &mut Image, layer: &Image, x: i32, y: i32) {
    let on = Rect::new(x, y, layer.w, layer.h).intersect(Rect::new(0, 0, p.w, p.h));
    for row in on.y..on.bottom() {
        let from = layer.view().span(row - y, on.x - x, on.right() - x);
        let to = &mut p.row_mut(row)[on.x as usize * 4..on.right() as usize * 4];
        for (d, s) in to.chunks_exact_mut(4).zip(from.chunks_exact(4)) {
            let left = 255 - s[3] as u32;
            if left == 255 {
                continue; // nothing drawn there
            }
            for (d, s) in d.iter_mut().zip(s) {
                *d = (*s as u32 + (*d as u32 * left + 127) / 255).min(255) as u8;
            }
        }
    }
}

fn encode(w: i32, h: i32, color: png::ColorType, data: &[u8], how: Compression) -> io::Result<Vec<u8>> {
    let mut out = Vec::new();
    let mut e = png::Encoder::new(&mut out, w as u32, h as u32);
    e.set_color(color);
    e.set_depth(png::BitDepth::Eight);
    e.set_compression(how);
    let mut writer = e.write_header()?;
    writer.write_image_data(data)?;
    writer.finish()?;
    Ok(out)
}

/// A picture (premultiplied) as a PNG; one that is opaque all over without an alpha channel. To keep: Balanced (a 4K screen: a third
/// of a second, a quarter to a half smaller than Fast's 30 ms).
pub fn png(p: &Image, how: Compression) -> io::Result<Vec<u8>> {
    if p.px.chunks_exact(4).all(|c| c[3] == 255) {
        let rgb: Vec<u8> = p.px.chunks_exact(4).flat_map(|c| [c[0], c[1], c[2]]).collect();
        return encode(p.w, p.h, png::ColorType::Rgb, &rgb, how);
    }
    let mut px = p.px.clone();
    for c in px.chunks_exact_mut(4) {
        let a = c[3] as u32;
        if a != 0 && a != 255 {
            for v in &mut c[..3] {
                *v = ((*v as u32 * 255 + a / 2) / a).min(255) as u8;
            }
        }
    }
    encode(p.w, p.h, png::ColorType::Rgba, &px, how)
}

/// One byte a pixel.
pub struct Gray {
    pub w: i32,
    pub h: i32,
    pub px: Vec<u8>,
}

impl Gray {
    pub fn png(&self) -> io::Result<Vec<u8>> {
        encode(self.w, self.h, png::ColorType::Grayscale, &self.px, Compression::Fast)
    }
}

/// For each of `to` pixels made of `from`: the four it is made of, and how much of each (Mitchell's cubic).
fn weights(from: usize, to: usize) -> Vec<[(usize, f32); 4]> {
    let cubic = |x: f32| {
        let x = x.abs();
        if x < 1.0 {
            (7.0 * x * x * x - 12.0 * x * x + 16.0 / 3.0) / 6.0
        } else if x < 2.0 {
            (-7.0 / 3.0 * x * x * x + 12.0 * x * x - 20.0 * x + 32.0 / 3.0) / 6.0
        } else {
            0.0
        }
    };
    let step = from as f32 / to as f32;
    (0..to)
        .map(|i| {
            let at = (i as f32 + 0.5) * step - 0.5;
            let first = at.floor();
            [-1.0, 0.0, 1.0, 2.0].map(|k| ((first + k).clamp(0.0, from as f32 - 1.0) as usize, cubic(at - first - k)))
        })
        .collect()
}

/// What tesseract reads best: gray, larger for small text (`scale`: the picture's px per logical px), dark on light. And whether it is a single
/// line: no taller than about two lines of an app's text.
pub fn for_reading(p: &Image, scale: f64) -> (Gray, bool) {
    let scale = scale.max(0.1);
    let mut factor = (3.0 / scale).clamp(1.0, 4.0);
    let longest = p.w.max(p.h) as f64;
    if longest * factor > 8000.0 {
        factor = (8000.0 / longest).max(1.0);
    }
    // On white, Rec. 601 luma.
    let gray: Vec<u8> = p.px.chunks_exact(4).map(|c| ((299 * c[0] as u32 + 587 * c[1] as u32 + 114 * c[2] as u32) / 1000 + 255 - c[3] as u32).min(255) as u8).collect();
    let mut g = Gray { w: p.w, h: p.h, px: gray };
    if factor > 1.0 {
        let (w, h) = ((p.w as f64 * factor).round() as usize, (p.h as f64 * factor).round() as usize);
        let across = weights(p.w as usize, w);
        let wide: Vec<f32> = g.px.chunks_exact(p.w as usize).flat_map(|row| across.iter().map(|k| k.iter().map(|&(x, n)| row[x] as f32 * n).sum())).collect();
        let mut px = Vec::with_capacity(w * h);
        for k in weights(p.h as usize, h) {
            let rows = k.map(|(y, n)| (&wide[y * w..][..w], n));
            px.extend((0..w).map(|x| (rows.iter().map(|(r, n)| r[x] * n).sum::<f32>() + 0.5) as u8));
        }
        g = Gray { w: w as i32, h: h as i32, px };
    }
    let sum: u64 = g.px.iter().map(|&v| v as u64).sum();
    if sum < 128 * g.px.len() as u64 {
        g.px.iter_mut().for_each(|v| *v = 255 - *v);
    }
    (g, p.h as f64 / scale <= 40.0)
}
