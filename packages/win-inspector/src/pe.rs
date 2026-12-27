//! Pure-Rust PE32 / PE32+ inspector (architecture, subsystem, .NET CLR, Authenticode presence,
//! section table, installer hints, and RT_VERSION / VS_VERSION_INFO string extraction).
use std::collections::BTreeMap;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

fn u16le(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

struct Section {
    name: String,
    vaddr: u32,
    vsize: u32,
    raw_ptr: u32,
    raw_size: u32,
}

fn rva_to_off(sections: &[Section], rva: u32) -> Option<u64> {
    for s in sections {
        let span = s.vsize.max(s.raw_size);
        if rva >= s.vaddr && rva < s.vaddr.saturating_add(span) {
            let delta = rva - s.vaddr;
            if delta < s.raw_size {
                return Some(s.raw_ptr as u64 + delta as u64);
            }
        }
    }
    None
}

fn read_utf16le(b: &[u8], off: usize, end: usize) -> String {
    let mut chars = Vec::new();
    let mut i = off;
    while i + 2 <= end && i + 2 <= b.len() {
        let ch = u16le(b, i);
        if ch == 0 {
            break;
        }
        chars.push(ch);
        i += 2;
    }
    String::from_utf16_lossy(&chars)
}

fn parse_version_strings(buf: &[u8], out: &mut BTreeMap<String, String>, fixed_ver: &mut String) {
    // Locate VS_FIXEDFILEINFO signature 0xFEEF04BD for numeric file version.
    for i in (0..buf.len().saturating_sub(24)).step_by(4) {
        if u32le(buf, i) == 0xfeef_04bd {
            let ms = u32le(buf, i + 8);
            let ls = u32le(buf, i + 12);
            *fixed_ver = format!("{}.{}.{}.{}", ms >> 16, ms & 0xffff, ls >> 16, ls & 0xffff);
            break;
        }
    }
    // Extract well-known UTF-16LE string table keys safely.
    for key in [
        "ProductName",
        "CompanyName",
        "FileDescription",
        "FileVersion",
        "ProductVersion",
        "OriginalFilename",
        "LegalCopyright",
    ] {
        let mut pat = Vec::with_capacity(key.len() * 2 + 2);
        for c in key.bytes() {
            pat.push(c);
            pat.push(0);
        }
        pat.push(0);
        pat.push(0);
        if let Some(pos) = buf.windows(pat.len()).position(|w| w == pat.as_slice()) {
            let mut voff = pos + pat.len();
            // Align to 4-byte boundary.
            voff = (voff + 3) & !3;
            if voff + 2 <= buf.len() {
                let val = read_utf16le(buf, voff, (voff + 512).min(buf.len())).trim().to_string();
                if !val.is_empty() && !val.chars().any(|c| c.is_control()) {
                    out.insert(key.to_string(), val);
                }
            }
        }
    }
}

fn extract_rt_version(handle: u32, size: u64, sections: &[Section], rsrc_rva: u32, strings: &mut BTreeMap<String, String>, fixed_ver: &mut String) {
    let Some(rsrc_off) = rva_to_off(sections, rsrc_rva) else { return };
    // Resource root directory: find type ID 16 (RT_VERSION).
    let Ok(root) = reader::read_range(handle, size, rsrc_off, 16) else { return };
    if root.len() < 16 { return; }
    let named = u16le(&root, 12) as usize;
    let ided = u16le(&root, 14) as usize;
    let count = (named + ided).min(64);
    let Ok(entries) = reader::read_range(handle, size, rsrc_off + 16, count * 8) else { return };

    let find_child = |dir_off: u64, want_id: Option<u32>| -> Option<u32> {
        let h = reader::read_range(handle, size, dir_off, 16).ok()?;
        if h.len() < 16 { return None; }
        let n = (u16le(&h, 12) as usize + u16le(&h, 14) as usize).min(64);
        let ents = reader::read_range(handle, size, dir_off + 16, n * 8).ok()?;
        for i in 0..n {
            if i * 8 + 8 > ents.len() { break; }
            let id = u32le(&ents, i * 8);
            let sub = u32le(&ents, i * 8 + 4);
            if want_id.map_or(true, |w| id == w) {
                return Some(sub);
            }
        }
        None
    };

    let mut ver_sub = None;
    for i in named..(named + ided) {
        if i * 8 + 8 > entries.len() { break; }
        if u32le(&entries, i * 8) == 16 {
            ver_sub = Some(u32le(&entries, i * 8 + 4));
            break;
        }
    }
    let Some(s1) = ver_sub else { return };
    if (s1 & 0x8000_0000) == 0 { return; }
    let Some(s2) = find_child(rsrc_off + (s1 & 0x7fff_ffff) as u64, None) else { return };
    if (s2 & 0x8000_0000) == 0 { return; }
    let Some(data_ent_off) = find_child(rsrc_off + (s2 & 0x7fff_ffff) as u64, None) else { return };
    if (data_ent_off & 0x8000_0000) != 0 { return; }
    let Ok(de) = reader::read_range(handle, size, rsrc_off + data_ent_off as u64, 16) else { return };
    if de.len() < 8 { return; }
    let data_rva = u32le(&de, 0);
    let data_len = (u32le(&de, 4) as usize).min(64 * 1024);
    let Some(data_off) = rva_to_off(sections, data_rva) else { return };
    let Ok(ver_bytes) = reader::read_range(handle, size, data_off, data_len) else { return };
    parse_version_strings(&ver_bytes, strings, fixed_ver);
}

fn detect_installer(strings: &BTreeMap<String, String>, sections: &[Section], tail: &[u8]) -> &'static str {
    let joined: String = strings.values().map(|s| s.to_ascii_lowercase()).collect::<Vec<_>>().join(" ");
    if joined.contains("inno setup") { return "Inno Setup"; }
    if joined.contains("nullsoft") || joined.contains("nsis") { return "NSIS"; }
    if joined.contains("installshield") { return "InstallShield"; }
    if joined.contains("wix") || sections.iter().any(|s| s.name.contains("wixburn")) { return "WiX (Burn)"; }
    if joined.contains("squirrel") { return "Squirrel"; }
    if sections.iter().any(|s| s.name.starts_with(".ndata")) { return "NSIS"; }
    if tail.windows(6).any(|w| w == b"7z\xbc\xaf\x27\x1c") { return "7-Zip SFX"; }
    if tail.windows(8).any(|w| w == b"Inno Set") { return "Inno Setup"; }
    ""
}

