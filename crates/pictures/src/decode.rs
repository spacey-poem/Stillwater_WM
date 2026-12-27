//! A picture's file to pixels: PNG, JPEG, WebP, GIF (its first frame), BMP, ICO by `image`, SVG by `resvg`.

use std::io::Cursor;

use image::imageops::{self, FilterType};
use image::{DynamicImage, ImageDecoder, ImageReader, Limits, RgbaImage};
use moxcms::{ColorProfile, Layout, TransformOptions};
use resvg::{tiny_skia, usvg};

/// The longest side of a picture.
pub const SIDE: u32 = 16384;
/// What decoding one may take in memory.
const ROOM: u64 = 700 << 20;
/// An SVG that doesn't say how large it is.
const UNSAID: f32 = 256.0;

/// What is wanted.
#[derive(Clone, Copy, Debug)]
pub struct Want {
    /// An SVG: drawn into a square this large, in its middle, as large as fits; 0: its own size.
    pub square: u32,
    /// The longest side, the picture made smaller if it is larger; 0: as it is.
    pub most: u32,
}

/// Rows of RGBA, premultiplied, nothing between them.
pub struct Pixels {
    pub w: u32,
    pub h: u32,
    pub px: Vec<u8>,
}

/// An SVG begins with '<', after a BOM or spaces.
fn is_svg(data: &[u8]) -> bool {
    let data = data.strip_prefix(b"\xef\xbb\xbf").unwrap_or(data);
    data.iter().find(|b| !b.is_ascii_whitespace()) == Some(&b'<') || data.starts_with(&[0x1f, 0x8b])
}

pub fn decode(data: &[u8], want: Want) -> Result<Pixels, String> {
    if is_svg(data) {
        svg(data, want)
    } else {
        raster(data, want).map_err(|e| e.to_string())
    }
}

fn svg(data: &[u8], want: Want) -> Result<Pixels, String> {
    let options = usvg::Options { default_size: usvg::Size::from_wh(UNSAID, UNSAID).ok_or("no size")?, ..Default::default() };
    let tree = usvg::Tree::from_data(data, &options).map_err(|e| e.to_string())?;
    let (w, h) = (tree.size().width(), tree.size().height());
    let long = w.max(h);
    let most = if want.most == 0 { SIDE } else { want.most.min(SIDE) } as f32;
    let (scale, pw, ph) = if want.square > 0 {
        let side = want.square.min(SIDE);
        (side as f32 / long, side, side)
    } else {
        let k = (most / long).min(1.0);
        (k, ((w * k).ceil() as u32).max(1), ((h * k).ceil() as u32).max(1))
    };
    let (dx, dy) = if want.square > 0 { ((pw as f32 - w * scale) / 2.0, (ph as f32 - h * scale) / 2.0) } else { (0.0, 0.0) };
    let mut map = tiny_skia::Pixmap::new(pw, ph).ok_or("too large")?;
    resvg::render(&tree, tiny_skia::Transform::from_row(scale, 0.0, 0.0, scale, dx, dy), &mut map.as_mut());
    Ok(Pixels { w: pw, h: ph, px: map.take() })
}

/// The colours as sRGB has them. A profile that isn't one, or not of red, green and blue: as they are.
fn to_srgb(img: &mut RgbaImage, icc: &[u8]) {
    let Ok(profile) = ColorProfile::new_from_slice(icc) else { return };
    let Ok(t) = profile.create_transform_8bit(Layout::Rgba, &ColorProfile::new_srgb(), Layout::Rgba, TransformOptions::default()) else { return };
    let row = img.width() as usize * 4;
    let mut out = vec![0; row];
    for px in img.chunks_exact_mut(row) {
        if t.transform(px, &mut out).is_err() {
            return;
        }
        px.copy_from_slice(&out);
    }
}

/// `img` with its longer side at `most` px at most (0: as it is).
fn smaller(img: RgbaImage, most: u32) -> RgbaImage {
    let long = img.width().max(img.height());
    if most == 0 || long <= most {
        return img;
    }
    let fit = |v: u32| ((v as u64 * most as u64 + long as u64 / 2) / long as u64).max(1) as u32;
    let (w, h) = (fit(img.width()), fit(img.height()));
    // Much larger: first by whole pixels, which is quick.
    if long / most >= 4 {
        return imageops::resize(&imageops::thumbnail(&img, w * 2, h * 2), w, h, FilterType::Triangle);
    }
    imageops::resize(&img, w, h, FilterType::Triangle)
}

fn raster(data: &[u8], want: Want) -> image::ImageResult<Pixels> {
    let mut reader = ImageReader::new(Cursor::new(data)).with_guessed_format()?;
    let mut limits = Limits::default();
    limits.max_image_width = Some(SIDE);
    limits.max_image_height = Some(SIDE);
    limits.max_alloc = Some(ROOM);
    reader.limits(limits);
    let mut decoder = reader.into_decoder()?;
    let turned = decoder.orientation()?;
    let icc = decoder.icc_profile().ok().flatten();
    let mut img = DynamicImage::from_decoder(decoder)?;
    img.apply_orientation(turned);
    // A CMYK or gray profile isn't for what the decoder gives; to_srgb leaves those alone.
    let mut img = img.into_rgba8();
    // Without a hole in it there is nothing to weigh by: made smaller first, the rest is quick.
    let whole = img.chunks_exact(4).all(|p| p[3] == 255);
    if whole {
        img = smaller(img, want.most);
    }
    if let Some(icc) = icc {
        to_srgb(&mut img, &icc);
    }
    if !whole {
        for p in img.chunks_exact_mut(4) {
            let a = p[3] as u32;
            for v in &mut p[..3] {
                *v = ((*v as u32 * a + 127) / 255) as u8;
            }
        }
        img = smaller(img, want.most);
    }
    Ok(Pixels { w: img.width(), h: img.height(), px: img.into_raw() })
}
