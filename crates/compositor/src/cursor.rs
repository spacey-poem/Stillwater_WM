//! The pointer's picture: the xcursor theme's named cursors (for the
//! default and cursor-shape-v1 requests), or a drawn arrow when there is no
//! theme.

use std::collections::HashMap;
use std::io::Read;

use smithay::backend::allocator::Fourcc;
use smithay::backend::renderer::element::memory::MemoryRenderBuffer;
use smithay::input::pointer::CursorIcon;
use smithay::utils::{Point, Transform};
use xcursor::parser::{parse_xcursor, Image};
use xcursor::CursorTheme;

pub struct Cursors {
    theme_name: String,
    theme: CursorTheme,
    size: u32,
    cache: HashMap<(CursorIcon, u32), Option<(MemoryRenderBuffer, Point<i32, smithay::utils::Logical>)>>,
    fallback: (MemoryRenderBuffer, Point<i32, smithay::utils::Logical>),
}

impl Cursors {
    pub fn load() -> Cursors {
        let name = std::env::var("XCURSOR_THEME").unwrap_or_else(|_| "default".into());
        let size = std::env::var("XCURSOR_SIZE").ok().and_then(|s| s.parse().ok()).unwrap_or(24);
        Cursors {
            theme: CursorTheme::load(&name),
            theme_name: name,
            size,
            cache: HashMap::new(),
            fallback: drawn_arrow(),
        }
    }

    /// Update the xcursor theme (when `theme` is non-empty) and/or pixel `size` (when > 0).
    /// Returns true if either changed and the cursor cache was cleared.
    pub fn set_config(&mut self, theme: &str, size: u32) -> bool {
        let mut changed = false;
        if !theme.is_empty() && theme != self.theme_name {
            self.theme = CursorTheme::load(theme);
            self.theme_name = theme.to_string();
            changed = true;
        }
        if size > 0 {
            let clamped = size.clamp(16, 256);
            if clamped != self.size {
                self.size = clamped;
                changed = true;
            }
        }
        if changed {
            self.cache.clear();
        }
        changed
    }

    /// The buffer and hotspot (logical px) for a named cursor at `scale`.
    pub fn get(&mut self, icon: CursorIcon, scale: u32) -> (MemoryRenderBuffer, Point<i32, smithay::utils::Logical>) {
        let size = self.size;
        let theme = &self.theme;
        let entry = self.cache.entry((icon, scale)).or_insert_with(|| {
            let names = std::iter::once(icon.name()).chain(icon.alt_names().iter().copied());
            for name in names.chain(["default", "left_ptr"]) {
                if let Some(img) = load(theme, name, size * scale) {
                    let target_px = size * scale;
                    let (pixels, w, h, xhot, yhot) = if img.size > 0 && img.size != target_px {
                        let f = target_px as f64 / img.size as f64;
                        let nw = ((img.width as f64 * f).round() as u32).clamp(1, 512);
                        let nh = ((img.height as f64 * f).round() as u32).clamp(1, 512);
                        let nx = ((img.xhot as f64 * f).round() as u32).min(nw.saturating_sub(1));
                        let ny = ((img.yhot as f64 * f).round() as u32).min(nh.saturating_sub(1));
                        if let Some(src) = image::RgbaImage::from_raw(img.width, img.height, img.pixels_rgba.clone()) {
                            let dst = image::imageops::resize(&src, nw, nh, image::imageops::FilterType::Triangle);
                            (dst.into_raw(), nw, nh, nx, ny)
                        } else {
                            (img.pixels_rgba, img.width, img.height, img.xhot, img.yhot)
                        }
                    } else {
                        (img.pixels_rgba, img.width, img.height, img.xhot, img.yhot)
                    };
                    let buf = MemoryRenderBuffer::from_slice(
                        &pixels,
                        Fourcc::Abgr8888,
                        (w as i32, h as i32),
                        scale as i32,
                        Transform::Normal,
                        None,
                    );
                    let hot = Point::from(((xhot / scale) as i32, (yhot / scale) as i32));
                    return Some((buf, hot));
                }
            }
            None
        });
        entry.clone().unwrap_or_else(|| self.fallback.clone())
    }
}

fn load(theme: &CursorTheme, name: &str, size: u32) -> Option<Image> {
    let path = theme.load_icon(name)?;
    let mut data = Vec::new();
    std::fs::File::open(path).ok()?.read_to_end(&mut data).ok()?;
    let images = parse_xcursor(&data)?;
    let best = images.iter().min_by_key(|i| (size as i32 - i.size as i32).abs())?;
    Some(best.clone())
}

/// A plain arrow: white with a dark outline, 20x20, hotspot at the tip.
fn drawn_arrow() -> (MemoryRenderBuffer, Point<i32, smithay::utils::Logical>) {
    const W: usize = 20;
    const H: usize = 20;
    let mut px = vec![0u8; W * H * 4];
    for y in 0..H {
        for x in 0..W {
            // Inside the arrow triangle: x <= y * 0.6 for the body, a tail below.
            let edge = (y as f32 * 0.62) as usize;
            let inside = x <= edge && y < 16 || (y >= 10 && y < 19 && x >= 4 && x <= 6 + (y - 10) / 3 && x >= (y - 10) / 2 + 3);
            let border = inside
                && (x == 0 || x == edge || y == 15 || (y >= 10 && (x == (y - 10) / 2 + 3 || x == 6 + (y - 10) / 3)));
            let i = (y * W + x) * 4;
            if inside {
                let c = if border { 20 } else { 250 };
                px[i] = c;
                px[i + 1] = c;
                px[i + 2] = c;
                px[i + 3] = 255;
            }
        }
    }
    let buf = MemoryRenderBuffer::from_slice(&px, Fourcc::Abgr8888, (W as i32, H as i32), 1, Transform::Normal, None);
    (buf, Point::from((0, 0)))
}
