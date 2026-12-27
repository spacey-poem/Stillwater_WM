//! Pure-Rust Office / ODF inspector (.docx, .xlsx, .pptx, .odt, .ods, .odp).
//! Reads ZIP central directory entries directly over `handle-read` and extracts metadata XML.
use std::io::Read;

use flate2::read::DeflateDecoder;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const EOCD_SIG: u32 = 0x0605_4b50;
const CD_SIG: u32 = 0x0201_4b50;
const LFH_SIG: u32 = 0x0403_4b50;
const MAX_XML_BYTES: usize = 2 * 1024 * 1024;
const MAX_CD_TAIL: usize = 128 * 1024;

fn u16_le(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([b[off], b[off + 1]])
}

fn u32_le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

struct ZipEntry {
    name: String,
    method: u16,
    comp_size: u64,
    uncomp_size: u64,
    local_offset: u64,
}

fn read_zip_entries(handle: u32, size: u64) -> Result<Vec<ZipEntry>, String> {
    if size < 22 {
        return Err("fallback:file too small for zip".into());
    }
    let tail_len = (size as usize).min(MAX_CD_TAIL);
    let tail_off = size - tail_len as u64;
    let tail = reader::read_range(handle, size, tail_off, tail_len)?;

    let mut eocd = None;
    let mut i = tail.len().saturating_sub(22);
    loop {
        if u32_le(&tail, i) == EOCD_SIG {
            eocd = Some(i);
            break;
        }
        if i == 0 {
            break;
        }
        i -= 1;
    }
    let eocd_pos = eocd.ok_or_else(|| "fallback:not a zip document".to_string())?;
    let cd_size = u32_le(&tail, eocd_pos + 12) as u64;
    let cd_off = u32_le(&tail, eocd_pos + 16) as u64;
    if cd_off == u32::MAX as u64 || cd_size > 16 * 1024 * 1024 {
        return Err("fallback:zip64 or oversized directory".into());
    }

    let cd = if cd_off >= tail_off && cd_off + cd_size <= size {
        let s = (cd_off - tail_off) as usize;
        let e = s + cd_size as usize;
        tail[s..e].to_vec()
    } else {
        reader::read_range(handle, size, cd_off, cd_size as usize)?
    };

    let mut entries = Vec::new();
    let mut pos = 0usize;
    while pos + 46 <= cd.len() {
        if u32_le(&cd, pos) != CD_SIG {
            break;
        }
        let method = u16_le(&cd, pos + 10);
        let comp_size = u32_le(&cd, pos + 20) as u64;
        let uncomp_size = u32_le(&cd, pos + 24) as u64;
        let name_len = u16_le(&cd, pos + 28) as usize;
        let extra_len = u16_le(&cd, pos + 30) as usize;
        let comment_len = u16_le(&cd, pos + 32) as usize;
        let local_offset = u32_le(&cd, pos + 42) as u64;
        let name_end = pos + 46 + name_len;
        if name_end > cd.len() {
            break;
        }
        let name = String::from_utf8_lossy(&cd[pos + 46..name_end]).to_string();
        entries.push(ZipEntry {
            name,
            method,
            comp_size,
            uncomp_size,
            local_offset,
        });
        pos = name_end + extra_len + comment_len;
    }
    Ok(entries)
}

fn read_zip_entry(handle: u32, size: u64, entry: &ZipEntry) -> Option<String> {
    if entry.uncomp_size > MAX_XML_BYTES as u64 || entry.comp_size > MAX_XML_BYTES as u64 {
        return None;
    }
    let lfh = reader::read_range(handle, size, entry.local_offset, 30).ok()?;
    if lfh.len() < 30 || u32_le(&lfh, 0) != LFH_SIG {
        return None;
    }
    let name_len = u16_le(&lfh, 26) as u64;
    let extra_len = u16_le(&lfh, 28) as u64;
    let data_off = entry.local_offset + 30 + name_len + extra_len;
    let comp = reader::read_range(handle, size, data_off, entry.comp_size as usize).ok()?;
    let raw = match entry.method {
        0 => comp,
        8 => {
            let mut out = Vec::with_capacity((entry.uncomp_size as usize).min(MAX_XML_BYTES));
            let mut dec = DeflateDecoder::new(&comp[..]).take(MAX_XML_BYTES as u64);
            dec.read_to_end(&mut out).ok()?;
            out
        }
        _ => return None,
    };
    Some(String::from_utf8_lossy(&raw).into_owned())
}

