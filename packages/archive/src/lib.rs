//! Stillwater archive browser plugin (`world files-archive`).
//! Handles `.zip`, `.cbz`, `.tar`, `.tar.gz`, `.tgz` in pure sandboxed Rust over host-issued
//! read handles and `RESOLVE_BENEATH` extraction writers.
use std::cell::RefCell;
use std::collections::BTreeMap;

mod reader;
mod sevenz;
mod tar_mod;
mod util;
mod zip;

wit_bindgen::generate!({
    path: "../../sdk/wit",
    world: "files-archive",
    generate_all,
});

use exports::stillwater::plugin::archive_provider::{
    ArchiveEntry, ArchiveMeta, Guest as ArchiveGuest, InspectorAction, InspectorCard, InspectorDoc,
    InspectorRow, InspectorStat, JobResult,
};
use exports::stillwater::plugin::plugin::Guest as PluginGuest;
use stillwater::plugin::files_archive_host;
use stillwater::plugin::types::Value;

enum OpenArchive {
    Zip(zip::ZipArchive),
    Tar(tar_mod::TarArchive),
    SevenZ(sevenz::SevenZArchive),
}

impl OpenArchive {
    fn meta(&self) -> ArchiveMeta {
        match self {
            OpenArchive::Zip(z) => z.meta.clone(),
            OpenArchive::Tar(t) => t.meta.clone(),
            OpenArchive::SevenZ(s) => s.meta.clone(),
        }
    }

    fn inspect_doc(&self) -> Result<InspectorDoc, String> {
        let meta = self.meta();
        let top_entries = match self {
            OpenArchive::Zip(z) => zip::list_dir(z, "", true)?,
            OpenArchive::Tar(t) => tar_mod::list_dir(t, "", true)?,
            OpenArchive::SevenZ(s) => sevenz::list_dir(s, "", true)?,
        };
        let mut all_files: Vec<(String, u64)> = match self {
            OpenArchive::Zip(z) => z.entries.iter().filter(|e| !e.is_dir).map(|e| (e.path.clone(), e.uncomp_size)).collect(),
            OpenArchive::Tar(t) => t.file_sizes(),
            OpenArchive::SevenZ(s) => s.file_sizes(),
        };
        all_files.sort_by(|a, b| b.1.cmp(&a.1));

        let stats = vec![
            InspectorStat { label: "Files".into(), value: meta.file_count.to_string() },
            InspectorStat { label: "Folders".into(), value: meta.folder_count.to_string() },
            InspectorStat { label: "Unpacked".into(), value: util::human_size(meta.unpacked_bytes) },
            InspectorStat { label: "Method".into(), value: meta.method.clone() },
        ];

        let actions = vec![
            InspectorAction { id: "browse".into(), label: "Browse as folder".into(), icon: "folder_open".into(), primary: true },
            InspectorAction { id: "extract-folder".into(), label: "Extract to folder".into(), icon: "unarchive".into(), primary: false },
            InspectorAction { id: "extract-here".into(), label: "Extract here".into(), icon: "download".into(), primary: false },
            InspectorAction { id: "verify".into(), label: "Verify integrity".into(), icon: "verified_user".into(), primary: false },
        ];

        let mut cards = Vec::new();
        if meta.has_unsafe_paths {
            cards.push(InspectorCard {
                title: "Safety notice".into(),
                icon: "warning".into(),
                tone: "warn".into(),
                body: "Some entries use absolute or '..' paths. They are skipped automatically during extraction.".into(),
                rows: vec![],
                actions: vec![],
            });
        }

        // Top-level contents preview card
        let preview_rows: Vec<InspectorRow> = top_entries
            .iter()
            .take(12)
            .map(|e| InspectorRow {
                label: if e.is_dir { format!("{}/", e.name) } else { e.name.clone() },
                value: if e.is_dir { "Folder".into() } else { util::human_size(e.size_bytes) },
                tone: if e.encrypted { "warn".into() } else { "normal".into() },
            })
            .collect();
        let more_note = if top_entries.len() > 12 {
            format!("Showing 12 of {} top-level items", top_entries.len())
        } else {
            String::new()
        };
        cards.push(InspectorCard {
            title: "Contents".into(),
            icon: "folder_zip".into(),
            tone: "normal".into(),
            body: more_note,
            rows: preview_rows,
            actions: vec![],
        });

        // Extraction layout card
        let single_dir = !meta.one_folder.is_empty()
            && top_entries.len() == 1
            && top_entries[0].is_dir;
        let layout_body = if single_dir {
            format!("Everything inside lives in “{}/”.", meta.one_folder)
        } else if top_entries.len() == 1 {
            format!("Contains a single file, “{}”.", top_entries[0].name)
        } else {
            "Items sit loose at the top level. Extracting into a folder keeps things tidy.".into()
        };
        cards.push(InspectorCard {
            title: "About this archive".into(),
            icon: "info".into(),
            tone: "normal".into(),
            body: layout_body,
            rows: vec![
                InspectorRow { label: "Format".into(), value: meta.format.clone(), tone: "normal".into() },
                InspectorRow { label: "Compression".into(), value: meta.method.clone(), tone: "normal".into() },
                InspectorRow { label: "Total size".into(), value: util::human_size(meta.unpacked_bytes), tone: "normal".into() },
                InspectorRow {
                    label: "Safety".into(),
                    value: if meta.has_unsafe_paths { "Contains unsafe paths".into() } else { "All paths stay inside folder".into() },
                    tone: if meta.has_unsafe_paths { "warn".into() } else { "ok".into() },
                },
            ],
            actions: vec![],
        });

        if !all_files.is_empty() {
            let largest_rows: Vec<InspectorRow> = all_files
                .iter()
                .take(5)
                .map(|(p, sz)| InspectorRow {
                    label: util::base_name(p).to_string(),
                    value: util::human_size(*sz),
                    tone: "normal".into(),
                })
                .collect();
            cards.push(InspectorCard {
                title: "Largest files".into(),
                icon: "data_usage".into(),
                tone: "normal".into(),
                body: String::new(),
                rows: largest_rows,
                actions: vec![],
            });
        }

        let subtitle = format!("{} · {} unpacked", meta.method, util::human_size(meta.unpacked_bytes));
        Ok(InspectorDoc {
            format: meta.format,
            subtitle,
            stats,
            cards,
            actions,
        })
    }
}

