//! Pure-Rust ZIP32 / ZIP64 random-access reader (Stored + Deflate + CRC-32).
//! Encrypted entries or unsupported compression methods return `fallback:...` so Files falls back
//! cleanly to `myshell-archive`.
use std::collections::{BTreeMap, BTreeSet};
use std::io::{Cursor, Read};

use crc32fast::Hasher;
use flate2::read::DeflateDecoder;

use crate::exports::stillwater::plugin::archive_provider::{ArchiveEntry, ArchiveMeta, JobResult};
use crate::reader::HandleReader;
use crate::stillwater::plugin::files_archive_host;
use crate::util;

const EOCD_SIG: u32 = 0x0605_4b50;
const ZIP64_LOC_SIG: u32 = 0x0706_4b50;
const ZIP64_EOCD_SIG: u32 = 0x0606_4b50;
const CDH_SIG: u32 = 0x0201_4b50;
const LFH_SIG: u32 = 0x0403_4b50;
const MAX_ENTRIES: usize = 100_000;
const WRITE_CHUNK: usize = 256 * 1024;

#[derive(Clone)]
pub struct ZipEntry {
    pub path: String,
    pub is_dir: bool,
    pub unsafe_path: bool,
    pub encrypted: bool,
    pub method: u16,
    pub crc32: u32,
    pub comp_size: u64,
    pub uncomp_size: u64,
    pub local_header_off: u64,
    pub mtime_sec: i64,
}

pub struct ZipArchive {
    pub handle: u32,
    pub size: u64,
    pub entries: Vec<ZipEntry>,
    pub meta: ArchiveMeta,
}

fn rd16(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([b[off], b[off + 1]])
}
fn rd32(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}
fn rd64(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes([
        b[off], b[off + 1], b[off + 2], b[off + 3],
        b[off + 4], b[off + 5], b[off + 6], b[off + 7],
    ])
}

