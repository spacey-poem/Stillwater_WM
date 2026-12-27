//! Pure-Rust 7-Zip reader/extractor/verifier using `zesven` (`default-features = false`, zero
//! `wasm-bindgen`, zero C/FFI deps). Encrypted archives or unsupported codecs return `fallback:...`
//! so Files falls back cleanly to `myshell-archive`.
use std::collections::{BTreeMap, BTreeSet};
use std::io::{self, Write};
use std::sync::{Arc, Mutex};

use zesven::read::{Entry, ExtractDestination, SelectAll, TestOptions};
use zesven::{Archive, Error as ZError};

use crate::exports::stillwater::plugin::archive_provider::{ArchiveEntry, ArchiveMeta, JobResult};
use crate::reader::HandleReader;
use crate::stillwater::plugin::files_archive_host;
use crate::util;

const MAX_ENTRIES: usize = 100_000;
const WRITE_CHUNK: usize = 256 * 1024;
/// Windows FILETIME epoch (1601-01-01) to Unix epoch (1970-01-01) in seconds.
const NT_TO_UNIX_SEC: i64 = 11_644_473_600;

#[derive(Clone)]
struct SzItem {
    path: String,
    is_dir: bool,
    size: u64,
    mtime_sec: i64,
    encrypted: bool,
}

pub struct SevenZArchive {
    pub handle: u32,
    pub size: u64,
    items: Vec<SzItem>,
    pub meta: ArchiveMeta,
}

impl SevenZArchive {
    pub fn file_sizes(&self) -> Vec<(String, u64)> {
        self.items.iter().filter(|e| !e.is_dir).map(|e| (e.path.clone(), e.size)).collect()
    }
}

fn nt_to_unix(ticks: u64) -> i64 {
    if ticks == 0 {
        return 0;
    }
    (ticks / 10_000_000) as i64 - NT_TO_UNIX_SEC
}

fn classify_error(err: ZError) -> String {
    let msg = err.to_string();
    let low = msg.to_ascii_lowercase();
    if low.contains("password") || low.contains("encrypt") || low.contains("aes") || low.contains("unsupported") || low.contains("feature") {
        format!("fallback:{msg}")
    } else {
        format!("7z: {msg}")
    }
}

pub fn open(handle: u32, archive_name: &str, size: u64, password: Option<&str>) -> Result<SevenZArchive, String> {
    if password.is_some() {
        return Err("fallback:encrypted 7z archives use myshell-archive".into());
    }
    let reader = HandleReader::new(handle, size);
    let sz = Archive::open(reader).map_err(classify_error)?;
    let entries = sz.entries();

    if entries.len() > MAX_ENTRIES {
        return Err("fallback:archive has more than 100,000 entries".into());
    }

    let mut items = Vec::with_capacity(entries.len());
    let mut has_unsafe = false;
    let mut any_encrypted = false;
    let mut file_count = 0u64;
    let mut folder_count = 0u64;
    let mut unpacked_bytes = 0u64;

    for e in entries {
        if e.is_anti {
            continue;
        }
        let (path, unsafe_path) = util::normalize_entry_path(e.path.as_str());
        if unsafe_path {
            has_unsafe = true;
        }
        if e.is_encrypted {
            any_encrypted = true;
        }
        if path.is_empty() {
            continue;
        }
        let is_dir = e.is_directory;
        let mtime_sec = e.modification_time.map(nt_to_unix).unwrap_or(0);
        if is_dir {
            folder_count += 1;
        } else {
            file_count += 1;
            unpacked_bytes = unpacked_bytes.saturating_add(e.size);
        }
        items.push(SzItem {
            path,
            is_dir,
            size: if is_dir { 0 } else { e.size },
            mtime_sec,
            encrypted: e.is_encrypted,
        });
    }

    if any_encrypted {
        return Err("fallback:encrypted 7z archives use myshell-archive".into());
    }

    let lower = archive_name.to_ascii_lowercase();
    let format = if lower.ends_with(".cb7") {
        "Comic book (7z)"
    } else {
        "7-Zip archive"
    }
    .to_string();
    let method = if sz.info().is_solid { "Solid" } else { "LZMA/LZMA2" }.to_string();
    let one_folder = util::find_one_folder(items.iter().map(|i| i.path.as_str()));

    Ok(SevenZArchive {
        handle,
        size,
        items,
        meta: ArchiveMeta {
            format,
            method,
            file_count,
            folder_count,
            unpacked_bytes,
            encrypted: any_encrypted,
            has_unsafe_paths: has_unsafe,
            one_folder,
        },
    })
}

