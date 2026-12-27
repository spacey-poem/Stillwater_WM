//! Bounded read-at helper over `files-archive-host::handle-read`.
use crate::stillwater::plugin::files_archive_host;

const MAX_READ: u32 = 4 * 1024 * 1024;

pub fn read_range(handle: u32, total_size: u64, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    if offset >= total_size || len == 0 {
        return Ok(Vec::new());
    }
    let want = (total_size - offset).min(len as u64) as usize;
    let mut out = Vec::with_capacity(want);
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

pub fn format_unix_date(ts: i64) -> String {
    if ts <= 0 {
        return String::new();
    }
    // Days since 1970-01-01 -> YYYY-MM-DD (Howard Hinnant's civil_from_days).
    let z = ts.div_euclid(86400) + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = (z - era * 146097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let yr = if m <= 2 { y + 1 } else { y };
    format!("{yr:04}-{m:02}-{d:02}")
}