pub fn inspect(handle: u32, name: &str, size: u64) -> Result<InspectorDoc, String> {
    if size < 64 {
        return Err("fallback:file too small for PE header".into());
    }
    let dos = reader::read_range(handle, size, 0, 64)?;
    if dos.len() < 64 || &dos[0..2] != b"MZ" {
        return Err("fallback:not a valid Windows executable".into());
    }
    let pe_off = u32le(&dos, 0x3c) as u64;
    if pe_off + 24 > size {
        return Err("fallback:invalid PE header offset".into());
    }
    let coff = reader::read_range(handle, size, pe_off, 24)?;
    if coff.len() < 24 || &coff[0..4] != b"PE\0\0" {
        return Err("fallback:missing PE signature".into());
    }

    let machine_id = u16le(&coff, 4);
    let machine = match machine_id {
        0x8664 => "x86-64",
        0x014c => "x86 (32-bit)",
        0xaa64 => "ARM64",
        0x01c4 => "ARM",
        _ => "Unknown",
    };
    let nsec = (u16le(&coff, 6) as usize).min(96);
    let timestamp = u32le(&coff, 8) as i64;
    let opt_size = u16le(&coff, 20) as usize;
    let chars = u16le(&coff, 22);
    let is_dll = (chars & 0x2000) != 0;

    let opt = reader::read_range(handle, size, pe_off + 24, opt_size.min(256))?;
    let mut console = false;
    let mut signed = false;
    let mut dotnet = false;
    let mut rsrc_rva = 0u32;

    if opt.len() >= 92 {
        let magic = u16le(&opt, 0);
        let subsystem = u16le(&opt, 68);
        console = subsystem == 3;
        let dd_off = if magic == 0x20b { 112 } else if magic == 0x10b { 96 } else { 0 };
        if dd_off > 0 && opt.len() >= dd_off + 24 {
            rsrc_rva = u32le(&opt, dd_off + 2 * 8);
        }
        if dd_off > 0 && opt.len() >= dd_off + 5 * 8 {
            signed = u32le(&opt, dd_off + 4 * 8 + 4) > 0; // IMAGE_DIRECTORY_ENTRY_SECURITY
        }
        if dd_off > 0 && opt.len() >= dd_off + 15 * 8 {
            dotnet = u32le(&opt, dd_off + 14 * 8 + 4) > 0; // IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR
        }
    }

    // Parse section table.
    let sec_off = pe_off + 24 + opt_size as u64;
    let sec_bytes = reader::read_range(handle, size, sec_off, nsec * 40).unwrap_or_default();
    let mut sections = Vec::with_capacity(nsec);
    for i in 0..nsec {
        let o = i * 40;
        if o + 40 > sec_bytes.len() { break; }
        let raw_name = &sec_bytes[o..o + 8];
        let sname = String::from_utf8_lossy(&raw_name[..raw_name.iter().position(|&c| c == 0).unwrap_or(8)]).into_owned();
        sections.push(Section {
            name: sname,
            vsize: u32le(&sec_bytes, o + 8),
            vaddr: u32le(&sec_bytes, o + 12),
            raw_size: u32le(&sec_bytes, o + 16),
            raw_ptr: u32le(&sec_bytes, o + 20),
        });
    }

    let mut strings = BTreeMap::new();
    let mut fixed_ver = String::new();
    if rsrc_rva > 0 {
        extract_rt_version(handle, size, &sections, rsrc_rva, &mut strings, &mut fixed_ver);
    }

    // Quick overlay/tail scan (bounded to 128 KiB from end) for installer hints.
    let tail_len = size.min(128 * 1024) as usize;
    let tail = reader::read_range(handle, size, size - tail_len as u64, tail_len).unwrap_or_default();
    let installer = detect_installer(&strings, &sections, &tail);

    let product = strings.get("ProductName").or_else(|| strings.get("FileDescription")).cloned().unwrap_or_else(|| name.to_string());
    let version = strings.get("ProductVersion").or_else(|| strings.get("FileVersion")).cloned().unwrap_or_else(|| fixed_ver.clone());
    let kind_str = if is_dll { "DLL" } else if console { "Console" } else { "GUI" };
    let runtime_str = if dotnet { ".NET" } else { "Native" };

    let stats = vec![
        InspectorStat { label: "Arch".into(), value: machine.into() },
        InspectorStat { label: "Kind".into(), value: kind_str.into() },
        InspectorStat { label: "Runtime".into(), value: runtime_str.into() },
        InspectorStat { label: "Signature".into(), value: if signed { "Present".into() } else { "Unsigned".into() } },
    ];

    let mut cards = Vec::new();
    if !installer.is_empty() {
        cards.push(InspectorCard {
            title: format!("{installer} installer"),
            icon: "install_desktop".into(),
            tone: "ok".into(),
            body: "Detected installer packaging. Use Wine or Proton to run it in a prefix.".into(),
            rows: vec![],
            actions: vec![],
        });
    }
    if !signed {
        cards.push(InspectorCard {
            title: "Unsigned executable".into(),
            icon: "warning".into(),
            tone: "warn".into(),
            body: "No Authenticode signature table was found in this PE header.".into(),
            rows: vec![],
            actions: vec![],
        });
    }

    let mut about_rows = vec![
        InspectorRow { label: "Product".into(), value: product, tone: "normal".into() },
        InspectorRow { label: "Architecture".into(), value: machine.into(), tone: "normal".into() },
        InspectorRow { label: "Subsystem".into(), value: kind_str.into(), tone: "normal".into() },
        InspectorRow { label: "File size".into(), value: reader::human_size(size), tone: "normal".into() },
    ];
    if !version.is_empty() {
        about_rows.push(InspectorRow { label: "Version".into(), value: version, tone: "normal".into() });
    }
    if let Some(c) = strings.get("CompanyName") {
        about_rows.push(InspectorRow { label: "Company".into(), value: c.clone(), tone: "normal".into() });
    }
    if let Some(orig) = strings.get("OriginalFilename") {
        about_rows.push(InspectorRow { label: "Original name".into(), value: orig.clone(), tone: "normal".into() });
    }
    // Only show believable PE link timestamps (1995..2035).
    if timestamp > 788_918_400 && timestamp < 2_051_222_400 {
        about_rows.push(InspectorRow { label: "Built".into(), value: reader::format_unix_date(timestamp), tone: "normal".into() });
    }
    cards.push(InspectorCard {
        title: "About this program".into(),
        icon: "window".into(),
        tone: "normal".into(),
        body: strings.get("FileDescription").cloned().unwrap_or_default(),
        rows: about_rows,
        actions: vec![],
    });

    if !sections.is_empty() {
        let srows: Vec<InspectorRow> = sections
            .iter()
            .take(8)
            .map(|s| InspectorRow {
                label: if s.name.is_empty() { "(unnamed)".into() } else { s.name.clone() },
                value: reader::human_size(s.vsize as u64),
                tone: "normal".into(),
            })
            .collect();
        cards.push(InspectorCard {
            title: "PE sections".into(),
            icon: "memory".into(),
            tone: "normal".into(),
            body: if sections.len() > 8 { format!("Showing 8 of {} sections", sections.len()) } else { String::new() },
            rows: srows,
            actions: vec![],
        });
    }

    let subtitle = if !installer.is_empty() {
        format!("{machine} · {installer}")
    } else {
        format!("{machine} · {kind_str} · {runtime_str}")
    };

    Ok(InspectorDoc {
        format: if is_dll { "Windows library (DLL)".into() } else { "Windows program (PE)".into() },
        subtitle,
        stats,
        cards,
        actions: vec![InspectorAction {
            id: "native-page".into(),
            label: "Open full page & run".into(),
            icon: "play_arrow".into(),
            primary: true,
        }],
    })
}