pub fn list_dir(arch: &SevenZArchive, inner_path: &str, show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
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
            packed_bytes: 0,
            mtime_sec: e.mtime_sec,
            encrypted: e.encrypted,
        });
        if is_implied_dir {
            slot.is_dir = true;
        } else {
            slot.size_bytes = e.size;
            slot.mtime_sec = e.mtime_sec;
            slot.encrypted = e.encrypted;
        }
    }

    let mut out: Vec<ArchiveEntry> = map.into_values().collect();
    out.sort_by(|a, b| b.is_dir.cmp(&a.is_dir).then_with(|| a.name.to_lowercase().cmp(&b.name.to_lowercase())));
    Ok(out)
}

pub fn peek(arch: &SevenZArchive, inner_path: &str, max_bytes: u32) -> Result<Vec<u8>, String> {
    let target = util::normalize_inner_dir(inner_path);
    let reader = HandleReader::new(arch.handle, arch.size);
    let mut sz = Archive::open(reader).map_err(classify_error)?;

    let raw_name = sz
        .entries()
        .iter()
        .find(|e| !e.is_directory && !e.is_anti && util::normalize_entry_path(e.path.as_str()).0 == target)
        .map(|e| (e.path.as_str().to_string(), e.size, e.is_encrypted))
        .ok_or_else(|| "entry not found".to_string())?;

    if raw_name.2 {
        return Err("fallback:encrypted entry".into());
    }
    if raw_name.1 > max_bytes as u64 {
        return Err("entry exceeds peek limit".into());
    }
    let data = sz.extract_to_vec(&raw_name.0).map_err(classify_error)?;
    if data.len() > max_bytes as usize {
        return Err("entry exceeds peek limit".into());
    }
    Ok(data)
}

struct HostWriter {
    job: u32,
    rel: String,
    off: u64,
    first: bool,
    buf: Vec<u8>,
    done: Arc<Mutex<u64>>,
    total: u64,
}

impl HostWriter {
    fn flush_buf(&mut self) -> io::Result<()> {
        if self.buf.is_empty() && !self.first {
            return Ok(());
        }
        files_archive_host::extract_write(self.job, &self.rel, self.off, &self.buf, self.first)
            .map_err(|e| io::Error::new(io::ErrorKind::Other, e))?;
        self.off += self.buf.len() as u64;
        self.first = false;
        let mut d = self.done.lock().unwrap_or_else(|e| e.into_inner());
        *d = d.saturating_add(self.buf.len() as u64);
        let cur_done = *d;
        drop(d);
        self.buf.clear();
        files_archive_host::extract_progress(self.job, cur_done, self.total, util::base_name(&self.rel));
        Ok(())
    }
}

impl Write for HostWriter {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        let mut pos = 0;
        while pos < data.len() {
            let space = WRITE_CHUNK - self.buf.len();
            let take = space.min(data.len() - pos);
            self.buf.extend_from_slice(&data[pos..pos + take]);
            pos += take;
            if self.buf.len() >= WRITE_CHUNK {
                self.flush_buf()?;
            }
        }
        Ok(data.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        self.flush_buf()
    }
}

impl Drop for HostWriter {
    fn drop(&mut self) {
        let _ = self.flush_buf();
    }
}

struct HostDest {
    job: u32,
    filter: String,
    total: u64,
    done: Arc<Mutex<u64>>,
    created: Vec<String>,
    created_tops: BTreeSet<String>,
    skipped: Vec<String>,
}

