//! Pure-Rust PDF metadata inspector (header version, /Encrypt, page count, MediaBox, /Info dict).
use crate::exports::stillwater::plugin::archive_provider::{
    InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const MAX_SCAN_BYTES: usize = 8 * 1024 * 1024;
const TAIL_SCAN_BYTES: usize = 1024 * 1024;

#[derive(Default)]
struct PdfMeta {
    version: String,
    pages: u64,
    page_w: f32,
    page_h: f32,
    encrypted: bool,
    obj_streams: bool,
    title: String,
    author: String,
    subject: String,
    keywords: String,
    creator: String,
    producer: String,
    created: String,
}

fn find_sub(hay: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || hay.len() < needle.len() {
        return None;
    }
    hay.windows(needle.len()).position(|w| w == needle)
}

fn decode_utf16be(bytes: &[u8]) -> String {
    let mut u16s = Vec::with_capacity(bytes.len() / 2);
    for pair in bytes.chunks_exact(2) {
        u16s.push(u16::from_be_bytes([pair[0], pair[1]]));
    }
    String::from_utf16_lossy(&u16s).trim().to_string()
}

fn decode_pdf_literal(data: &[u8], start: usize) -> (String, usize) {
    // Assumes data[start] == b'('
    let mut i = start + 1;
    let mut depth = 1usize;
    let mut raw = Vec::new();
    while i < data.len() && depth > 0 {
        let b = data[i];
        if b == b'\\' && i + 1 < data.len() {
            i += 1;
            match data[i] {
                b'n' => raw.push(b'\n'),
                b'r' => raw.push(b'\r'),
                b't' => raw.push(b'\t'),
                b'b' => raw.push(0x08),
                b'f' => raw.push(0x0c),
                b'(' | b')' | b'\\' => raw.push(data[i]),
                b'\r' => {
                    if i + 1 < data.len() && data[i + 1] == b'\n' {
                        i += 1;
                    }
                }
                b'\n' => {}
                d if (b'0'..=b'7').contains(&d) => {
                    let mut val = (d - b'0') as u32;
                    for _ in 0..2 {
                        if i + 1 < data.len() && (b'0'..=b'7').contains(&data[i + 1]) {
                            i += 1;
                            val = val * 8 + (data[i] - b'0') as u32;
                        } else {
                            break;
                        }
                    }
                    raw.push((val & 0xff) as u8);
                }
                other => raw.push(other),
            }
            i += 1;
        } else if b == b'(' {
            depth += 1;
            raw.push(b);
            i += 1;
        } else if b == b')' {
            depth -= 1;
            if depth > 0 {
                raw.push(b);
            }
            i += 1;
        } else {
            raw.push(b);
            i += 1;
        }
    }
    let s = if raw.starts_with(&[0xFE, 0xFF]) {
        decode_utf16be(&raw[2..])
    } else if raw.starts_with(&[0xEF, 0xBB, 0xBF]) {
        String::from_utf8_lossy(&raw[3..]).trim().to_string()
    } else {
        match std::str::from_utf8(&raw) {
            Ok(valid) => valid.trim().to_string(),
            Err(_) => raw.iter().map(|&c| c as char).collect::<String>().trim().to_string(),
        }
    };
    (s, i)
}

fn hex_val(b: u8) -> Option<u8> {
    match b {
        b'0'..=b'9' => Some(b - b'0'),
        b'a'..=b'f' => Some(b - b'a' + 10),
        b'A'..=b'F' => Some(b - b'A' + 10),
        _ => None,
    }
}

fn decode_pdf_hex(data: &[u8], start: usize) -> (String, usize) {
    let mut i = start + 1;
    let mut nibbles = Vec::new();
    while i < data.len() && data[i] != b'>' {
        if let Some(v) = hex_val(data[i]) {
            nibbles.push(v);
        }
        i += 1;
    }
    if i < data.len() {
        i += 1;
    }
    if nibbles.len() % 2 == 1 {
        nibbles.push(0);
    }
    let mut raw = Vec::with_capacity(nibbles.len() / 2);
    for pair in nibbles.chunks_exact(2) {
        raw.push((pair[0] << 4) | pair[1]);
    }
    let s = if raw.starts_with(&[0xFE, 0xFF]) {
        decode_utf16be(&raw[2..])
    } else {
        String::from_utf8_lossy(&raw).trim().to_string()
    };
    (s, i)
}

fn skip_ws(data: &[u8], mut i: usize) -> usize {
    while i < data.len() && matches!(data[i], b' ' | b'\t' | b'\r' | b'\n' | 0x0c | 0x00) {
        i += 1;
    }
    i
}

fn is_delim(b: u8) -> bool {
    matches!(
        b,
        b' ' | b'\t' | b'\r' | b'\n' | 0x0c | 0x00 | b'/' | b'<' | b'>' | b'[' | b']' | b'(' | b')'
    )
}

fn find_key_value_string(dict: &[u8], key: &[u8]) -> Option<String> {
    let mut pos = 0;
    while let Some(rel) = find_sub(&dict[pos..], key) {
        let after = pos + rel + key.len();
        if after < dict.len() && !is_delim(dict[after]) {
            pos = after;
            continue;
        }
        let v = skip_ws(dict, after);
        if v < dict.len() {
            if dict[v] == b'(' {
                let (s, _) = decode_pdf_literal(dict, v);
                if !s.is_empty() {
                    return Some(s);
                }
            } else if dict[v] == b'<' && v + 1 < dict.len() && dict[v + 1] != b'<' {
                let (s, _) = decode_pdf_hex(dict, v);
                if !s.is_empty() {
                    return Some(s);
                }
            }
        }
        pos = after;
    }
    None
}

fn parse_uint_after(data: &[u8], key: &[u8]) -> Option<u64> {
    let mut pos = 0;
    let mut best = None;
    while let Some(rel) = find_sub(&data[pos..], key) {
        let after = pos + rel + key.len();
        if after < data.len() && !is_delim(data[after]) {
            pos = after;
            continue;
        }
        let mut i = skip_ws(data, after);
        let start = i;
        while i < data.len() && data[i].is_ascii_digit() {
            i += 1;
        }
        if i > start {
            if let Ok(s) = std::str::from_utf8(&data[start..i]) {
                if let Ok(v) = s.parse::<u64>() {
                    // Reject indirect references like "/Count 12 0 R"
                    let j = skip_ws(data, i);
                    let looks_ref = j < data.len() && data[j].is_ascii_digit();
                    if !looks_ref && v > 0 && best.map_or(true, |b| v > b) {
                        best = Some(v);
                    }
                }
            }
        }
        pos = after;
    }
    best
}

fn parse_mediabox(data: &[u8]) -> Option<(f32, f32)> {
    let mut pos = 0;
    while let Some(rel) = find_sub(&data[pos..], b"/MediaBox") {
        let after = pos + rel + b"/MediaBox".len();
        let i = skip_ws(data, after);
        if i < data.len() && data[i] == b'[' {
            if let Some(end_rel) = data[i + 1..].iter().position(|&b| b == b']') {
                let inner = String::from_utf8_lossy(&data[i + 1..i + 1 + end_rel]);
                let nums: Vec<f32> = inner
                    .split_whitespace()
                    .filter_map(|s| s.parse::<f32>().ok())
                    .collect();
                if nums.len() >= 4 {
                    let w = (nums[2] - nums[0]).abs();
                    let h = (nums[3] - nums[1]).abs();
                    if w > 1.0 && h > 1.0 {
                        return Some((w, h));
                    }
                }
            }
        }
        pos = after;
    }
    None
}

fn count_page_objs(data: &[u8]) -> u64 {
    let mut count = 0u64;
    let mut pos = 0;
    let needle = b"/Type";
    while let Some(rel) = find_sub(&data[pos..], needle) {
        let after = pos + rel + needle.len();
        let i = skip_ws(data, after);
        if data[i..].starts_with(b"/Page") {
            let next = i + 5;
            if next >= data.len() || is_delim(data[next]) {
                count += 1;
            }
        }
        pos = after;
    }
    count
}

fn parse_obj_ref(data: &[u8], key: &[u8]) -> Option<u32> {
    let mut pos = 0;
    while let Some(rel) = find_sub(&data[pos..], key) {
        let after = pos + rel + key.len();
        if after < data.len() && !is_delim(data[after]) {
            pos = after;
            continue;
        }
        let mut i = skip_ws(data, after);
        let start = i;
        while i < data.len() && data[i].is_ascii_digit() {
            i += 1;
        }
        if i > start {
            if let Ok(obj_num) = std::str::from_utf8(&data[start..i]).unwrap_or("").parse::<u32>() {
                let j = skip_ws(data, i);
                if j < data.len() && data[j].is_ascii_digit() {
                    return Some(obj_num);
                }
            }
        }
        pos = after;
    }
    None
}

fn extract_obj_slice<'a>(data: &'a [u8], obj_num: u32) -> Option<&'a [u8]> {
    let marker = format!("{obj_num} 0 obj");
    let mb = marker.as_bytes();
    let mut pos = 0;
    while let Some(rel) = find_sub(&data[pos..], mb) {
        let at = pos + rel;
        if at == 0 || is_delim(data[at - 1]) {
            let start = at + mb.len();
            if let Some(end_rel) = find_sub(&data[start..], b"endobj") {
                return Some(&data[start..start + end_rel]);
            }
            return Some(&data[start..]);
        }
        pos = at + mb.len();
    }
    None
}

