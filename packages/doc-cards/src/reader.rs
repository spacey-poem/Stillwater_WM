//! Bounded read-at helper and shared formatting utilities over `files-archive-host::handle-read`.
use crate::stillwater::plugin::files_archive_host;

const MAX_READ: u32 = 4 * 1024 * 1024;

pub fn read_range(handle: u32, total_size: u64, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    if offset >= total_size || len == 0 {
        return Ok(Vec::new());
    }
    let want = (total_size - offset).min(len as u64) as usize;
    let mut out = Vec::with_capacity(want.min(MAX_READ as usize));
    let mut cur = offset;
    let mut rem = want;
    while rem > 0 {
        let chunk_len = rem.min(MAX_READ as usize) as u32;
        let chunk = files_archive_host::handle_read(handle, cur, chunk_len)?;
        if chunk.is_empty() {
            break;
        }
        cur += chunk.len() as u64;
        rem = rem.saturating_sub(chunk.len());
        out.extend_from_slice(&chunk);
    }
    Ok(out)
}

pub fn human_size(bytes: u64) -> String {
    const KB: f64 = 1024.0;
    const MB: f64 = KB * 1024.0;
    const GB: f64 = MB * 1024.0;
    let b = bytes as f64;
    if bytes < 1024 {
        format!("{bytes} B")
    } else if b < MB {
        format!("{:.1} KB", b / KB)
    } else if b < GB {
        format!("{:.1} MB", b / MB)
    } else {
        format!("{:.2} GB", b / GB)
    }
}

pub fn thousands(n: u64) -> String {
    let s = n.to_string();
    let bytes = s.as_bytes();
    let mut out = String::with_capacity(bytes.len() + bytes.len() / 3);
    for (i, &b) in bytes.iter().enumerate() {
        if i > 0 && (bytes.len() - i) % 3 == 0 {
            out.push(',');
        }
        out.push(b as char);
    }
    out
}

pub fn read_time(words: u64) -> String {
    let mins = ((words + 115) / 230).max(1);
    format!("{mins} min")
}

pub fn iso_day(s: &str) -> String {
    let t = s.trim();
    let t = t.strip_prefix("D:").unwrap_or(t);
    if t.len() < 8 {
        return String::new();
    }
    // Accept YYYY-MM-DD... (ISO) or YYYYMMDD... (PDF date)
    let (y, m, d) = if t.as_bytes().get(4) == Some(&b'-') && t.len() >= 10 {
        (&t[0..4], &t[5..7], &t[8..10])
    } else {
        (&t[0..4], &t[4..6], &t[6..8])
    };
    let (Ok(yr), Ok(mo), Ok(dy)) = (y.parse::<u32>(), m.parse::<u32>(), d.parse::<u32>()) else {
        return String::new();
    };
    if yr < 1900 || !(1..=12).contains(&mo) || !(1..=31).contains(&dy) {
        return String::new();
    }
    const MONTHS: [&str; 12] = [
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    ];
    format!("{dy} {} {yr}", MONTHS[(mo - 1) as usize])
}

pub fn page_size_name(w: f32, h: f32) -> String {
    if w <= 0.0 || h <= 0.0 {
        return String::new();
    }
    let a = w.min(h);
    let b = w.max(h);
    let orient = if w > h { "landscape" } else { "portrait" };
    const SIZES: [(&str, f32, f32); 5] = [
        ("A4", 595.3, 841.9),
        ("Letter", 612.0, 792.0),
        ("Legal", 612.0, 1008.0),
        ("A3", 841.9, 1190.6),
        ("A5", 419.5, 595.3),
    ];
    for (name, sa, sb) in SIZES {
        if (a - sa).abs() < 3.0 && (b - sb).abs() < 3.0 {
            return format!("{name}, {orient}");
        }
    }
    let mw = (w / 72.0 * 25.4).round() as i32;
    let mh = (h / 72.0 * 25.4).round() as i32;
    format!("{mw} × {mh} mm")
}

pub fn count_words(text: &str) -> u64 {
    let mut n = 0u64;
    let mut in_tok = false;
    let mut wordy = false;
    for b in text.bytes() {
        if b.is_ascii_whitespace() {
            if in_tok && wordy {
                n += 1;
            }
            in_tok = false;
            wordy = false;
        } else {
            in_tok = true;
            if b.is_ascii_alphanumeric() || b >= 0x80 {
                wordy = true;
            }
        }
    }
    if in_tok && wordy {
        n += 1;
    }
    n
}

pub fn ext_lower(name: &str) -> String {
    let base = name.rsplit('/').next().unwrap_or(name);
    match base.rfind('.') {
        Some(dot) if dot > 0 => base[dot + 1..].to_ascii_lowercase(),
        _ => String::new(),
    }
}
