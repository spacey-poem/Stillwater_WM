//! Pure-Rust Debian `.deb` inspector (POSIX `ar` + `control.tar{,.gz,.xz}`).
use std::collections::BTreeMap;
use std::io::{Cursor, Read};

use flate2::read::GzDecoder;
use lzma_rust2::XzReader;
use tar::Archive;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

struct ArMember {
    name: String,
    offset: u64,
    size: u64,
}

fn parse_ar(handle: u32, total_size: u64) -> Result<Vec<ArMember>, String> {
    let magic = reader::read_range(handle, total_size, 0, 8)?;
    if magic != b"!<arch>\n" {
        return Err("fallback:not a valid .deb archive".into());
    }
    let mut out = Vec::new();
    let mut off = 8u64;
    while off + 60 <= total_size {
        let hdr = reader::read_range(handle, total_size, off, 60)?;
        if hdr.len() < 60 || &hdr[58..60] != b"`\n" {
            break;
        }
        let raw_name = String::from_utf8_lossy(&hdr[0..16]);
        let name = raw_name.trim().trim_end_matches('/').to_string();
        let size_s = String::from_utf8_lossy(&hdr[48..58]);
        let size: u64 = size_s.trim().parse().map_err(|_| "corrupt ar member size".to_string())?;
        let data_off = off + 60;
        out.push(ArMember { name, offset: data_off, size });
        off = data_off + size + (size & 1);
    }
    Ok(out)
}

fn parse_control_fields(text: &str) -> (BTreeMap<String, String>, String) {
    let mut fields: BTreeMap<String, String> = BTreeMap::new();
    let mut desc_lines = Vec::new();
    let mut in_desc = false;
    let mut last_key = String::new();
    for line in text.lines() {
        if line.starts_with(' ') || line.starts_with('\t') {
            if in_desc {
                let t = line.trim();
                desc_lines.push(if t == "." { String::new() } else { t.to_string() });
            } else if !last_key.is_empty() {
                if let Some(v) = fields.get_mut(&last_key) {
                    v.push(' ');
                    v.push_str(line.trim());
                }
            }
            continue;
        }
        in_desc = false;
        if let Some((k, v)) = line.split_once(':') {
            let key = k.trim().to_ascii_lowercase();
            let val = v.trim().to_string();
            if key == "description" {
                fields.insert("summary".into(), val);
                in_desc = true;
            } else {
                fields.insert(key.clone(), val);
            }
            last_key = key;
        }
    }
    (fields, desc_lines.join(" ").trim().to_string())
}

fn open_tar_bytes(name: &str, bytes: Vec<u8>) -> Archive<Box<dyn Read>> {
    let cur = Cursor::new(bytes);
    let r: Box<dyn Read> = if name.ends_with(".gz") {
        Box::new(GzDecoder::new(cur))
    } else if name.ends_with(".xz") {
        Box::new(XzReader::new(cur, false))
    } else {
        Box::new(cur)
    };
    Archive::new(r)
}