impl HostDest {
    fn note_top(&mut self, rel: &str) {
        if let Some(top) = rel.split('/').next() {
            if self.created_tops.insert(top.to_string()) {
                self.created.push(top.to_string());
            }
        }
    }
}

impl ExtractDestination for HostDest {
    fn create_writer(&mut self, entry: &Entry) -> zesven::Result<Box<dyn Write + Send>> {
        let (path, unsafe_path) = util::normalize_entry_path(entry.path.as_str());
        if entry.is_anti || path.is_empty() || !util::matches_subtree(&path, &self.filter) {
            return Ok(Box::new(io::sink()));
        }
        if unsafe_path {
            self.skipped.push(path);
            return Ok(Box::new(io::sink()));
        }
        let rel = util::strip_subtree_prefix(&path, &self.filter).to_string();
        if rel.is_empty() {
            return Ok(Box::new(io::sink()));
        }
        self.note_top(&rel);
        Ok(Box::new(HostWriter {
            job: self.job,
            rel,
            off: 0,
            first: true,
            buf: Vec::with_capacity(WRITE_CHUNK),
            done: Arc::clone(&self.done),
            total: self.total,
        }))
    }

    fn on_complete(&mut self, _entry: &Entry, _success: bool) -> zesven::Result<()> {
        Ok(())
    }

    fn on_directory(&mut self, entry: &Entry) -> zesven::Result<()> {
        let (path, unsafe_path) = util::normalize_entry_path(entry.path.as_str());
        if entry.is_anti || path.is_empty() || !util::matches_subtree(&path, &self.filter) {
            return Ok(());
        }
        if unsafe_path {
            self.skipped.push(path);
            return Ok(());
        }
        let rel = util::strip_subtree_prefix(&path, &self.filter).to_string();
        if rel.is_empty() {
            return Ok(());
        }
        self.note_top(&rel);
        files_archive_host::extract_mkdir(self.job, &rel)
            .map_err(|e| ZError::Io(io::Error::new(io::ErrorKind::Other, e)))
    }
}

pub fn extract(arch: &SevenZArchive, inner_path: &str, job: u32) -> JobResult {
    let filter = util::normalize_inner_dir(inner_path);
    let reader = HandleReader::new(arch.handle, arch.size);
    let mut sz = match Archive::open(reader) {
        Ok(s) => s,
        Err(e) => return JobResult { ok: false, created: vec![], skipped: vec![], message: classify_error(e) },
    };

    let mut dest = HostDest {
        job,
        filter,
        total: arch.meta.unpacked_bytes,
        done: Arc::new(Mutex::new(0)),
        created: Vec::new(),
        created_tops: BTreeSet::new(),
        skipped: Vec::new(),
    };

    match sz.extract_to_destination(&mut dest) {
        Ok(_) => JobResult {
            ok: true,
            created: dest.created,
            skipped: dest.skipped,
            message: "Extracted".into(),
        },
        Err(e) => JobResult {
            ok: false,
            created: dest.created,
            skipped: dest.skipped,
            message: classify_error(e),
        },
    }
}

pub fn verify(arch: &SevenZArchive, _job: u32) -> JobResult {
    let reader = HandleReader::new(arch.handle, arch.size);
    let mut sz = match Archive::open(reader) {
        Ok(s) => s,
        Err(e) => return JobResult { ok: false, created: vec![], skipped: vec![], message: classify_error(e) },
    };

    match sz.test(SelectAll, &TestOptions::default()) {
        Ok(tr) if tr.entries_failed == 0 => JobResult {
            ok: true,
            created: vec![],
            skipped: vec![],
            message: "All entries passed CRC-32 check".into(),
        },
        Ok(tr) => {
            let bad: Vec<String> = tr.failures.into_iter().map(|(p, _)| p).collect();
            let msg = format!("{} damaged entr{}", tr.entries_failed, if tr.entries_failed == 1 { "y" } else { "ies" });
            JobResult { ok: false, created: vec![], skipped: bad, message: msg }
        }
        Err(e) => JobResult { ok: false, created: vec![], skipped: vec![], message: classify_error(e) },
    }
}