fn fill_info_from_dict(dict: &[u8], meta: &mut PdfMeta) {
    if meta.title.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Title") {
            meta.title = v;
        }
    }
    if meta.author.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Author") {
            meta.author = v;
        }
    }
    if meta.subject.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Subject") {
            meta.subject = v;
        }
    }
    if meta.keywords.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Keywords") {
            meta.keywords = v;
        }
    }
    if meta.creator.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Creator") {
            meta.creator = v;
        }
    }
    if meta.producer.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/Producer") {
            meta.producer = v;
        }
    }
    if meta.created.is_empty() {
        if let Some(v) = find_key_value_string(dict, b"/CreationDate") {
            let d = reader::iso_day(&v);
            if !d.is_empty() {
                meta.created = d;
            }
        }
    }
}

fn scan_chunk(data: &[u8], meta: &mut PdfMeta) {
    if find_sub(data, b"/Encrypt").is_some() {
        meta.encrypted = true;
    }
    if find_sub(data, b"/ObjStm").is_some() {
        meta.obj_streams = true;
    }
    if meta.page_w == 0.0 {
        if let Some((w, h)) = parse_mediabox(data) {
            meta.page_w = w;
            meta.page_h = h;
        }
    }
    if let Some(c) = parse_uint_after(data, b"/Count") {
        if c > meta.pages {
            meta.pages = c;
        }
    }
    if let Some(info_num) = parse_obj_ref(data, b"/Info") {
        if let Some(obj) = extract_obj_slice(data, info_num) {
            fill_info_from_dict(obj, meta);
        }
    }
    fill_info_from_dict(data, meta);
}