pub fn open(handle: u32, archive_name: &str, size: u64, password: Option<&str>) -> Result<ZipArchive, String> {
    if size < 22 {
        return Err("not a valid ZIP archive (too small)".into());
    }
    let reader = HandleReader::new(handle, size);
    let tail_len = size.min(65535 + 22) as usize;
    let tail_off = size - tail_len as u64;
    let tail = reader.read_exact_at(tail_off, tail_len)?;

    // Locate EOCD signature from the end.
    let mut eocd_rel = None;
    for i in (0..=tail.len().saturating_sub(22)).rev() {
        if rd32(&tail, i) == EOCD_SIG {
            let comment_len = rd16(&tail, i + 20) as usize;
            if i + 22 + comment_len <= tail.len() {
                eocd_rel = Some(i);
                break;
            }
        }
    }
    let eocd_rel = eocd_rel.ok_or_else(|| "fallback:ZIP end-of-central-directory not found".to_string())?;
    let eocd = &tail[eocd_rel..];

    let disk_no = rd16(eocd, 4);
    let cd_disk = rd16(eocd, 6);
    if disk_no != 0 || cd_disk != 0 {
        return Err("fallback:multi-disk ZIP archives use myshell-archive".into());
    }

    let mut cd_entries = rd16(eocd, 10) as u64;
    let mut cd_size = rd32(eocd, 12) as u64;
    let mut cd_offset = rd32(eocd, 16) as u64;

    // Check for ZIP64 locator immediately before EOCD.
    if cd_entries == 0xffff || cd_size == 0xffff_ffff || cd_offset == 0xffff_ffff {
        if eocd_rel >= 20 && rd32(&tail, eocd_rel - 20) == ZIP64_LOC_SIG {
            let z64_off = rd64(&tail, eocd_rel - 12);
            let z64 = reader.read_exact_at(z64_off, 56)?;
            if z64.len() >= 56 && rd32(&z64, 0) == ZIP64_EOCD_SIG {
                cd_entries = rd64(&z64, 32);
                cd_size = rd64(&z64, 40);
                cd_offset = rd64(&z64, 48);
            } else {
                return Err("fallback:invalid ZIP64 directory".into());
            }
        } else {
            return Err("fallback:ZIP64 locator missing".into());
        }
    }

    if cd_entries as usize > MAX_ENTRIES {
        return Err("fallback:archive has more than 100,000 entries".into());
    }
    if cd_offset.saturating_add(cd_size) > size {
        return Err("fallback:corrupt ZIP central directory offset".into());
    }
    if cd_size > 64 * 1024 * 1024 {
        return Err("fallback:ZIP central directory exceeds 64 MiB limit".into());
    }

    let cd = reader.read_exact_at(cd_offset, cd_size as usize)?;
    let mut pos = 0usize;
    let mut entries = Vec::with_capacity((cd_entries as usize).min(4096));
    let mut any_encrypted = false;
    let mut has_unsafe = false;
    let mut method_set = BTreeSet::new();
    let mut file_count = 0u64;
    let mut folder_count = 0u64;
    let mut unpacked_bytes = 0u64;

    while pos + 46 <= cd.len() && entries.len() < cd_entries as usize {
        if rd32(&cd, pos) != CDH_SIG {
            break;
        }
        let flags = rd16(&cd, pos + 8);
        let method = rd16(&cd, pos + 10);
        let mod_time = rd16(&cd, pos + 12);
        let mod_date = rd16(&cd, pos + 14);
        let crc32 = rd32(&cd, pos + 16);
        let mut comp_size = rd32(&cd, pos + 20) as u64;
        let mut uncomp_size = rd32(&cd, pos + 24) as u64;
        let name_len = rd16(&cd, pos + 28) as usize;
        let extra_len = rd16(&cd, pos + 30) as usize;
        let comment_len = rd16(&cd, pos + 32) as usize;
        let mut lfh_off = rd32(&cd, pos + 42) as u64;
        let end = pos + 46 + name_len + extra_len + comment_len;
        if end > cd.len() {
            break;
        }

        let name_raw = String::from_utf8_lossy(&cd[pos + 46..pos + 46 + name_len]);
        let is_dir_raw = name_raw.ends_with('/') || name_raw.ends_with('\\');
        let extra = &cd[pos + 46 + name_len..pos + 46 + name_len + extra_len];

        // Parse ZIP64 extended information extra field (0x0001).
        let mut ep = 0usize;
        while ep + 4 <= extra.len() {
            let tag = rd16(extra, ep);
            let sz = rd16(extra, ep + 2) as usize;
            if ep + 4 + sz > extra.len() {
                break;
            }
            if tag == 0x0001 {
                let mut z = ep + 4;
                if uncomp_size == 0xffff_ffff && z + 8 <= ep + 4 + sz {
                    uncomp_size = rd64(extra, z);
                    z += 8;
                }
                if comp_size == 0xffff_ffff && z + 8 <= ep + 4 + sz {
                    comp_size = rd64(extra, z);
                    z += 8;
                }
                if lfh_off == 0xffff_ffff && z + 8 <= ep + 4 + sz {
                    lfh_off = rd64(extra, z);
                }
            }
            ep += 4 + sz;
        }

        let (path, unsafe_path) = util::normalize_entry_path(&name_raw);
        let encrypted = (flags & 0x0001) != 0;
        if encrypted {
            any_encrypted = true;
        }
        if unsafe_path {
            has_unsafe = true;
        }
        if method != 0 && method != 8 && !is_dir_raw {
            return Err(format!("fallback:ZIP compression method {} uses myshell-archive", util::format_method(method)));
        }
        if !path.is_empty() {
            if is_dir_raw {
                folder_count += 1;
            } else {
                file_count += 1;
                unpacked_bytes = unpacked_bytes.saturating_add(uncomp_size);
                method_set.insert(util::format_method(method));
            }
            entries.push(ZipEntry {
                path,
                is_dir: is_dir_raw,
                unsafe_path,
                encrypted,
                method,
                crc32,
                comp_size,
                uncomp_size,
                local_header_off: lfh_off,
                mtime_sec: util::dos_to_unix(mod_date, mod_time),
            });
        }
        pos = end;
    }

    if any_encrypted || password.is_some() {
        return Err("fallback:encrypted ZIP archives use myshell-archive".into());
    }

    let lower = archive_name.to_ascii_lowercase();
    let format = if lower.ends_with(".cbz") {
        "Comic book (ZIP)"
    } else {
        "ZIP archive"
    }
    .to_string();
    let method = if method_set.is_empty() {
        "Stored".to_string()
    } else {
        method_set.into_iter().collect::<Vec<_>>().join(", ")
    };
    let one_folder = util::find_one_folder(entries.iter().map(|e| e.path.as_str()));

    Ok(ZipArchive {
        handle,
        size,
        entries,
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

pub fn list_dir(arch: &ZipArchive, inner_path: &str, show_hidden: bool) -> Result<Vec<ArchiveEntry>, String> {
    let prefix = util::normalize_inner_dir(inner_path);
    let mut map: BTreeMap<String, ArchiveEntry> = BTreeMap::new();

    for e in &arch.entries {
        if e.path.is_empty() {
            continue;
        }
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
            size_bytes: if is_implied_dir { 0 } else { e.uncomp_size },
            packed_bytes: if is_implied_dir { 0 } else { e.comp_size },
            mtime_sec: e.mtime_sec,
            encrypted: e.encrypted,
        });
        if is_implied_dir {
            slot.is_dir = true;
        } else {
            slot.size_bytes = e.uncomp_size;
            slot.packed_bytes = e.comp_size;
            slot.mtime_sec = e.mtime_sec;
            slot.encrypted = e.encrypted;
        }
    }

    let mut out: Vec<ArchiveEntry> = map.into_values().collect();
    out.sort_by(|a, b| b.is_dir.cmp(&a.is_dir).then_with(|| a.name.to_lowercase().cmp(&b.name.to_lowercase())));
    Ok(out)
}

fn data_offset(reader: &HandleReader, e: &ZipEntry) -> Result<u64, String> {
    let lfh = reader.read_exact_at(e.local_header_off, 30)?;
    if lfh.len() < 30 || rd32(&lfh, 0) != LFH_SIG {
        return Err("corrupt ZIP local file header".into());
    }
    let name_len = rd16(&lfh, 26) as u64;
    let extra_len = rd16(&lfh, 28) as u64;
    Ok(e.local_header_off + 30 + name_len + extra_len)
}

pub fn peek(arch: &ZipArchive, inner_path: &str, max_bytes: u32) -> Result<Vec<u8>, String> {
    let target = util::normalize_inner_dir(inner_path);
    let e = arch
        .entries
        .iter()
        .find(|x| !x.is_dir && x.path == target)
        .ok_or_else(|| "entry not found".to_string())?;
    if e.encrypted {
        return Err("fallback:encrypted entry".into());
    }
    if e.uncomp_size > max_bytes as u64 {
        return Err("entry exceeds peek limit".into());
    }
    let reader = HandleReader::new(arch.handle, arch.size);
    let off = data_offset(&reader, e)?;
    let raw = reader.read_exact_at(off, e.comp_size as usize)?;
    if raw.len() as u64 != e.comp_size {
        return Err("truncated ZIP entry".into());
    }
    let data = match e.method {
        0 => raw,
        8 => {
            let mut dec = DeflateDecoder::new(Cursor::new(raw));
            let mut out = Vec::with_capacity((e.uncomp_size as usize).min(max_bytes as usize));
            dec.by_ref().take(max_bytes as u64 + 1).read_to_end(&mut out).map_err(|err| format!("inflate: {err}"))?;
            if out.len() > max_bytes as usize {
                return Err("entry exceeds peek limit".into());
            }
            out
        }
        m => return Err(format!("fallback:unsupported method {m}")),
    };
    let mut h = Hasher::new();
    h.update(&data);
    if h.finalize() != e.crc32 {
        return Err("CRC-32 mismatch".into());
    }
    Ok(data)
}

pub fn extract(arch: &ZipArchive, inner_path: &str, job: u32) -> JobResult {
    let filter = util::normalize_inner_dir(inner_path);
    let mut created = Vec::new();
    let mut skipped = Vec::new();
    let mut created_tops = BTreeSet::new();
    let total = arch
        .entries
        .iter()
        .filter(|e| !e.is_dir && util::matches_subtree(&e.path, &filter))
        .fold(0u64, |acc, e| acc.saturating_add(e.uncomp_size));
    let mut done = 0u64;
    let reader = HandleReader::new(arch.handle, arch.size);

    for e in &arch.entries {
        if !util::matches_subtree(&e.path, &filter) {
            continue;
        }
        if e.unsafe_path {
            skipped.push(e.path.clone());
            continue;
        }
        if e.encrypted {
            return JobResult {
                ok: false,
                created,
                skipped,
                message: "fallback:encrypted ZIP entry".into(),
            };
        }
        let rel = util::strip_subtree_prefix(&e.path, &filter);
        if rel.is_empty() {
            continue;
        }
        if let Some(top) = rel.split('/').next() {
            if created_tops.insert(top.to_string()) {
                created.push(top.to_string());
            }
        }
        if e.is_dir {
            if let Err(err) = files_archive_host::extract_mkdir(job, rel) {
                return JobResult { ok: false, created, skipped, message: err };
            }
            continue;
        }
        let off = match data_offset(&reader, e) {
            Ok(o) => o,
            Err(err) => return JobResult { ok: false, created, skipped, message: err },
        };
        let raw = match reader.read_exact_at(off, e.comp_size as usize) {
            Ok(b) if b.len() as u64 == e.comp_size => b,
            Ok(_) => {
                skipped.push(e.path.clone());
                continue;
            }
            Err(err) => return JobResult { ok: false, created, skipped, message: err },
        };

        let mut hasher = Hasher::new();
        let mut buf = vec![0u8; WRITE_CHUNK];
        let mut out_off = 0u64;
        let mut first = true;

        let mut stream_write = |chunk: &[u8]| -> Result<(), String> {
            hasher.update(chunk);
            files_archive_host::extract_write(job, rel, out_off, chunk, first)?;
            first = false;
            out_off += chunk.len() as u64;
            done = done.saturating_add(chunk.len() as u64);
            Ok(())
        };

        let res = match e.method {
            0 => {
                let mut r = Ok(());
                if raw.is_empty() {
                    r = files_archive_host::extract_write(job, rel, 0, &[], true);
                } else {
                    for chunk in raw.chunks(WRITE_CHUNK) {
                        if let Err(err) = stream_write(chunk) {
                            r = Err(err);
                            break;
                        }
                    }
                }
                r
            }
            8 => {
                let mut dec = DeflateDecoder::new(Cursor::new(raw));
                let mut r = Ok(());
                let mut wrote_any = false;
                loop {
                    match dec.read(&mut buf) {
                        Ok(0) => {
                            if !wrote_any {
                                r = files_archive_host::extract_write(job, rel, 0, &[], true);
                            }
                            break;
                        }
                        Ok(n) => {
                            wrote_any = true;
                            if let Err(err) = stream_write(&buf[..n]) {
                                r = Err(err);
                                break;
                            }
                        }
                        Err(err) => {
                            r = Err(format!("inflate {}: {err}", e.path));
                            break;
                        }
                    }
                }
                r
            }
            m => Err(format!("fallback:unsupported compression method {m}")),
        };
        if let Err(err) = res {
            return JobResult { ok: false, created, skipped, message: err };
        }
        if hasher.finalize() != e.crc32 {
            return JobResult { ok: false, created, skipped, message: format!("CRC-32 mismatch in {}", e.path) };
        }
        files_archive_host::extract_progress(job, done, total, util::base_name(rel));
    }

    JobResult {
        ok: true,
        created,
        skipped,
        message: "Extracted".into(),
    }
}

pub fn verify(arch: &ZipArchive, job: u32) -> JobResult {
    let reader = HandleReader::new(arch.handle, arch.size);
    let mut bad = Vec::new();
    let total = arch.meta.unpacked_bytes;
    let mut done = 0u64;
    let mut buf = vec![0u8; WRITE_CHUNK];

    for e in &arch.entries {
        if e.is_dir {
            continue;
        }
        if e.encrypted {
            return JobResult { ok: false, created: vec![], skipped: bad, message: "fallback:encrypted ZIP".into() };
        }
        let Ok(off) = data_offset(&reader, e) else {
            bad.push(e.path.clone());
            continue;
        };
        let Ok(raw) = reader.read_exact_at(off, e.comp_size as usize) else {
            bad.push(e.path.clone());
            continue;
        };
        let mut h = Hasher::new();
        let ok = match e.method {
            0 => {
                h.update(&raw);
                done = done.saturating_add(raw.len() as u64);
                true
            }
            8 => {
                let mut dec = DeflateDecoder::new(Cursor::new(raw));
                let mut good = true;
                loop {
                    match dec.read(&mut buf) {
                        Ok(0) => break,
                        Ok(n) => {
                            h.update(&buf[..n]);
                            done = done.saturating_add(n as u64);
                        }
                        Err(_) => {
                            good = false;
                            break;
                        }
                    }
                }
                good
            }
            _ => false,
        };
        if !ok || h.finalize() != e.crc32 {
            bad.push(e.path.clone());
        }
        files_archive_host::extract_progress(job, done, total, util::base_name(&e.path));
    }

    if bad.is_empty() {
        JobResult { ok: true, created: vec![], skipped: vec![], message: "All entries passed CRC-32 check".into() }
    } else {
        let msg = format!("{} damaged entr{}", bad.len(), if bad.len() == 1 { "y" } else { "ies" });
        JobResult { ok: false, created: vec![], skipped: bad, message: msg }
    }
}
