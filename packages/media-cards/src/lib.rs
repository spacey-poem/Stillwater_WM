//! Stillwater media cards plugin (`world files-archive` over host-issued O_RDONLY handles).
//! Returns declarative `InspectorDoc` cards for images (EXIF/dimensions), audio (lofty tags),
//! and video containers (MP4/MOV/M4V/MKV/WebM). Playback, decoding, waveforms, and editing stay native.
use std::cell::RefCell;
use std::collections::BTreeMap;

mod audio;
mod image;
mod reader;
mod video;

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

const IMAGE_EXTS: &[&str] = &[
    "jpg", "jpeg", "png", "gif", "webp", "bmp", "tif", "tiff", "ico", "heif", "heic", "avif", "qoi",
];
const AUDIO_EXTS: &[&str] = &[
    "mp3", "flac", "ogg", "oga", "opus", "m4a", "wav", "aif", "aiff", "ape", "wv", "spx", "mpc",
];
const VIDEO_EXTS: &[&str] = &["mp4", "mov", "m4v", "mkv", "webm"];

struct MediaCards;

impl PluginGuest for MediaCards {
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

impl ArchiveGuest for MediaCards {
    fn extensions() -> Vec<String> {
        IMAGE_EXTS
            .iter()
            .chain(AUDIO_EXTS.iter())
            .chain(VIDEO_EXTS.iter())
            .map(|s| (*s).to_string())
            .collect()
    }

    fn open_archive(h: u32, name: String, _password: Option<String>) -> Result<ArchiveMeta, String> {
        let size = files_archive_host::handle_stat(h)?.size;
        let ext = reader::ext_lower(&name);
        let doc = if IMAGE_EXTS.contains(&ext.as_str()) {
            image::inspect(h, size, &name)?
        } else if AUDIO_EXTS.contains(&ext.as_str()) {
            audio::inspect(h, size, &name)?
        } else if matches!(ext.as_str(), "mp4" | "mov" | "m4v") {
            video::inspect_mp4(h, size, &ext)?
        } else if matches!(ext.as_str(), "mkv" | "webm") {
            video::inspect_mkv(h, size, &ext)?
        } else {
            return Err("fallback:unsupported media type".into());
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

    fn list_dir(_h: u32, _inner_path: String, _show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
        Err("fallback:not a browsable archive".into())
    }

    fn peek_entry(_h: u32, _inner_path: String, _max_bytes: u32) -> Result<Vec<u8>, String> {
        Err("fallback:unsupported".into())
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
                .ok_or_else(|| "fallback:media not open".into())
        })
    }
}

export!(MediaCards);