thread_local! {
    static OPEN: RefCell<BTreeMap<u32, OpenArchive>> = RefCell::new(BTreeMap::new());
}

struct ArchivePlugin;

impl PluginGuest for ArchivePlugin {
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

impl ArchiveGuest for ArchivePlugin {
    fn extensions() -> Vec<String> {
        vec![
            ".zip".into(),
            ".cbz".into(),
            ".tar".into(),
            ".tar.gz".into(),
            ".tgz".into(),
            ".tar.xz".into(),
            ".txz".into(),
            ".7z".into(),
            ".cb7".into(),
        ]
    }

    fn open_archive(h: u32, archive_name: String, password: Option<String>) -> Result<ArchiveMeta, String> {
        let st = files_archive_host::handle_stat(h)?;
        let lower = archive_name.to_ascii_lowercase();
        let opened = if lower.ends_with(".zip") || lower.ends_with(".cbz") {
            OpenArchive::Zip(zip::open(h, &archive_name, st.size, password.as_deref())?)
        } else if lower.ends_with(".7z") || lower.ends_with(".cb7") {
            OpenArchive::SevenZ(sevenz::open(h, &archive_name, st.size, password.as_deref())?)
        } else if lower.ends_with(".tar.gz") || lower.ends_with(".tgz") {
            OpenArchive::Tar(tar_mod::open(h, &archive_name, st.size, tar_mod::Compression::Gzip)?)
        } else if lower.ends_with(".tar.xz") || lower.ends_with(".txz") {
            OpenArchive::Tar(tar_mod::open(h, &archive_name, st.size, tar_mod::Compression::Xz)?)
        } else if lower.ends_with(".tar") || lower.ends_with(".cbt") {
            OpenArchive::Tar(tar_mod::open(h, &archive_name, st.size, tar_mod::Compression::None)?)
        } else {
            return Err("fallback:format handled by myshell-archive".into());
        };
        let meta = opened.meta();
        OPEN.with(|m| m.borrow_mut().insert(h, opened));
        Ok(meta)
    }

    fn close_archive(h: u32) {
        OPEN.with(|m| {
            m.borrow_mut().remove(&h);
        });
    }

    fn list_dir(h: u32, inner_path: String, show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
        OPEN.with(|m| {
            let map = m.borrow();
            match map.get(&h) {
                Some(OpenArchive::Zip(z)) => zip::list_dir(z, &inner_path, show_hidden),
                Some(OpenArchive::Tar(t)) => tar_mod::list_dir(t, &inner_path, show_hidden),
                Some(OpenArchive::SevenZ(s)) => sevenz::list_dir(s, &inner_path, show_hidden),
                None => Err("archive handle not open".into()),
            }
        })
    }

    fn peek_entry(h: u32, inner_path: String, max_bytes: u32) -> Result<Vec<u8>, String> {
        OPEN.with(|m| {
            let map = m.borrow();
            match map.get(&h) {
                Some(OpenArchive::Zip(z)) => zip::peek(z, &inner_path, max_bytes),
                Some(OpenArchive::Tar(t)) => tar_mod::peek(t, &inner_path, max_bytes),
                Some(OpenArchive::SevenZ(s)) => sevenz::peek(s, &inner_path, max_bytes),
                None => Err("archive handle not open".into()),
            }
        })
    }

    fn extract(h: u32, inner_path: String, job: u32) -> JobResult {
        OPEN.with(|m| {
            let map = m.borrow();
            match map.get(&h) {
                Some(OpenArchive::Zip(z)) => zip::extract(z, &inner_path, job),
                Some(OpenArchive::Tar(t)) => tar_mod::extract(t, &inner_path, job),
                Some(OpenArchive::SevenZ(s)) => sevenz::extract(s, &inner_path, job),
                None => JobResult {
                    ok: false,
                    created: vec![],
                    skipped: vec![],
                    message: "archive handle not open".into(),
                },
            }
        })
    }

    fn verify(h: u32, job: u32) -> JobResult {
        OPEN.with(|m| {
            let map = m.borrow();
            match map.get(&h) {
                Some(OpenArchive::Zip(z)) => zip::verify(z, job),
                Some(OpenArchive::Tar(t)) => tar_mod::verify(t, job),
                Some(OpenArchive::SevenZ(s)) => sevenz::verify(s, job),
                None => JobResult {
                    ok: false,
                    created: vec![],
                    skipped: vec![],
                    message: "archive handle not open".into(),
                },
            }
        })
    }

    fn inspect(h: u32) -> Result<InspectorDoc, String> {
        OPEN.with(|m| {
            let map = m.borrow();
            match map.get(&h) {
                Some(a) => a.inspect_doc(),
                None => Err("archive handle not open".into()),
            }
        })
    }
}

export!(ArchivePlugin);
