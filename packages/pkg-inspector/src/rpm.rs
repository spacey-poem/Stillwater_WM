//! Pure-Rust RPM header inspector (reads binary lead + immutable header index directly, no `rpm` CLI).
use std::collections::BTreeMap;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const RPM_MAGIC: [u8; 4] = [0xed, 0xab, 0xee, 0xdb];
const HDR_MAGIC: [u8; 4] = [0x8e, 0xad, 0xe8, 0x01];

const TAG_NAME: u32 = 1000;
const TAG_VERSION: u32 = 1001;
const TAG_RELEASE: u32 = 1002;
const TAG_SUMMARY: u32 = 1004;
const TAG_DESCRIPTION: u32 = 1005;
const TAG_SIZE: u32 = 1009;
const TAG_VENDOR: u32 = 1011;
const TAG_LICENSE: u32 = 1014;
const TAG_GROUP: u32 = 1016;
const TAG_URL: u32 = 1020;
const TAG_ARCH: u32 = 1022;
const TAG_PREIN: u32 = 1023;
const TAG_POSTIN: u32 = 1024;
const TAG_PREUN: u32 = 1025;
const TAG_POSTUN: u32 = 1026;
const TAG_SOURCERPM: u32 = 1044;
const TAG_BASENAMES: u32 = 1117;

