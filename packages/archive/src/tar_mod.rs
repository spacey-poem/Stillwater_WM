//! Pure-Rust TAR / TAR.GZ / TAR.XZ reader using `tar`, `flate2` (`rust_backend`), and `lzma-rust2`.
use std::collections::{BTreeMap, BTreeSet};
use std::io::Read;

use flate2::read::GzDecoder;
use lzma_rust2::XzReader;
use tar::Archive;

use crate::exports::stillwater::plugin::archive_provider::{ArchiveEntry, ArchiveMeta, JobResult};
use crate::reader::HandleReader;
use crate::stillwater::plugin::files_archive_host;
use crate::util;

const WRITE_CHUNK: usize = 256 * 1024;

#[derive(Clone)]
struct TarItem {
    path: String,
    is_dir: bool,
    size: u64,
    mtime_sec: i64,
}

#[derive(Clone, Copy)]
pub enum Compression {
    None,
    Gzip,
    Xz,
}

pub struct TarArchive {
    pub handle: u32,
    pub size: u64,
    pub comp: Compression,
    items: Vec<TarItem>,
    pub meta: ArchiveMeta,
}

impl TarArchive {
    pub fn file_sizes(&self) -> Vec<(String, u64)> {
        self.items.iter().filter(|e| !e.is_dir).map(|e| (e.path.clone(), e.size)).collect()
    }
}

fn with_archive<T>(handle: u32, size: u64, comp: Compression, f: impl FnOnce(&mut Archive<Box<dyn Read>>) -> Result<T, String>) -> Result<T, String> {
    let reader = HandleReader::new(handle, size);
    let stream: Box<dyn Read> = match comp {
        Compression::None => Box::new(reader),
        Compression::Gzip => Box::new(GzDecoder::new(reader)),
        Compression::Xz => Box::new(XzReader::new(reader, false)),
    };
    let mut ar = Archive::new(stream);
    f(&mut ar)
}

pub fn open(handle: u32, archive_name: &str, size: u64, comp: Compression) -> Result<TarArchive, String> {
    let mut items = Vec::new();
    let mut has_unsafe = false;
    let mut file_count = 0u64;
    let mut folder_count = 0u64;
    let mut unpacked_bytes = 0u64;

    with_archive(handle, size, comp, |ar| {
        let entries = ar.entries().map_err(|e| format!("tar: {e}"))?;
        for entry in entries {
            let entry = entry.map_err(|e| format!("tar: {e}"))?;
            let hdr = entry.header();
            let raw_path = entry.path().map_err(|e| format!("tar path: {e}"))?;
            let raw_str = raw_path.to_string_lossy();
            let (path, unsafe_path) = util::normalize_entry_path(&raw_str);
            if unsafe_path {
                has_unsafe = true;
            }
            if path.is_empty() {
                continue;
            }
            let is_dir = hdr.entry_type().is_dir();
            let sz = if is_dir { 0 } else { hdr.size().unwrap_or(0) };
            let mtime_sec = hdr.mtime().unwrap_or(0) as i64;
            if is_dir {
                folder_count += 1;
            } else {
                file_count += 1;
                unpacked_bytes = unpacked_bytes.saturating_add(sz);
            }
            items.push(TarItem { path, is_dir, size: sz, mtime_sec });
            if items.len() > 100_000 {
                return Err("fallback:archive has more than 100,000 entries".into());
            }
        }
        Ok(())
    })?;

    let lower = archive_name.to_ascii_lowercase();
    let format = if lower.ends_with(".cbt") {
        "Comic book (TAR)"
    } else {
        match comp {
            Compression::Gzip => "tar, gzip",
            Compression::Xz => "tar, xz",
            Compression::None => "TAR archive",
        }
    }
    .to_string();
    let one_folder = util::find_one_folder(items.iter().map(|i| i.path.as_str()));

    Ok(TarArchive {
        handle,
        size,
        comp,
        items,
        meta: ArchiveMeta {
            format,
            method: match comp {
                Compression::Gzip => "gzip",
                Compression::Xz => "xz",
                Compression::None => "Stored",
            }
            .into(),
            file_count,
            folder_count,
            unpacked_bytes,
            encrypted: false,
            has_unsafe_paths: has_unsafe,
            one_folder,
        },
    })
}

pub fn list_dir(arch: &TarArchive, inner_path: &str, show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
    let prefix = util::normalize_inner_dir(inner_path);
    let mut map: BTreeMap<String, ArchiveEntry> = BTreeMap::new();

    for e in &arch.items {
        let rest = if prefix.is_empty() {
            e.path.as_str()
        } else if e.path.len() > prefix.len()
            && e.path.starts_with(&prefix)
            && e.path.as_bytes()[prefix.len()] == b'/'
        {
            &e.path[prefix.len() + 1..]
        } else {
            continue;
        };
        if rest.is_empty() {
            continue;
        }
        let (child_name, is_implied_dir) = match rest.split_once('/') {
            Some((dir, _)) => (dir, true),
            None => (rest, e.is_dir),
        };
        if child_name.is_empty() {
            continue;
        }
        let hidden = util::is_hidden(child_name);
        if hidden && !show_hidden {
            continue;
        }
        let child_path = if prefix.is_empty() {
            child_name.to_string()
        } else {
            format!("{prefix}/{child_name}")
        };
        let slot = map.entry(child_name.to_string()).or_insert_with(|| ArchiveEntry {
            name: child_name.to_string(),
            path: child_path,
            is_dir: is_implied_dir,
            is_hidden: hidden,
            size_bytes: if is_implied_dir { 0 } else { e.size },
            packed_bytes: if is_implied_dir { 0 } else { e.size },
            mtime_sec: e.mtime_sec,
            encrypted: false,
        });
        if is_implied_dir {
            slot.is_dir = true;
        } else {
            slot.size_bytes = e.size;
            slot.mtime_sec = e.mtime_sec;
        }
    }

    let mut out: Vec<ArchiveEntry> = map.into_values().collect();
    out.sort_by(|a, b| b.is_dir.cmp(&a.is_dir).then_with(|| a.name.to_lowercase().cmp(&b.name.to_lowercase())));
    Ok(out)
}

