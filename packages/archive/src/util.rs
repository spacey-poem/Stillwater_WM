//! Shared archive path normalization, safety checks, and timestamp helpers.
use std::collections::BTreeSet;

/// Returns `(cleaned_path, is_unsafe)`. Backslashes become `/`, leading `./` and `/` are stripped.
/// Any `..` segment or leading `/` marks the path unsafe (never written during extraction).
pub fn normalize_entry_path(raw: &str) -> (String, bool) {
    let norm = raw.replace('\\', "/");
    let mut unsafe_path = norm.starts_with('/') || norm.contains('\0');
    let mut parts = Vec::new();
    for seg in norm.split('/') {
        if seg.is_empty() || seg == "." {
            continue;
        }
        if seg == ".." {
            unsafe_path = true;
            continue;
        }
        // Windows drive prefix (e.g. "C:")
        if parts.is_empty() && seg.len() == 2 && seg.as_bytes()[1] == b':' && seg.as_bytes()[0].is_ascii_alphabetic() {
            unsafe_path = true;
            continue;
        }
        parts.push(seg);
    }
    (parts.join("/"), unsafe_path)
}

pub fn normalize_inner_dir(raw: &str) -> String {
    let (clean, _) = normalize_entry_path(raw.trim_matches('/'));
    clean
}

pub fn base_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

pub fn parent_dir(path: &str) -> &str {
    match path.rsplit_once('/') {
        Some((p, _)) => p,
        None => "",
    }
}

pub fn is_hidden(name: &str) -> bool {
    name.starts_with('.') && name != "." && name != ".."
}

/// Computes `one_folder` if every top-level entry shares a single directory name.
pub fn find_one_folder<'a>(paths: impl Iterator<Item = &'a str>) -> String {
    let mut tops = BTreeSet::new();
    for p in paths {
        if p.is_empty() {
            continue;
        }
        let top = p.split('/').next().unwrap_or("");
        if !top.is_empty() {
            tops.insert(top);
            if tops.len() > 1 {
                return String::new();
            }
        }
    }
    tops.into_iter().next().unwrap_or("").to_string()
}

/// Convert DOS date/time (ZIP header) to approximate Unix epoch seconds (UTC).
pub fn dos_to_unix(date: u16, time: u16) -> i64 {
    let year = ((date >> 9) & 0x7f) as i64 + 1980;
    let month = ((date >> 5) & 0x0f) as i64;
    let day = (date & 0x1f) as i64;
    let hour = ((time >> 11) & 0x1f) as i64;
    let min = ((time >> 5) & 0x3f) as i64;
    let sec = ((time & 0x1f) as i64) * 2;
    if !(1..=12).contains(&month) || !(1..=31).contains(&day) {
        return 0;
    }
    // Howard Hinnant's civil-from-days inverse.
    let y = year - if month <= 2 { 1 } else { 0 };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = y - era * 400;
    let m = month + if month > 2 { -3 } else { 9 };
    let doy = (153 * m + 2) / 5 + day - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    let days = era * 146097 + doe - 719468;
    days * 86400 + hour * 3600 + min * 60 + sec
}

pub fn format_method(m: u16) -> &'static str {
    match m {
        0 => "Stored",
        8 => "Deflate",
        9 => "Deflate64",
        12 => "BZIP2",
        14 => "LZMA",
        93 => "Zstd",
        95 => "XZ",
        99 => "AES",
        _ => "Unknown",
    }
}

pub fn matches_subtree(entry_path: &str, filter: &str) -> bool {
    if filter.is_empty() {
        return true;
    }
    entry_path == filter
        || (entry_path.len() > filter.len()
            && entry_path.starts_with(filter)
            && entry_path.as_bytes()[filter.len()] == b'/')
}

pub fn strip_subtree_prefix<'a>(entry_path: &'a str, filter: &str) -> &'a str {
    if filter.is_empty() {
        return entry_path;
    }
    let parent = parent_dir(filter);
    if parent.is_empty() {
        entry_path
    } else if entry_path.len() > parent.len() && entry_path.starts_with(parent) {
        &entry_path[parent.len() + 1..]
    } else {
        entry_path
    }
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
