//! Image dimensions and EXIF inspector via `imagesize` and `kamadak-exif`.
use std::io::Cursor;

use exif::{In, Rational, Tag, Value};
use imagesize::ImageType;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const MAX_EXIF_READ: usize = 2 * 1024 * 1024;

fn format_name(ty: ImageType, ext: &str) -> &'static str {
    match ty {
        ImageType::Jpeg => "JPEG image",
        ImageType::Png => "PNG image",
        ImageType::Gif => "GIF image",
        ImageType::Webp => "WebP image",
        ImageType::Bmp => "BMP image",
        ImageType::Tiff => "TIFF image",
        ImageType::Ico => "Icon",
        ImageType::Heif(_) => "HEIF image",
        ImageType::Qoi => "QOI image",
        ImageType::Psd => "Photoshop image",
        ImageType::Pnm => "Netpbm image",
        ImageType::Tga => "TGA image",
        _ => match ext {
            "avif" => "AVIF image",
            "svg" => "SVG image",
            _ => "Image",
        },
    }
}

fn rational_f64(r: &Rational) -> Option<f64> {
    if r.denom == 0 {
        None
    } else {
        Some(r.num as f64 / r.denom as f64)
    }
}

fn field_text(exif: &exif::Exif, tag: Tag) -> String {
    exif.get_field(tag, In::PRIMARY)
        .map(|f| {
            let s = f.display_value().to_string();
            s.trim().trim_matches('"').trim().to_string()
        })
        .unwrap_or_default()
}

fn field_rational(exif: &exif::Exif, tag: Tag) -> Option<f64> {
    match &exif.get_field(tag, In::PRIMARY)?.value {
        Value::Rational(v) if !v.is_empty() => rational_f64(&v[0]),
        _ => None,
    }
}

fn field_uint(exif: &exif::Exif, tag: Tag) -> Option<u32> {
    exif.get_field(tag, In::PRIMARY)?.value.get_uint(0)
}

fn gps_coord(exif: &exif::Exif, coord_tag: Tag, ref_tag: Tag, neg_ref: char) -> Option<f64> {
    let field = exif.get_field(coord_tag, In::PRIMARY)?;
    let Value::Rational(v) = &field.value else {
        return None;
    };
    if v.len() < 3 {
        return None;
    }
    let deg = rational_f64(&v[0])?;
    let min = rational_f64(&v[1])?;
    let sec = rational_f64(&v[2])?;
    let mut val = deg + min / 60.0 + sec / 3600.0;
    let r = field_text(exif, ref_tag);
    if r.starts_with(neg_ref) || r.starts_with(neg_ref.to_ascii_lowercase()) {
        val = -val;
    }
    Some(val)
}

fn exposure_text(secs: f64) -> String {
    if secs <= 0.0 {
        return String::new();
    }
    if secs >= 0.999 {
        if (secs - secs.round()).abs() < 0.05 {
            format!("{:.0} s", secs)
        } else {
            format!("{:.1} s", secs)
        }
    } else {
        let inv = (1.0 / secs).round();
        format!("1/{inv:.0} s")
    }
}

fn orientation_text(o: u32) -> &'static str {
    match o {
        1 => "Normal",
        2 => "Mirrored",
        3 => "Rotated 180°",
        6 => "Rotated 90° CW",
        8 => "Rotated 90° CCW",
        _ => "",
    }
}

fn detect_animated(head: &[u8], ty: Option<ImageType>) -> bool {
    match ty {
        Some(ImageType::Gif) => {
            // Multiple Graphic Control Extensions or Image Descriptors indicate animation.
            let mut gce = 0usize;
            for w in head.windows(3) {
                if w == [0x21, 0xF9, 0x04] {
                    gce += 1;
                    if gce > 1 {
                        return true;
                    }
                }
            }
            false
        }
        Some(ImageType::Webp) => head.windows(4).any(|w| w == b"ANIM"),
        Some(ImageType::Png) => head.windows(4).any(|w| w == b"acTL"),
        _ => false,
    }
}