pub fn inspect(handle: u32, size: u64) -> Result<InspectorDoc, String> {
    let head = reader::read_range(handle, size, 0, MAX_SCAN_BYTES.min(size as usize))?;
    if !head.starts_with(b"%PDF-") {
        return Err("fallback:not a PDF header".into());
    }

    let mut meta = PdfMeta::default();
    let ver_end = head[5..]
        .iter()
        .take(8)
        .position(|&b| b == b'\r' || b == b'\n' || b == b' ')
        .unwrap_or(head.len().saturating_sub(5).min(8));
    meta.version = String::from_utf8_lossy(&head[5..5 + ver_end]).trim().to_string();

    scan_chunk(&head, &mut meta);
    let mut page_hits = count_page_objs(&head);

    if size as usize > head.len() {
        let tail_off = size.saturating_sub(TAIL_SCAN_BYTES as u64).max(head.len() as u64);
        let tail = reader::read_range(handle, size, tail_off, TAIL_SCAN_BYTES)?;
        scan_chunk(&tail, &mut meta);
        page_hits += count_page_objs(&tail);
    }

    if meta.pages == 0 && page_hits > 0 {
        meta.pages = page_hits;
    }

    let mut stats = Vec::new();
    if meta.pages > 0 {
        stats.push(InspectorStat {
            label: if meta.pages == 1 { "Page".into() } else { "Pages".into() },
            value: reader::thousands(meta.pages),
        });
    }
    if !meta.version.is_empty() {
        stats.push(InspectorStat {
            label: "PDF version".into(),
            value: meta.version.clone(),
        });
    }
    if meta.page_w > 0.0 && meta.page_h > 0.0 {
        stats.push(InspectorStat {
            label: "Page size".into(),
            value: reader::page_size_name(meta.page_w, meta.page_h),
        });
    }

    let mut about_rows = vec![InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    }];
    if meta.pages > 0 {
        about_rows.push(InspectorRow {
            label: if meta.pages == 1 { "Page".into() } else { "Pages".into() },
            value: reader::thousands(meta.pages),
            tone: String::new(),
        });
    }
    if !meta.version.is_empty() {
        about_rows.push(InspectorRow {
            label: "Version".into(),
            value: format!("PDF {}", meta.version),
            tone: String::new(),
        });
    }
    if meta.page_w > 0.0 && meta.page_h > 0.0 {
        about_rows.push(InspectorRow {
            label: "Page size".into(),
            value: reader::page_size_name(meta.page_w, meta.page_h),
            tone: String::new(),
        });
    }
    if !meta.created.is_empty() {
        about_rows.push(InspectorRow {
            label: "Created".into(),
            value: meta.created.clone(),
            tone: String::new(),
        });
    }
    let made_with = if !meta.creator.is_empty() {
        &meta.creator
    } else {
        &meta.producer
    };
    if !made_with.is_empty() {
        about_rows.push(InspectorRow {
            label: "Made with".into(),
            value: made_with.clone(),
            tone: String::new(),
        });
    }
    if meta.encrypted {
        about_rows.push(InspectorRow {
            label: "Protection".into(),
            value: "Encrypted".into(),
            tone: "warn".into(),
        });
    }

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: if meta.obj_streams && meta.pages == 0 {
            "Uses compressed PDF object streams; open for full page count.".into()
        } else {
            String::new()
        },
        rows: about_rows,
        actions: Vec::new(),
    }];

    if meta.encrypted {
        cards.push(InspectorCard {
            title: "Protected document".into(),
            icon: "lock".into(),
            tone: "warn".into(),
            body: "This PDF has an encryption dictionary; some metadata may be locked.".into(),
            rows: Vec::new(),
            actions: Vec::new(),
        });
    }

    let mut prop_rows = Vec::new();
    for (label, val) in [
        ("Title", &meta.title),
        ("Author", &meta.author),
        ("Subject", &meta.subject),
        ("Keywords", &meta.keywords),
    ] {
        if !val.is_empty() {
            prop_rows.push(InspectorRow {
                label: label.into(),
                value: val.clone(),
                tone: String::new(),
            });
        }
    }
    if !prop_rows.is_empty() {
        cards.push(InspectorCard {
            title: "Properties".into(),
            icon: "description".into(),
            tone: String::new(),
            body: String::new(),
            rows: prop_rows,
            actions: Vec::new(),
        });
    }

    let mut sub_parts = Vec::new();
    if !meta.version.is_empty() {
        sub_parts.push(format!("PDF {}", meta.version));
    }
    if meta.pages > 0 {
        sub_parts.push(format!(
            "{} {}",
            reader::thousands(meta.pages),
            if meta.pages == 1 { "page" } else { "pages" }
        ));
    }
    if meta.encrypted {
        sub_parts.push("Encrypted".into());
    }

    Ok(InspectorDoc {
        format: "PDF document".into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
