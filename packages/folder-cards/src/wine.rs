//! Pure-Rust Wine / Proton prefix card generator over host `dir-list` / `dir-read` handles.
use std::collections::BTreeSet;

use crate::exports::stillwater::plugin::archive_provider::{InspectorAction, InspectorCard, InspectorRow};
use crate::stillwater::plugin::files_archive_host::{self, DirEntry};

fn read_text(h: u32, rel: &str, max: u32) -> Option<String> {
    let bytes = files_archive_host::dir_read(h, rel, 0, max).ok()?;
    Some(String::from_utf8_lossy(&bytes).into_owned())
}

fn find_reg_value(text: &str, section: &str, key: &str) -> Option<String> {
    let mut in_sec = false;
    let sec_low = section.to_ascii_lowercase();
    let key_prefix = format!("\"{}\"=", key.to_ascii_lowercase());
    for line in text.lines() {
        let t = line.trim();
        if t.starts_with('[') {
            in_sec = t.to_ascii_lowercase().starts_with(&sec_low);
            continue;
        }
        if in_sec && t.to_ascii_lowercase().starts_with(&key_prefix) {
            let val = &t[key_prefix.len()..];
            return Some(val.trim().trim_matches('"').to_string());
        }
    }
    None
}

pub fn inspect(h: u32, top: &[DirEntry]) -> (bool, Vec<InspectorCard>) {
    let dirs: BTreeSet<&str> = top.iter().filter(|e| e.is_dir).map(|e| e.name.as_str()).collect();
    let files: BTreeSet<&str> = top.iter().filter(|e| !e.is_dir).map(|e| e.name.as_str()).collect();
    if !dirs.contains("drive_c") || !files.contains("system.reg") {
        return (false, Vec::new());
    }

    let runner = read_text(h, ".stillwater-runner", 1024).unwrap_or_default();
    let runner_trim = runner.trim();
    let proton = runner_trim.to_ascii_lowercase().contains("proton") || files.contains("version") || files.contains("config_info");
    let sys_head = read_text(h, "system.reg", 256 * 1024).unwrap_or_default();
    let arch = if sys_head.contains("#arch=win64") {
        "64-bit"
    } else if sys_head.contains("#arch=win32") {
        "32-bit"
    } else {
        "Unknown"
    };

    let user_reg = read_text(h, "user.reg", 256 * 1024).unwrap_or_default();
    let win_ver = find_reg_value(&user_reg, "[software\\\\wine]", "version")
        .or_else(|| find_reg_value(&sys_head, "[software\\\\microsoft\\\\windows nt\\\\currentversion]", "productname"))
        .unwrap_or_else(|| "Windows".into());

    let mut rows = vec![
        InspectorRow { label: "Kind".into(), value: if proton { "Proton prefix".into() } else { "Wine prefix".into() }, tone: "ok".into() },
        InspectorRow { label: "Architecture".into(), value: arch.into(), tone: "normal".into() },
        InspectorRow { label: "Windows".into(), value: win_ver, tone: "normal".into() },
    ];
    if !runner_trim.is_empty() {
        let base = runner_trim.rsplit('/').next().unwrap_or(runner_trim);
        rows.push(InspectorRow { label: "Runner".into(), value: base.into(), tone: "normal".into() });
    }

    // Scan top-level folders in drive_c/Program Files for installed apps (lightweight, bounded).
    let mut apps = Vec::new();
    for pf in ["drive_c/Program Files", "drive_c/Program Files (x86)"] {
        if let Ok(entries) = files_archive_host::dir_list(h, pf) {
            for e in entries {
                if !e.is_dir { continue; }
                let low = e.name.to_ascii_lowercase();
                if matches!(low.as_str(), "common files" | "internet explorer" | "windows media player" | "windows nt") {
                    continue;
                }
                apps.push(e.name);
                if apps.len() >= 12 { break; }
            }
        }
        if apps.len() >= 12 { break; }
    }

    let mut body = String::new();
    if !apps.is_empty() {
        body = format!("Installed: {}", apps.join(", "));
    }

    let card = InspectorCard {
        title: if proton { "Proton prefix".into() } else { "Wine prefix".into() },
        icon: "window".into(),
        tone: "normal".into(),
        body,
        rows,
        actions: vec![
            InspectorAction { id: "run:WINEPREFIX=\"$PWD\" winecfg".into(), label: "winecfg".into(), icon: "settings".into(), primary: true },
            InspectorAction { id: "run:WINEPREFIX=\"$PWD\" regedit".into(), label: "regedit".into(), icon: "tune".into(), primary: false },
            InspectorAction { id: "run:WINEPREFIX=\"$PWD\" wineserver -k".into(), label: "Stop Wine".into(), icon: "stop".into(), primary: false },
        ],
    };

    (true, vec![card])
}