pub fn inspect(handle: u32, size: u64) -> Result<InspectorDoc, String> {
    let members = parse_ar(handle, size)?;
    let ctrl_mem = members
        .iter()
        .find(|m| m.name.starts_with("control.tar"))
        .ok_or_else(|| "fallback:missing control.tar in .deb".to_string())?;
    if ctrl_mem.size > 16 * 1024 * 1024 {
        return Err("fallback:control.tar too large".into());
    }
    if ctrl_mem.name.ends_with(".zst") {
        return Err("fallback:zstd-compressed .deb control uses native page".into());
    }
    let ctrl_bytes = reader::read_range(handle, size, ctrl_mem.offset, ctrl_mem.size as usize)?;
    let mut tar = open_tar_bytes(&ctrl_mem.name, ctrl_bytes);

    let mut control_text = String::new();
    let mut scripts = Vec::new();
    for entry in tar.entries().map_err(|e| format!("fallback:control.tar: {e}"))? {
        let mut entry = entry.map_err(|e| format!("fallback:control.tar: {e}"))?;
        let path = entry.path().map_err(|e| e.to_string())?.to_string_lossy().to_string();
        let base = path.trim_start_matches("./").trim_start_matches('/');
        if base == "control" {
            entry.read_to_string(&mut control_text).map_err(|e| e.to_string())?;
        } else if matches!(base, "preinst" | "postinst" | "prerm" | "postrm") {
            let label = match base {
                "preinst" => "Before installing",
                "postinst" => "After installing",
                "prerm" => "Before removing",
                _ => "After removing",
            };
            scripts.push(label.to_string());
        }
    }

    let (fields, desc) = parse_control_fields(&control_text);
    let pkg = fields.get("package").cloned().unwrap_or_else(|| "Unknown".into());
    let ver = fields.get("version").cloned().unwrap_or_else(|| "—".into());
    let arch = fields.get("architecture").cloned().unwrap_or_else(|| "—".into());
    let installed_kb: u64 = fields.get("installed-size").and_then(|s| s.parse().ok()).unwrap_or(0);
    let summary = fields.get("summary").cloned().unwrap_or_default();

    let stats = vec![
        InspectorStat { label: "Package".into(), value: pkg.clone() },
        InspectorStat { label: "Version".into(), value: ver.clone() },
        InspectorStat { label: "Arch".into(), value: arch.clone() },
        InspectorStat {
            label: "Installed".into(),
            value: if installed_kb > 0 { reader::human_size(installed_kb * 1024) } else { "—".into() },
        },
    ];

    let mut cards = Vec::new();
    if !scripts.is_empty() {
        cards.push(InspectorCard {
            title: "Maintainer scripts".into(),
            icon: "terminal".into(),
            tone: "warn".into(),
            body: format!("Runs scripts as root: {}.", scripts.join(", ")),
            rows: vec![],
            actions: vec![],
        });
    }

    let mut about_rows = vec![
        InspectorRow { label: "Package".into(), value: pkg, tone: "normal".into() },
        InspectorRow { label: "Version".into(), value: ver, tone: "normal".into() },
        InspectorRow { label: "Architecture".into(), value: arch, tone: "normal".into() },
    ];
    if let Some(m) = fields.get("maintainer") {
        about_rows.push(InspectorRow { label: "Maintainer".into(), value: m.clone(), tone: "normal".into() });
    }
    if let Some(s) = fields.get("section") {
        about_rows.push(InspectorRow { label: "Section".into(), value: s.clone(), tone: "normal".into() });
    }
    if let Some(u) = fields.get("homepage") {
        about_rows.push(InspectorRow { label: "Homepage".into(), value: u.clone(), tone: "normal".into() });
    }
    cards.push(InspectorCard {
        title: "About this package".into(),
        icon: "package_2".into(),
        tone: "normal".into(),
        body: if !desc.is_empty() { desc } else { String::new() },
        rows: about_rows,
        actions: vec![],
    });

    if let Some(deps) = fields.get("depends") {
        let list: Vec<InspectorRow> = deps
            .split(',')
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .take(10)
            .map(|d| InspectorRow { label: d.to_string(), value: "Required".into(), tone: "normal".into() })
            .collect();
        if !list.is_empty() {
            let total = deps.split(',').filter(|s| !s.trim().is_empty()).count();
            let body = if total > 10 { format!("Showing 10 of {total} dependencies") } else { String::new() };
            cards.push(InspectorCard {
                title: "Dependencies".into(),
                icon: "account_tree".into(),
                tone: "normal".into(),
                body,
                rows: list,
                actions: vec![],
            });
        }
    }

    let actions = vec![
        InspectorAction {
            id: "native-page".into(),
            label: "Open full page & install".into(),
            icon: "install_desktop".into(),
            primary: true,
        },
    ];

    Ok(InspectorDoc {
        format: "Debian package".into(),
        subtitle: summary,
        stats,
        cards,
        actions,
    })
}
