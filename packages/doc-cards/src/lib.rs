//! Stillwater document cards plugin (`world files-archive` over host-issued O_RDONLY handles).
//! Returns declarative `InspectorDoc` cards for PDF, Office/ODF, Markdown, and text/code files.
//! Rendering, previews, LibreOffice conversion, and editing stay in the native host shell.
use std::cell::RefCell;
use std::collections::BTreeMap;

mod office;
mod pdf;
mod reader;
mod text;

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

const SUPPORTED_EXTS: &[&str] = &[
    "pdf",
    "docx", "xlsx", "pptx", "odt", "ods", "odp",
    "md", "markdown", "mdown", "mkd",
    "txt", "log", "conf", "cfg", "ini", "env",
    "csv", "tsv", "srt", "vtt", "sub",
    "c", "cpp", "cc", "cxx", "h", "hh", "hpp",
    "rs", "py", "js", "mjs", "jsx", "ts", "tsx",
    "json", "toml", "yaml", "yml",
    "sh", "bash", "zsh", "fish",
    "xml", "html", "htm", "css", "scss", "sass", "less",
    "qml", "lua", "go", "java", "kt", "kts", "rb", "php",
    "cmake", "sql", "diff", "patch", "service", "desktop",
    "theme", "sksl", "tex", "wit", "glsl",
];

fn is_office_ext(ext: &str) -> bool {
    matches!(ext, "docx" | "xlsx" | "pptx" | "odt" | "ods" | "odp")
}

fn is_text_name(name: &str) -> bool {
    let base = name.rsplit('/').next().unwrap_or(name).to_ascii_lowercase();
    if matches!(base.as_str(), "cmakelists.txt" | "makefile" | "gnumakefile" | "dockerfile") {
        return true;
    }
    let ext = reader::ext_lower(&base);
    SUPPORTED_EXTS.contains(&ext.as_str()) && ext != "pdf" && !is_office_ext(&ext)
}

struct DocCards;

impl PluginGuest for DocCards {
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

impl ArchiveGuest for DocCards {
    fn extensions() -> Vec<String> {
        SUPPORTED_EXTS.iter().map(|s| (*s).to_string()).collect()
    }

    fn open_archive(h: u32, name: String, _password: Option<String>) -> Result<ArchiveMeta, String> {
        let size = files_archive_host::handle_stat(h)?.size;
        let ext = reader::ext_lower(&name);
        let doc = if ext == "pdf" {
            pdf::inspect(h, size)?
        } else if is_office_ext(&ext) {
            office::inspect(h, size, &name)?
        } else if is_text_name(&name) {
            text::inspect(h, size, &name)?
        } else {
            return Err("fallback:unsupported document type".into());
        };

        let meta = ArchiveMeta {
            format: doc.format.clone(),
            method: name,
            file_count: 1,
            folder_count: 0,
            unpacked_bytes: size,
            encrypted: false,
            has_unsafe_paths: false,
            one_folder: String::new(),
        };
        OPEN.with(|m| m.borrow_mut().insert(h, doc));
        Ok(meta)
    }

    fn close_archive(h: u32) {
        OPEN.with(|m| m.borrow_mut().remove(&h));
    }

    fn list_dir(_h: u32, _dir: String, _show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
        Err("not a browsable archive".into())
    }

    fn peek_entry(_h: u32, _path: String, _max_bytes: u32) -> Result<Vec<u8>, String> {
        Err("not a browsable archive".into())
    }

    fn extract(_h: u32, _inner_path: String, _job: u32) -> JobResult {
        JobResult {
            ok: false,
            created: Vec::new(),
            skipped: Vec::new(),
            message: "fallback:unsupported".into(),
        }
    }

    fn verify(_h: u32, _job: u32) -> JobResult {
        JobResult {
            ok: false,
            created: Vec::new(),
            skipped: Vec::new(),
            message: "fallback:unsupported".into(),
        }
    }

    fn inspect(h: u32) -> Result<InspectorDoc, String> {
        OPEN.with(|m| {
            m.borrow()
                .get(&h)
                .cloned()
                .ok_or_else(|| "document not open".to_string())
        })
    }
}

export!(DocCards);
