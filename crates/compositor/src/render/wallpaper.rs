//! The desktop picture: a PNG/JPEG from the config, or a generated one in
//! the shell theme's brand colours — soft colour fields plus fine detail, so
//! the glass over it visibly blurs.

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture};
use smithay::backend::renderer::{ImportMem, Texture};
use smithay::utils::{Buffer, Physical, Rectangle, Size};

pub struct Wallpaper {
    pub texture: GlesTexture,
    pub serial: u64,
}

impl Wallpaper {
    pub fn load(renderer: &mut GlesRenderer, path: &str, target: Size<i32, Physical>) -> Option<Wallpaper> {
        if target.w <= 0 || target.h <= 0 {
            return None;
        }
        let (pixels, w, h) = if !path.is_empty() {
            // (By what it holds: it may have been handed over open, /proc/self/fd/N.)
            match std::fs::read(path).map_err(image::ImageError::from).and_then(|d| image::load_from_memory(&d)) {
                Ok(img) => {
                    let rgba = img.to_rgba8();
                    let (w, h) = rgba.dimensions();
                    (rgba.into_raw(), w as i32, h as i32)
                }
                Err(err) => {
                    tracing::warn!("wallpaper {path}: {err}; using the built-in one");
                    generate(target.w, target.h)
                }
            }
        } else {
            generate(target.w, target.h)
        };
        let texture = renderer.import_memory(&pixels, Fourcc::Abgr8888, Size::from((w, h)), false).ok()?;
        super::blur::set_clamp(renderer, &texture);
        static SERIAL: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1 << 60);
        let serial = SERIAL.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Some(Wallpaper { texture, serial })
    }

    /// The part of the picture that covers `out` (scaled to fill, centred).
    pub fn cover_src(&self, out: Size<i32, Physical>) -> Rectangle<f64, Buffer> {
        let ts = self.texture.size();
        let (tw, th) = (ts.w as f64, ts.h as f64);
        let (ow, oh) = (out.w.max(1) as f64, out.h.max(1) as f64);
        let s = (tw / ow).min(th / oh);
        let (w, h) = (ow * s, oh * s);
        Rectangle::new(((tw - w) / 2.0, (th - h) / 2.0).into(), (w, h).into())
    }
}

fn hex(c: u32) -> [f32; 3] {
    [((c >> 16) & 0xff) as f32 / 255.0, ((c >> 8) & 0xff) as f32 / 255.0, (c & 0xff) as f32 / 255.0]
}

/// Theme.qml's dark brand colours over its background.
fn generate(w: i32, h: i32) -> (Vec<u8>, i32, i32) {
    let (w, h) = (w.max(1), h.max(1));
    let top = hex(0x1C1B2E);
    let bottom = hex(0x0E1222);
    // (x, y, radius, colour, strength), in units of the short side.
    let blobs = [
        (0.18, 0.28, 0.55, hex(0x89B4FA), 0.85),
        (0.78, 0.22, 0.48, hex(0xCBA6F7), 0.80),
        (0.62, 0.86, 0.60, hex(0xF5C2E7), 0.65),
        (0.08, 0.92, 0.40, hex(0x4F378B), 0.90),
        (0.95, 0.65, 0.35, hex(0x27466E), 0.90),
    ];
    let short = w.min(h) as f32;
    let mut px = vec![0u8; (w * h * 4) as usize];
    for y in 0..h {
        let fy = y as f32 / h as f32;
        for x in 0..w {
            let fx = x as f32 / w as f32;
            let mut c = [
                top[0] + (bottom[0] - top[0]) * fy,
                top[1] + (bottom[1] - top[1]) * fy,
                top[2] + (bottom[2] - top[2]) * fy,
            ];
            for (bx, by, br, col, s) in blobs {
                let dx = (fx - bx) * w as f32 / short;
                let dy = (fy - by) * h as f32 / short;
                let d2 = (dx * dx + dy * dy) / (br * br);
                let k = (-d2 * 1.8).exp() * s;
                for i in 0..3 {
                    c[i] = c[i] * (1.0 - k * 0.8) + col[i] * k * 0.8;
                }
            }
            // Fine diagonal ribbons: detail the blur visibly removes.
            let t = (x as f32 * 0.7 + y as f32 * 1.3) / 9.0;
            let ribbon = ((t.sin() * 0.5 + 0.5).powf(18.0)) * 0.10 * (1.0 - fy * 0.5);
            // A sparse star field.
            let hsh = ((x as u32).wrapping_mul(73856093) ^ (y as u32).wrapping_mul(19349663)) % 9973;
            let star = if hsh < 3 { 0.55 } else { 0.0 };
            let i = ((y * w + x) * 4) as usize;
            for k in 0..3 {
                let v = (c[k] + ribbon + star).clamp(0.0, 1.0);
                px[i + k] = (v * 255.0) as u8;
            }
            px[i + 3] = 255;
        }
    }
    (px, w, h)
}
