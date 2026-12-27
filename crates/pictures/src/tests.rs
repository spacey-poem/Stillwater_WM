use image::{ExtendedColorType, ImageEncoder, Rgba, RgbaImage};

use crate::decode::{decode, Want, SIDE};

const AS_IS: Want = Want { square: 0, most: 0 };

fn sample(w: u32, h: u32) -> RgbaImage {
    RgbaImage::from_fn(w, h, |x, y| Rgba([(x * 5) as u8, (y * 5) as u8, 90, if x < w / 2 { 255 } else { 128 }]))
}
fn png(img: &RgbaImage) -> Vec<u8> {
    let mut out = Vec::new();
    image::codecs::png::PngEncoder::new(&mut out).write_image(img, img.width(), img.height(), ExtendedColorType::Rgba8).unwrap();
    out
}

#[test]
fn a_png_is_premultiplied() {
    let p = decode(&png(&sample(40, 30)), AS_IS).unwrap();
    assert_eq!((p.w, p.h, p.px.len()), (40, 30, 40 * 30 * 4));
    assert_eq!(p.px[..4], [0, 0, 90, 255]);
    let at = (10 * 40 + 30) * 4;
    assert_eq!(p.px[at..at + 4], [75, 25, 45, 128]);
}

#[test]
fn made_smaller_never_larger() {
    let data = png(&sample(400, 100));
    let p = decode(&data, Want { square: 0, most: 50 }).unwrap();
    assert_eq!((p.w, p.h), (50, 13));
    let p = decode(&data, Want { square: 0, most: 1000 }).unwrap();
    assert_eq!((p.w, p.h), (400, 100));
}

#[test]
fn an_svg_in_its_square() {
    let svg = br##"<?xml version="1.0"?><svg xmlns="http://www.w3.org/2000/svg" width="20" height="10"><rect width="20" height="10" fill="#f00"/></svg>"##;
    let p = decode(svg, Want { square: 64, most: 0 }).unwrap();
    assert_eq!((p.w, p.h), (64, 64));
    let at = |x: usize, y: usize| &p.px[(y * 64 + x) * 4..][..4];
    assert_eq!(at(32, 32), [255, 0, 0, 255]);
    assert_eq!(at(32, 4), [0, 0, 0, 0]);
    let p = decode(svg, AS_IS).unwrap();
    assert_eq!((p.w, p.h), (20, 10));
}

#[test]
fn a_jpeg_is_turned_as_it_says() {
    let img = image::RgbImage::from_fn(32, 16, |x, _| image::Rgb(if x < 16 { [250, 10, 10] } else { [10, 10, 250] }));
    let mut jpeg = Vec::new();
    image::codecs::jpeg::JpegEncoder::new_with_quality(&mut jpeg, 95).write_image(&img, 32, 16, ExtendedColorType::Rgb8).unwrap();
    // APP1 with one entry: orientation 6 (a quarter turn clockwise).
    let exif = b"\xff\xe1\x00\x22Exif\0\0II*\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0\x06\0\0\0\0\0\0\0";
    let turned = [&jpeg[..2], exif, &jpeg[2..]].concat();
    let p = decode(&turned, AS_IS).unwrap();
    assert_eq!((p.w, p.h), (16, 32));
    assert!(p.px[0] > 200 && p.px[2] < 60, "the left side is on top");
}

#[test]
fn what_is_broken_is_refused() {
    let good = png(&sample(64, 64));
    for data in [&b""[..], b"hello", b"<svg", b"<svg xmlns='http://www.w3.org/2000/svg'><g>", &good[..60], b"\x89PNG\r\n\x1a\n", b"GIF89a\xff\xff\xff\xff\0\0\0", b"BM\0\0\0\0"] {
        assert!(decode(data, AS_IS).is_err());
    }
    // A header that promises far more than there is.
    let mut bomb = good.clone();
    bomb[16..24].copy_from_slice(&[0x7f, 0xff, 0xff, 0xff, 0x7f, 0xff, 0xff, 0xff]);
    assert!(decode(&bomb, AS_IS).is_err());
    let svg = format!("<svg xmlns='http://www.w3.org/2000/svg' width='{0}' height='{0}'/>", 1e9);
    let p = decode(svg.as_bytes(), Want { square: 0, most: 100 }).unwrap();
    assert!(p.w <= 100 && p.w <= SIDE);
}

/// Every byte of small files changed in turn: an answer or a refusal, never a panic (which would end only the program).
#[test]
fn bytes_changed() {
    let img = sample(12, 9);
    let mut files = vec![png(&img)];
    let mut gif = Vec::new();
    image::codecs::gif::GifEncoder::new(&mut gif).encode(&img, 12, 9, ExtendedColorType::Rgba8).unwrap();
    files.push(gif);
    let mut webp = Vec::new();
    image::codecs::webp::WebPEncoder::new_lossless(&mut webp).write_image(&img, 12, 9, ExtendedColorType::Rgba8).unwrap();
    files.push(webp);
    let mut jpeg = Vec::new();
    image::codecs::jpeg::JpegEncoder::new(&mut jpeg).write_image(&image::DynamicImage::ImageRgba8(img).to_rgb8(), 12, 9, ExtendedColorType::Rgb8).unwrap();
    files.push(jpeg);
    for f in files {
        assert!(decode(&f, AS_IS).is_ok());
        for i in 0..f.len() {
            for v in [0, 0x7f, 0xff, f[i] ^ 1] {
                let mut g = f.clone();
                g[i] = v;
                let _ = decode(&g, Want { square: 0, most: 64 });
            }
        }
    }
}
