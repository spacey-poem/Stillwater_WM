//! Stillwater folder cards plugin (`world files-archive` over scoped `dir-list`/`dir-read` handles).
//! Returns declarative `InspectorDoc` cards for code projects (Git + build/run) and Wine/Proton prefixes.
use std::cell::RefCell;
use std::collections::BTreeMap;

mod project;
mod wine;

wit_bindgen::generate!({
    path: "../../sdk/wit",
    world: "files-archive",
    generate_all,
});

use exports::stillwater::plugin::archive_provider::{
    ArchiveEntry, ArchiveMeta, Guest as ArchiveGuest, InspectorDoc, JobResult,
};
use exports::stillwater::plugin::plugin::Guest as PluginGuest;
use stillwater::plugin::files_archive_host;
use stillwater::plugin::types::Value;

thread_local! {
    static OPEN: RefCell<BTreeMap<u32, InspectorDoc>> = RefCell::new(BTreeMap::new());
}

struct FolderCards;

impl PluginGuest for FolderCards {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {}
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> {
        Err("unknown command".into())
    }
}

impl ArchiveGuest for FolderCards {
    fn extensions() -> Vec<String> {
        Vec::new()
    }

    fn open_archive(h: u32, name: String, _password: Option<String>) -> Result<ArchiveMeta, String> {
        let top = files_archive_host::dir_list(h, "")?;
        let (kinds, mut cards) = project::inspect(h, &top);
        let (is_wine, wine_cards) = wine::inspect(h, &top);
        cards.extend(wine_cards);

        if cards.is_empty() {
            return Err("fallback:plain folder".into());
        }

        let mut tags = kinds;
        if is_wine {
            tags.push("Wine prefix".into());
        }
        let doc = InspectorDoc {
            format: if is_wine { "Wine prefix".into() } else { "Project folder".into() },
            subtitle: tags.join(" · "),
            stats: vec![],
            cards,
            actions: vec![],
        };
        let meta = ArchiveMeta {
            format: doc.format.clone(),
            method: name,
            file_count: 0,
            folder_count: 0,
            unpacked_bytes: 0,
            encrypted: false,
            has_unsafe_paths: false,
            one_folder: String::new(),
        };
        OPEN.with(|m| m.borrow_mut().insert(h, doc));
        Ok(meta)
    }

    fn close_archive(h: u32) {
        OPEN.with(|m| {
            m.borrow_mut().remove(&h);
        });
    }

    fn list_dir(_h: u32, _inner_path: String, _show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
        Err("fallback:folder cards plugin does not list archives".into())
    }

    fn peek_entry(_h: u32, _inner_path: String, _max_bytes: u32) -> Result<Vec<u8>, String> {
        Err("fallback:unsupported".into())
    }

    fn extract(_h: u32, _inner_path: String, _job: u32) -> JobResult {
        JobResult { ok: false, created: vec![], skipped: vec![], message: "fallback:unsupported".into() }
    }

    fn verify(_h: u32, _job: u32) -> JobResult {
        JobResult { ok: false, created: vec![], skipped: vec![], message: "fallback:unsupported".into() }
    }

    fn inspect(h: u32) -> Result<InspectorDoc, String> {
        OPEN.with(|m| {
            m.borrow()
                .get(&h)
                .cloned()
                .ok_or_else(|| "fallback:handle not open".into())
        })
    }
}

export!(FolderCards);