pub fn peek(arch: &TarArchive, inner_path: &str, max_bytes: u32) -> Result<Vec<u8>, String> {
    let target = util::normalize_inner_dir(inner_path);
    with_archive(arch.handle, arch.size, arch.comp, |ar| {
        for entry in ar.entries().map_err(|e| format!("tar: {e}"))? {
            let entry = entry.map_err(|e| format!("tar: {e}"))?;
            let raw_path = entry.path().map_err(|e| format!("tar path: {e}"))?;
            let (path, _) = util::normalize_entry_path(&raw_path.to_string_lossy());
            if path != target || entry.header().entry_type().is_dir() {
                continue;
            }
            if entry.header().size().unwrap_or(0) > max_bytes as u64 {
                return Err("entry exceeds peek limit".into());
            }
            let mut out = Vec::new();
            entry.take(max_bytes as u64 + 1).read_to_end(&mut out).map_err(|e| format!("tar read: {e}"))?;
            if out.len() > max_bytes as usize {
                return Err("entry exceeds peek limit".into());
            }
            return Ok(out);
        }
        Err("entry not found".into())
    })
}

pub fn extract(arch: &TarArchive, inner_path: &str, job: u32) -> JobResult {
    let filter = util::normalize_inner_dir(inner_path);
    let mut created = Vec::new();
    let mut skipped = Vec::new();
    let mut created_tops = BTreeSet::new();
    let total = arch.meta.unpacked_bytes;
    let mut done = 0u64;
    let mut buf = vec![0u8; WRITE_CHUNK];

    let res = with_archive(arch.handle, arch.size, arch.comp, |ar| {
        for entry in ar.entries().map_err(|e| format!("tar: {e}"))? {
            let mut entry = entry.map_err(|e| format!("tar: {e}"))?;
            let raw_path = entry.path().map_err(|e| format!("tar path: {e}"))?;
            let (path, unsafe_path) = util::normalize_entry_path(&raw_path.to_string_lossy());
            if path.is_empty() || !util::matches_subtree(&path, &filter) {
                continue;
            }
            if unsafe_path {
                skipped.push(path);
                continue;
            }
            let rel = util::strip_subtree_prefix(&path, &filter);
            if rel.is_empty() {
                continue;
            }
            if let Some(top) = rel.split('/').next() {
                if created_tops.insert(top.to_string()) {
                    created.push(top.to_string());
                }
            }
            if entry.header().entry_type().is_dir() {
                files_archive_host::extract_mkdir(job, rel)?;
                continue;
            }
            if !entry.header().entry_type().is_file() {
                skipped.push(path);
                continue;
            }
            let mut off = 0u64;
            let mut first = true;
            let mut wrote_any = false;
            loop {
                let n = entry.read(&mut buf).map_err(|e| format!("tar read: {e}"))?;
                if n == 0 {
                    if !wrote_any {
                        files_archive_host::extract_write(job, rel, 0, &[], true)?;
                    }
                    break;
                }
                wrote_any = true;
                files_archive_host::extract_write(job, rel, off, &buf[..n], first)?;
                first = false;
                off += n as u64;
                done = done.saturating_add(n as u64);
            }
            files_archive_host::extract_progress(job, done, total, util::base_name(rel));
        }
        Ok(())
    });

    match res {
        Ok(()) => JobResult { ok: true, created, skipped, message: "Extracted".into() },
        Err(msg) => JobResult { ok: false, created, skipped, message: msg },
    }
}

pub fn verify(arch: &TarArchive, job: u32) -> JobResult {
    let total = arch.meta.unpacked_bytes;
    let mut done = 0u64;
    let mut buf = vec![0u8; WRITE_CHUNK];
    let res = with_archive(arch.handle, arch.size, arch.comp, |ar| {
        for entry in ar.entries().map_err(|e| format!("tar: {e}"))? {
            let mut entry = entry.map_err(|e| format!("tar: {e}"))?;
            loop {
                let n = entry.read(&mut buf).map_err(|e| format!("tar: {e}"))?;
                if n == 0 {
                    break;
                }
                done = done.saturating_add(n as u64);
            }
            files_archive_host::extract_progress(job, done, total, "");
        }
        Ok(())
    });
    match res {
        Ok(()) => JobResult { ok: true, created: vec![], skipped: vec![], message: "TAR stream verified".into() },
        Err(msg) => JobResult { ok: false, created: vec![], skipped: vec![], message: msg },
    }
}
