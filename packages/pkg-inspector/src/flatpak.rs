//! Pure-Rust Flatpak `.flatpakref` / `.flatpakrepo` keyfile inspector.
use std::collections::BTreeMap;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

pub fn inspect(handle: u32, name: &str, size: u64) -> Result<InspectorDoc, String> {
    if size > 512 * 1024 {
        return Err("fallback:Flatpak descriptor too large".into());
    }
    let bytes = reader::read_range(handle, size, 0, size as usize)?;
    let text = String::from_utf8_lossy(&bytes);

    let mut kv = BTreeMap::new();
    for line in text.lines() {
        let l = line.trim();
        if l.is_empty() || l.starts_with('#') || l.starts_with('[') {
            continue;
        }
        if let Some((k, v)) = l.split_once('=') {
            kv.insert(k.trim().to_string(), v.trim().to_string());
        }
    }

    let is_repo = name.to_ascii_lowercase().ends_with(".flatpakrepo");
    let title = kv.get("Title").or_else(|| kv.get("Name")).cloned().unwrap_or_else(|| name.to_string());
    let url = kv.get("Url").cloned().unwrap_or_else(|| "—".into());
    let branch = kv.get("Branch").cloned().unwrap_or_else(|| "—".into());
    let has_gpg = kv.get("GPGKey").map(|s| !s.is_empty()).unwrap_or(false);

    let stats = vec![
        InspectorStat { label: "Kind".into(), value: if is_repo { "Repository".into() } else { "App ref".into() } },
        InspectorStat { label: "Branch".into(), value: branch },
        InspectorStat { label: "GPG key".into(), value: if has_gpg { "Included".into() } else { "None".into() } },
    ];

    let mut rows = vec![
        InspectorRow { label: "Title".into(), value: title.clone(), tone: "normal".into() },
        InspectorRow { label: "URL".into(), value: url, tone: "normal".into() },
    ];
    for key in ["Name", "Runtime", "SuggestRemoteName", "Homepage", "Description"] {
        if let Some(v) = kv.get(key) {
            rows.push(InspectorRow { label: key.into(), value: v.clone(), tone: "normal".into() });
        }
    }
    rows.push(InspectorRow {
        label: "Signing key".into(),
        value: if has_gpg { "Embedded GPG key".into() } else { "Not embedded".into() },
        tone: if has_gpg { "ok".into() } else { "warn".into() },
    });

    Ok(InspectorDoc {
        format: if is_repo { "Flatpak repository".into() } else { "Flatpak reference".into() },
        subtitle: title,
        stats,
        cards: vec![InspectorCard {
            title: "About".into(),
            icon: "package_2".into(),
            tone: "normal".into(),
            body: kv.get("Comment").cloned().unwrap_or_default(),
            rows,
            actions: vec![],
        }],
        actions: vec![InspectorAction {
            id: "native-page".into(),
            label: if is_repo { "Open full page & add".into() } else { "Open full page & install".into() },
            icon: "install_desktop".into(),
            primary: true,
        }],
    })
}