fn be16(b: &[u8], o: usize) -> u16 {
    u16::from_be_bytes([b[o], b[o + 1]])
}
fn be32(b: &[u8], o: usize) -> u32 {
    u32::from_be_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

fn cstr(store: &[u8], off: usize) -> String {
    if off >= store.len() {
        return String::new();
    }
    let end = store[off..].iter().position(|&c| c == 0).map(|i| off + i).unwrap_or(store.len());
    String::from_utf8_lossy(&store[off..end]).into_owned()
}

pub fn inspect(handle: u32, size: u64) -> Result<InspectorDoc, String> {
    if size < 96 + 16 {
        return Err("fallback:RPM too small".into());
    }
    let lead = reader::read_range(handle, size, 0, 96)?;
    if lead.len() < 96 || lead[0..4] != RPM_MAGIC {
        return Err("fallback:not a valid RPM file".into());
    }
    let sig_type = be16(&lead, 78);
    if sig_type != 5 {
        return Err("fallback:unsupported RPM header format".into());
    }

    // Skip signature header (aligned to 8-byte boundary).
    let sig_hdr = reader::read_range(handle, size, 96, 16)?;
    if sig_hdr.len() < 16 || sig_hdr[0..4] != HDR_MAGIC {
        return Err("fallback:missing RPM signature header".into());
    }
    let sig_nindex = be32(&sig_hdr, 8) as u64;
    let sig_hsize = be32(&sig_hdr, 12) as u64;
    let sig_total = 16 + sig_nindex * 16 + sig_hsize;
    let main_off = 96 + ((sig_total + 7) & !7);

    // Read main header.
    let mh = reader::read_range(handle, size, main_off, 16)?;
    if mh.len() < 16 || mh[0..4] != HDR_MAGIC {
        return Err("fallback:missing RPM main header".into());
    }
    let nindex = be32(&mh, 8) as usize;
    let hsize = be32(&mh, 12) as usize;
    if nindex > 8192 || hsize > 16 * 1024 * 1024 {
        return Err("fallback:RPM header exceeds limit".into());
    }
    let body = reader::read_range(handle, size, main_off + 16, nindex * 16 + hsize)?;
    if body.len() < nindex * 16 + hsize {
        return Err("fallback:truncated RPM header".into());
    }
    let idx = &body[..nindex * 16];
    let store = &body[nindex * 16..];

    let mut strs: BTreeMap<u32, String> = BTreeMap::new();
    let mut size_bytes = 0u64;
    let mut file_count = 0u32;
    let mut scripts = Vec::new();
    let mut has_sourcerpm = false;

    for i in 0..nindex {
        let e = &idx[i * 16..(i + 1) * 16];
        let tag = be32(e, 0);
        let typ = be32(e, 4);
        let off = be32(e, 8) as usize;
        let cnt = be32(e, 12);
        match (tag, typ) {
            (TAG_SIZE, 4) if off + 4 <= store.len() => size_bytes = be32(store, off) as u64,
            (TAG_BASENAMES, _) => file_count = cnt,
            (TAG_PREIN, _) => scripts.push("Before installing"),
            (TAG_POSTIN, _) => scripts.push("After installing"),
            (TAG_PREUN, _) => scripts.push("Before removing"),
            (TAG_POSTUN, _) => scripts.push("After removing"),
            (TAG_SOURCERPM, 6) => {
                has_sourcerpm = true;
                strs.insert(tag, cstr(store, off));
            }
            (t, 6 | 9) if matches!(t, TAG_NAME | TAG_VERSION | TAG_RELEASE | TAG_SUMMARY | TAG_DESCRIPTION | TAG_VENDOR | TAG_LICENSE | TAG_GROUP | TAG_URL | TAG_ARCH) => {
                strs.insert(t, cstr(store, off));
            }
            _ => {}
        }
    }

    let name = strs.get(&TAG_NAME).cloned().unwrap_or_else(|| "Unknown".into());
    let ver = match (strs.get(&TAG_VERSION), strs.get(&TAG_RELEASE)) {
        (Some(v), Some(r)) if !r.is_empty() => format!("{v}-{r}"),
        (Some(v), _) => v.clone(),
        _ => "—".into(),
    };
    let arch = strs.get(&TAG_ARCH).cloned().unwrap_or_else(|| "—".into());
    let summary = strs.get(&TAG_SUMMARY).cloned().unwrap_or_default();
    let is_src = !has_sourcerpm;

    let stats = vec![
        InspectorStat { label: "Package".into(), value: name.clone() },
        InspectorStat { label: "Version".into(), value: ver.clone() },
        InspectorStat { label: "Arch".into(), value: arch.clone() },
        InspectorStat { label: "Installed".into(), value: reader::human_size(size_bytes) },
    ];

    let mut cards = Vec::new();
    if is_src {
        cards.push(InspectorCard {
            title: "Source RPM".into(),
            icon: "code".into(),
            tone: "warn".into(),
            body: "This is a source package (.src.rpm) for building, not installing directly.".into(),
            rows: vec![],
            actions: vec![],
        });
    }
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

    let mut rows = vec![
        InspectorRow { label: "Package".into(), value: name, tone: "normal".into() },
        InspectorRow { label: "Version".into(), value: ver, tone: "normal".into() },
        InspectorRow { label: "Architecture".into(), value: arch, tone: "normal".into() },
        InspectorRow { label: "Files".into(), value: file_count.to_string(), tone: "normal".into() },
    ];
    for (tag, label) in [(TAG_LICENSE, "License"), (TAG_VENDOR, "Vendor"), (TAG_GROUP, "Group"), (TAG_URL, "Homepage")] {
        if let Some(v) = strs.get(&tag) {
            if !v.is_empty() {
                rows.push(InspectorRow { label: label.into(), value: v.clone(), tone: "normal".into() });
            }
        }
    }
    cards.push(InspectorCard {
        title: "About this package".into(),
        icon: "package_2".into(),
        tone: "normal".into(),
        body: strs.get(&TAG_DESCRIPTION).cloned().unwrap_or_default(),
        rows,
        actions: vec![],
    });

    Ok(InspectorDoc {
        format: if is_src { "Source RPM".into() } else { "RPM package".into() },
        subtitle: summary,
        stats,
        cards,
        actions: vec![InspectorAction {
            id: "native-page".into(),
            label: "Open full page & install".into(),
            icon: "install_desktop".into(),
            primary: true,
        }],
    })
}