pub fn inspect(handle: u32, size: u64, name: &str) -> Result<InspectorDoc, String> {
    let ext = reader::ext_lower(name);
    let head = reader::read_range(handle, size, 0, MAX_EXIF_READ.min(size as usize))?;

    let ty = imagesize::image_type(&head).ok();
    let dims = imagesize::blob_size(&head).ok();
    if ty.is_none() && dims.is_none() {
        return Err("fallback:unrecognized image header".into());
    }
    let format = ty.map(|t| format_name(t, &ext)).unwrap_or("Image");
    let animated = detect_animated(&head, ty);

    let mut w = dims.map(|d| d.width as u32).unwrap_or(0);
    let mut h = dims.map(|d| d.height as u32).unwrap_or(0);

    let parsed_exif = exif::Reader::new()
        .read_from_container(&mut Cursor::new(&head))
        .ok();

    let mut orientation = 0u32;
    let mut date_taken = String::new();
    let mut camera = String::new();
    let mut lens = String::new();
    let mut focal = None;
    let mut focal35 = None;
    let mut fnumber = None;
    let mut exposure = None;
    let mut iso = None;
    let mut flash = None;
    let mut gps = None;

    if let Some(ex) = &parsed_exif {
        orientation = field_uint(ex, Tag::Orientation).unwrap_or(0);
        if matches!(orientation, 5..=8) && w > 0 && h > 0 {
            std::mem::swap(&mut w, &mut h);
        }
        let dt = field_text(ex, Tag::DateTimeOriginal);
        let dt = if dt.is_empty() {
            field_text(ex, Tag::DateTime)
        } else {
            dt
        };
        date_taken = reader::iso_day(&dt);

        let make = field_text(ex, Tag::Make);
        let model = field_text(ex, Tag::Model);
        camera = if !make.is_empty() && !model.is_empty() {
            if model.to_ascii_lowercase().starts_with(&make.to_ascii_lowercase()) {
                model
            } else {
                format!("{make} {model}")
            }
        } else if !model.is_empty() {
            model
        } else {
            make
        };
        lens = field_text(ex, Tag::LensModel);
        focal = field_rational(ex, Tag::FocalLength);
        focal35 = field_uint(ex, Tag::FocalLengthIn35mmFilm);
        fnumber = field_rational(ex, Tag::FNumber);
        exposure = field_rational(ex, Tag::ExposureTime);
        iso = field_uint(ex, Tag::PhotographicSensitivity);
        flash = field_uint(ex, Tag::Flash);

        if let (Some(lat), Some(lon)) = (
            gps_coord(ex, Tag::GPSLatitude, Tag::GPSLatitudeRef, 'S'),
            gps_coord(ex, Tag::GPSLongitude, Tag::GPSLongitudeRef, 'W'),
        ) {
            gps = Some((lat, lon));
        }
    }

    let mut stats = Vec::new();
    if w > 0 && h > 0 {
        stats.push(InspectorStat {
            label: "Dimensions".into(),
            value: format!("{w} × {h}"),
        });
        let mp = (w as f64 * h as f64) / 1_000_000.0;
        if mp >= 0.1 {
            stats.push(InspectorStat {
                label: "Megapixels".into(),
                value: format!("{mp:.1} MP"),
            });
        }
    }
    if animated {
        stats.push(InspectorStat {
            label: "Type".into(),
            value: "Animated".into(),
        });
    }

    let mut about_rows = Vec::new();
    if w > 0 && h > 0 {
        about_rows.push(InspectorRow {
            label: "Dimensions".into(),
            value: format!("{w} × {h} px"),
            tone: String::new(),
        });
        let mp = (w as f64 * h as f64) / 1_000_000.0;
        if mp >= 0.1 {
            about_rows.push(InspectorRow {
                label: "Megapixels".into(),
                value: format!("{mp:.1} MP"),
                tone: String::new(),
            });
        }
    }
    about_rows.push(InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    });
    if animated {
        about_rows.push(InspectorRow {
            label: "Animation".into(),
            value: "Animated".into(),
            tone: String::new(),
        });
    }
    let orient_str = orientation_text(orientation);
    if !orient_str.is_empty() && orientation != 1 {
        about_rows.push(InspectorRow {
            label: "Orientation".into(),
            value: orient_str.into(),
            tone: String::new(),
        });
    }
    if !date_taken.is_empty() {
        about_rows.push(InspectorRow {
            label: "Taken".into(),
            value: date_taken,
            tone: String::new(),
        });
    }

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: String::new(),
        rows: about_rows,
        actions: Vec::new(),
    }];

    let mut cam_rows = Vec::new();
    if !camera.is_empty() {
        cam_rows.push(InspectorRow {
            label: "Camera".into(),
            value: camera,
            tone: String::new(),
        });
    }
    if !lens.is_empty() {
        cam_rows.push(InspectorRow {
            label: "Lens".into(),
            value: lens,
            tone: String::new(),
        });
    }
    if let Some(f) = focal {
        let mut s = format!("{f:.0} mm");
        if let Some(f35) = focal35 {
            if f35 > 0 && (f35 as f64 - f).abs() > 1.0 {
                s.push_str(&format!(" ({f35} mm eq.)"));
            }
        }
        cam_rows.push(InspectorRow {
            label: "Focal length".into(),
            value: s,
            tone: String::new(),
        });
    }
    if let Some(fn_) = fnumber {
        if fn_ > 0.0 {
            cam_rows.push(InspectorRow {
                label: "Aperture".into(),
                value: format!("f/{fn_:.1}"),
                tone: String::new(),
            });
        }
    }
    if let Some(ex) = exposure {
        let t = exposure_text(ex);
        if !t.is_empty() {
            cam_rows.push(InspectorRow {
                label: "Exposure".into(),
                value: t,
                tone: String::new(),
            });
        }
    }
    if let Some(i) = iso {
        if i > 0 {
            cam_rows.push(InspectorRow {
                label: "ISO".into(),
                value: i.to_string(),
                tone: String::new(),
            });
        }
    }
    if let Some(fl) = flash {
        cam_rows.push(InspectorRow {
            label: "Flash".into(),
            value: if (fl & 1) != 0 { "Fired" } else { "Off" }.into(),
            tone: String::new(),
        });
    }
    if !cam_rows.is_empty() {
        cards.push(InspectorCard {
            title: "Camera".into(),
            icon: "photo_camera".into(),
            tone: String::new(),
            body: String::new(),
            rows: cam_rows,
            actions: Vec::new(),
        });
    }

    if let Some((lat, lon)) = gps {
        let lat_dir = if lat >= 0.0 { 'N' } else { 'S' };
        let lon_dir = if lon >= 0.0 { 'E' } else { 'W' };
        let coord = format!("{:.4}° {lat_dir}, {:.4}° {lon_dir}", lat.abs(), lon.abs());
        let url = format!("https://www.openstreetmap.org/?mlat={lat:.5}&mlon={lon:.5}#map=15/{lat:.5}/{lon:.5}");
        cards.push(InspectorCard {
            title: "Where it was taken".into(),
            icon: "location_on".into(),
            tone: String::new(),
            body: coord,
            rows: Vec::new(),
            actions: vec![InspectorAction {
                id: format!("open-url:{url}"),
                label: "Show on a map".into(),
                icon: "map".into(),
                primary: false,
            }],
        });
    }

    let mut sub_parts = Vec::new();
    if w > 0 && h > 0 {
        sub_parts.push(format!("{w} × {h}"));
    }
    if animated {
        sub_parts.push("Animated".into());
    }

    Ok(InspectorDoc {
        format: format.into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