fn unescape_xml(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut i = 0;
    let bytes = s.as_bytes();
    while i < bytes.len() {
        if bytes[i] != b'&' {
            let ch = s[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
            continue;
        }
        let Some(semi_rel) = s[i..].find(';') else {
            out.push('&');
            i += 1;
            continue;
        };
        if semi_rel > 12 {
            out.push('&');
            i += 1;
            continue;
        }
        let ent = &s[i + 1..i + semi_rel];
        let mapped = match ent {
            "amp" => Some('&'),
            "lt" => Some('<'),
            "gt" => Some('>'),
            "quot" => Some('"'),
            "apos" => Some('\''),
            _ if ent.starts_with("#x") => u32::from_str_radix(&ent[2..], 16).ok().and_then(char::from_u32),
            _ if ent.starts_with('#') => ent[1..].parse::<u32>().ok().and_then(char::from_u32),
            _ => None,
        };
        if let Some(ch) = mapped {
            out.push(ch);
            i += semi_rel + 1;
        } else {
            out.push('&');
            i += 1;
        }
    }
    out
}

fn element_text(xml: &str, tag: &str) -> String {
    let open = format!("<{tag}");
    let close = format!("</{tag}>");
    let mut pos = 0;
    while let Some(rel) = xml[pos..].find(&open) {
        let start = pos + rel;
        let after = start + open.len();
        let next_b = xml.as_bytes().get(after).copied();
        if !matches!(next_b, Some(b'>' | b' ' | b'\t' | b'\r' | b'\n' | b'/')) {
            pos = after;
            continue;
        }
        let Some(gt_rel) = xml[after..].find('>') else {
            break;
        };
        let gt = after + gt_rel;
        if gt > 0 && xml.as_bytes()[gt - 1] == b'/' {
            return String::new();
        }
        let body_start = gt + 1;
        let Some(end_rel) = xml[body_start..].find(&close) else {
            break;
        };
        return unescape_xml(&xml[body_start..body_start + end_rel]).trim().to_string();
    }
    String::new()
}

fn element_texts(xml: &str, tag: &str) -> Vec<String> {
    let open = format!("<{tag}");
    let close = format!("</{tag}>");
    let mut out = Vec::new();
    let mut pos = 0;
    while let Some(rel) = xml[pos..].find(&open) {
        let start = pos + rel;
        let after = start + open.len();
        let next_b = xml.as_bytes().get(after).copied();
        if !matches!(next_b, Some(b'>' | b' ' | b'\t' | b'\r' | b'\n')) {
            pos = after;
            continue;
        }
        let Some(gt_rel) = xml[after..].find('>') else {
            break;
        };
        let body_start = after + gt_rel + 1;
        let Some(end_rel) = xml[body_start..].find(&close) else {
            break;
        };
        let val = unescape_xml(&xml[body_start..body_start + end_rel]).trim().to_string();
        if !val.is_empty() {
            out.push(val);
        }
        pos = body_start + end_rel + close.len();
    }
    out
}

fn attr_value(xml: &str, tag: &str, attr: &str) -> String {
    let open = format!("<{tag}");
    let Some(rel) = xml.find(&open) else {
        return String::new();
    };
    let rest = &xml[rel + open.len()..];
    let Some(gt) = rest.find('>') else {
        return String::new();
    };
    let attrs = &rest[..gt];
    let pat = format!("{attr}=\"");
    if let Some(a_rel) = attrs.find(&pat) {
        let v = &attrs[a_rel + pat.len()..];
        if let Some(end) = v.find('"') {
            return unescape_xml(&v[..end]).trim().to_string();
        }
    }
    String::new()
}

pub fn inspect(handle: u32, size: u64, name: &str) -> Result<InspectorDoc, String> {
    let ext = reader::ext_lower(name);
    let (format, noun) = match ext.as_str() {
        "docx" => ("Word document", "pages"),
        "xlsx" => ("Excel spreadsheet", "sheets"),
        "pptx" => ("PowerPoint presentation", "slides"),
        "odt" => ("Text document (ODF)", "pages"),
        "ods" => ("Spreadsheet (ODF)", "sheets"),
        "odp" => ("Presentation (ODF)", "slides"),
        _ => return Err("fallback:unsupported office format".into()),
    };

    let entries = read_zip_entries(handle, size)?;
    let find_entry = |target: &str| entries.iter().find(|e| e.name == target);

    let mut title = String::new();
    let mut author = String::new();
    let mut subject = String::new();
    let mut keywords = String::new();
    let mut last_saved_by = String::new();
    let mut creator = String::new();
    let mut created = String::new();
    let mut pages = 0u64;
    let mut words = 0u64;

    if matches!(ext.as_str(), "docx" | "xlsx" | "pptx") {
        if let Some(e) = find_entry("docProps/core.xml") {
            if let Some(xml) = read_zip_entry(handle, size, e) {
                title = element_text(&xml, "dc:title");
                author = element_text(&xml, "dc:creator");
                subject = element_text(&xml, "dc:subject");
                keywords = element_text(&xml, "cp:keywords");
                last_saved_by = element_text(&xml, "cp:lastModifiedBy");
                created = reader::iso_day(&element_text(&xml, "dcterms:created"));
            }
        }
        if let Some(e) = find_entry("docProps/app.xml") {
            if let Some(xml) = read_zip_entry(handle, size, e) {
                let p_tag = if ext == "pptx" { "Slides" } else { "Pages" };
                pages = element_text(&xml, p_tag).parse().unwrap_or(0);
                if ext == "docx" {
                    words = element_text(&xml, "Words").parse().unwrap_or(0);
                }
                creator = element_text(&xml, "Application");
            }
        }
        if ext == "xlsx" && pages == 0 {
            pages = entries
                .iter()
                .filter(|e| e.name.starts_with("xl/worksheets/sheet") && e.name.ends_with(".xml"))
                .count() as u64;
        }
    } else if let Some(e) = find_entry("meta.xml") {
        if let Some(xml) = read_zip_entry(handle, size, e) {
            title = element_text(&xml, "dc:title");
            author = element_text(&xml, "meta:initial-creator");
            if author.is_empty() {
                author = element_text(&xml, "dc:creator");
            }
            last_saved_by = element_text(&xml, "dc:creator");
            subject = element_text(&xml, "dc:subject");
            keywords = element_texts(&xml, "meta:keyword").join(", ");
            let p_attr = if ext == "ods" { "meta:table-count" } else { "meta:page-count" };
            pages = attr_value(&xml, "meta:document-statistic", p_attr).parse().unwrap_or(0);
            if ext == "odt" {
                words = attr_value(&xml, "meta:document-statistic", "meta:word-count")
                    .parse()
                    .unwrap_or(0);
            }
            created = reader::iso_day(&element_text(&xml, "meta:creation-date"));
            creator = element_text(&xml, "meta:generator");
            if let Some(slash) = creator.find('/') {
                creator.truncate(slash);
            }
        }
    }

    let singular = noun.strip_suffix('s').unwrap_or(noun);
    let mut stats = Vec::new();
    if pages > 0 {
        let raw_lbl = if pages == 1 { singular } else { noun };
        let cap_lbl = format!("{}{}", raw_lbl[..1].to_ascii_uppercase(), &raw_lbl[1..]);
        stats.push(InspectorStat {
            label: cap_lbl,
            value: reader::thousands(pages),
        });
    }
    if words > 0 {
        stats.push(InspectorStat {
            label: if words == 1 { "Word".into() } else { "Words".into() },
            value: reader::thousands(words),
        });
        stats.push(InspectorStat {
            label: "To read".into(),
            value: reader::read_time(words),
        });
    }

    let mut about_rows = vec![InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    }];
    if pages > 0 {
        let lbl = if pages == 1 {
            format!("{}{}", singular[..1].to_ascii_uppercase(), &singular[1..])
        } else {
            format!("{}{}", noun[..1].to_ascii_uppercase(), &noun[1..])
        };
        about_rows.push(InspectorRow {
            label: lbl,
            value: reader::thousands(pages),
            tone: String::new(),
        });
    }
    if words > 0 {
        about_rows.push(InspectorRow {
            label: "Words".into(),
            value: reader::thousands(words),
            tone: String::new(),
        });
        about_rows.push(InspectorRow {
            label: "To read".into(),
            value: reader::read_time(words),
            tone: String::new(),
        });
    }
    if !created.is_empty() {
        about_rows.push(InspectorRow {
            label: "Created".into(),
            value: created,
            tone: String::new(),
        });
    }
    if !creator.is_empty() {
        about_rows.push(InspectorRow {
            label: "Made with".into(),
            value: creator,
            tone: String::new(),
        });
    }
    if !last_saved_by.is_empty() {
        about_rows.push(InspectorRow {
            label: "Last saved by".into(),
            value: last_saved_by,
            tone: String::new(),
        });
    }
    about_rows.push(InspectorRow {
        label: "Archive parts".into(),
        value: reader::thousands(entries.len() as u64),
        tone: String::new(),
    });

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: String::new(),
        rows: about_rows,
        actions: Vec::new(),
    }];

    let mut prop_rows = Vec::new();
    for (label, val) in [
        ("Title", &title),
        ("Author", &author),
        ("Subject", &subject),
        ("Keywords", &keywords),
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
    if pages > 0 {
        sub_parts.push(format!(
            "{} {}",
            reader::thousands(pages),
            if pages == 1 { singular } else { noun }
        ));
    }
    if words > 0 {
        sub_parts.push(format!("{} words", reader::thousands(words)));
    }

    Ok(InspectorDoc {
        format: format.into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
