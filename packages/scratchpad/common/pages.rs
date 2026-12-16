//! The scratchpad's pages in the plugin's own storage (sdk/wit/host.wit `storage`), shared by its
//! app (app.wasm, the only writer) and its shell part (shell.wasm, which reads them for the
//! command palette). Both are compiled with this file (`#[path]`).
//!
//!   "index"      "v1\n<current page id>\n<id>\n<id>\n..."   the pages, in order
//!   "page/<id>"  the page's text, UTF-8
//!
//! The interface layer carries the old built-in scratchpad's pages over in this form, once
//! (plugin/stillwater/glue/ext_glue.cpp, scratchpadMigrate).

#![allow(dead_code)] // each part uses its half (the app writes, the palette reads)

use crate::stillwater::plugin::storage;

pub struct Index {
    pub ids: Vec<String>,
    pub current: String,
}

pub fn valid_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 200 && !id.contains('\n') && !id.contains('\0')
}

pub fn load_index() -> Index {
    let raw = storage::get("index").map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default();
    let mut lines = raw.lines();
    let mut ix = Index { ids: Vec::new(), current: String::new() };
    if lines.next() == Some("v1") {
        ix.current = lines.next().unwrap_or("").to_string();
        for l in lines {
            if valid_id(l) && !ix.ids.iter().any(|i| i == l) {
                ix.ids.push(l.to_string());
            }
        }
    }
    ix
}

pub fn save_index(ix: &Index) -> Result<(), String> {
    let mut s = String::from("v1\n");
    s.push_str(&ix.current);
    s.push('\n');
    for id in &ix.ids {
        s.push_str(id);
        s.push('\n');
    }
    storage::set("index", s.as_bytes())
}

pub fn read(id: &str) -> String {
    storage::get(&format!("page/{id}")).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default()
}

pub fn write(id: &str, text: &str) -> Result<(), String> {
    storage::set(&format!("page/{id}"), text.as_bytes())
}

pub fn remove(id: &str) {
    storage::remove(&format!("page/{id}"));
}

/// A page's title: its first line that isn't blank, whitespace runs as one space, at most `max`
/// characters (an ellipsis for the rest).
pub fn title(text: &str, max: usize) -> String {
    let line = text.lines().map(str::trim).find(|l| !l.is_empty()).unwrap_or("");
    clip(&simplified(line), max)
}

/// The whole text on one line, at most `max` characters.
pub fn summary(text: &str, max: usize) -> String {
    clip(&simplified(text), max)
}

fn simplified(s: &str) -> String {
    s.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn clip(s: &str, max: usize) -> String {
    if s.chars().count() <= max {
        return s.to_string();
    }
    let mut out: String = s.chars().take(max.saturating_sub(1)).collect();
    out.push('…');
    out
}
