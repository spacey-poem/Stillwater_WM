//! Stillwater package inspector plugin (`world files-archive`).
//! Inspects `.deb`, `.rpm`, `.flatpakref`, and `.flatpakrepo` in pure sandboxed Rust over
//! host-issued `O_RDONLY` handles, returning declarative `InspectorDoc` cards for Files.
use std::cell::RefCell;
use std::collections::BTreeMap;

mod deb;
mod flatpak;
mod reader;
mod rpm;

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

struct OpenPkg {
    name: String,
    size: u64,
    doc: InspectorDoc,
}

thread_local! {
    static OPEN: RefCell<BTreeMap<u32, OpenPkg>> = RefCell::new(BTreeMap::new());
}

struct PkgInspector;

impl PluginGuest for PkgInspector {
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

impl ArchiveGuest for PkgInspector {
    fn extensions() -> Vec<String> {
        vec![
            ".deb".into(),
            ".rpm".into(),
            ".flatpakref".into(),
            ".flatpakrepo".into(),
        ]
    }

    fn open_archive(h: u32, archive_name: String, _password: Option<String>) -> Result<ArchiveMeta, String> {
        let st = files_archive_host::handle_stat(h)?;
        let low = archive_name.to_ascii_lowercase();
        let doc = if low.ends_with(".deb") {
            deb::inspect(h, st.size)?
        } else if low.ends_with(".rpm") {
            rpm::inspect(h, st.size)?
        } else if low.ends_with(".flatpakref") || low.ends_with(".flatpakrepo") {
            flatpak::inspect(h, &archive_name, st.size)?
        } else {
            return Err("fallback:unsupported package format".into());
        };
        let meta = ArchiveMeta {
            format: doc.format.clone(),
            method: String::new(),
            file_count: 0,
            folder_count: 0,
            unpacked_bytes: st.size,
            encrypted: false,
            has_unsafe_paths: false,
            one_folder: String::new(),
        };
        OPEN.with(|m| m.borrow_mut().insert(h, OpenPkg { name: archive_name, size: st.size, doc }));
        Ok(meta)
    }

    fn close_archive(h: u32) {
        OPEN.with(|m| {
            m.borrow_mut().remove(&h);
        });
    }

    fn list_dir(_h: u32, _inner_path: String, _show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
        Err("fallback:package inspector does not browse as folder".into())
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
                .map(|p| {
                    let _ = (&p.name, p.size);
                    p.doc.clone()
                })
                .ok_or_else(|| "fallback:handle not open".into())
        })
    }
}

export!(PkgInspector);
