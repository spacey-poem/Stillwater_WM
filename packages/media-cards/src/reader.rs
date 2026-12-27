//! Buffered `Read + Seek` stream and formatting helpers over `files-archive-host::handle-read`.
use std::io::{self, Read, Seek, SeekFrom};

use crate::stillwater::plugin::files_archive_host;

const CHUNK_SIZE: usize = 64 * 1024;
const MAX_READ: u32 = 4 * 1024 * 1024;

pub struct HandleReader {
    handle: u32,
    size: u64,
    pos: u64,
    buf_start: u64,
    buf: Vec<u8>,
}

impl HandleReader {
    pub fn new(handle: u32, size: u64) -> Self {
        Self {
            handle,
            size,
            pos: 0,
            buf_start: 0,
            buf: Vec::new(),
        }
    }

    fn fill_from(&mut self, offset: u64, min_len: usize) -> io::Result<()> {
        if offset >= self.size {
            self.buf_start = offset;
            self.buf.clear();
            return Ok(());
        }
        let want = (self.size - offset)
            .min(min_len.max(CHUNK_SIZE) as u64)
            .min(MAX_READ as u64) as u32;
        let data = files_archive_host::handle_read(self.handle, offset, want)
            .map_err(|e| io::Error::new(io::ErrorKind::Other, e))?;
        self.buf_start = offset;
        self.buf = data;
        Ok(())
    }
}

impl Read for HandleReader {
    fn read(&mut self, dst: &mut [u8]) -> io::Result<usize> {
        if dst.is_empty() || self.pos >= self.size {
            return Ok(0);
        }
        let buf_end = self.buf_start + self.buf.len() as u64;
        if self.pos < self.buf_start || self.pos >= buf_end {
            self.fill_from(self.pos, dst.len())?;
            if self.buf.is_empty() {
                return Ok(0);
            }
        }
        let rel = (self.pos - self.buf_start) as usize;
        let avail = (self.buf.len() - rel).min(dst.len());
        dst[..avail].copy_from_slice(&self.buf[rel..rel + avail]);
        self.pos += avail as u64;
        Ok(avail)
    }
}

impl Seek for HandleReader {
    fn seek(&mut self, style: SeekFrom) -> io::Result<u64> {
        let new_pos = match style {
            SeekFrom::Start(n) => n as i128,
            SeekFrom::End(d) => self.size as i128 + d as i128,
            SeekFrom::Current(d) => self.pos as i128 + d as i128,
        };
        if new_pos < 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "seek before start of file",
            ));
        }
        self.pos = new_pos as u64;
        Ok(self.pos)
    }
}

pub fn read_range(handle: u32, size: u64, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    if offset >= size || len == 0 {
        return Ok(Vec::new());
    }
    let want = (size - offset).min(len as u64) as usize;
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

pub fn ext_lower(name: &str) -> String {
    let base = name.rsplit('/').next().unwrap_or(name);
    match base.rfind('.') {
        Some(dot) if dot > 0 => base[dot + 1..].to_ascii_lowercase(),
        _ => String::new(),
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

pub fn clock(secs: f64) -> String {
    if !secs.is_finite() || secs <= 0.0 {
        return String::new();
    }
    let total = secs.round() as u64;
    let h = total / 3600;
    let m = (total % 3600) / 60;
    let s = total % 60;
    if h > 0 {
        format!("{h}:{m:02}:{s:02}")
    } else {
        format!("{m}:{s:02}")
    }
}

pub fn length_text(secs: f64) -> String {
    if !secs.is_finite() || secs <= 0.0 {
        return String::new();
    }
    let total = secs.round() as u64;
    let h = total / 3600;
    let m = (total % 3600) / 60;
    let s = total % 60;
    if h > 0 {
        if m > 0 {
            format!("{h} h {m} min")
        } else {
            format!("{h} h")
        }
    } else if m > 0 {
        format!("{m} min")
    } else {
        format!("{s} s")
    }
}

pub fn channels_text(ch: u32) -> &'static str {
    match ch {
        0 => "",
        1 => "Mono",
        2 => "Stereo",
        3 => "2.1",
        6 => "5.1",
        8 => "7.1",
        _ => "",
    }
}

pub fn bitrate_text(bps: u64) -> String {
    if bps == 0 {
        return String::new();
    }
    if bps >= 1_000_000 {
        format!("{:.1} Mb/s", bps as f64 / 1_000_000.0)
    } else {
        format!("{} kb/s", (bps + 500) / 1000)
    }
}

pub fn resolution_name(w: u32, h: u32) -> &'static str {
    let hi = w.max(h);
    let lo = w.min(h);
    if hi >= 7600 || lo >= 4300 {
        "8K"
    } else if hi >= 3800 || lo >= 2100 {
        "4K"
    } else if hi >= 2500 || lo >= 1400 {
        "1440p"
    } else if hi >= 1900 || lo >= 1060 {
        "1080p"
    } else if hi >= 1260 || lo >= 700 {
        "720p"
    } else if lo >= 470 {
        "480p"
    } else {
        ""
    }
}

pub fn iso_day(s: &str) -> String {
    let t = s.trim();
    if t.len() < 10 {
        return String::new();
    }
    let sep = t.as_bytes()[4];
    if sep != b'-' && sep != b':' {
        return String::new();
    }
    let (Ok(yr), Ok(mo), Ok(dy)) = (
        t[0..4].parse::<u32>(),
        t[5..7].parse::<u32>(),
        t[8..10].parse::<u32>(),
    ) else {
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

pub fn language_name(code: &str) -> String {
    let c = code.trim().to_ascii_lowercase();
    let s = match c.as_str() {
        "" | "und" => return String::new(),
        "en" | "eng" => "English",
        "es" | "spa" => "Spanish",
        "fr" | "fra" | "fre" => "French",
        "de" | "deu" | "ger" => "German",
        "it" | "ita" => "Italian",
        "pt" | "por" => "Portuguese",
        "ru" | "rus" => "Russian",
        "ja" | "jpn" => "Japanese",
        "ko" | "kor" => "Korean",
        "zh" | "zho" | "chi" => "Chinese",
        "hi" | "hin" => "Hindi",
        "ar" | "ara" => "Arabic",
        "nl" | "nld" | "dut" => "Dutch",
        "pl" | "pol" => "Polish",
        "sv" | "swe" => "Swedish",
        "tr" | "tur" => "Turkish",
        "ml" | "mal" => "Malayalam",
        "ta" | "tam" => "Tamil",
        other => other,
    };
    s.to_string()
}
