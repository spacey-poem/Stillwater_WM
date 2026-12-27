//! Random-access buffered reader over host-provided `handle-read` calls.
use std::io::{self, Read, Seek, SeekFrom};

use crate::stillwater::plugin::files_archive_host;

const BUF_SIZE: usize = 64 * 1024;
const MAX_HOST_READ: u32 = 4 * 1024 * 1024;

pub struct HandleReader {
    handle: u32,
    size: u64,
    pos: u64,
    buf_start: u64,
    buf: Vec<u8>,
}

impl HandleReader {
    pub fn new(handle: u32, size: u64) -> Self {
        Self { handle, size, pos: 0, buf_start: 0, buf: Vec::new() }
    }

    pub fn read_exact_at(&self, offset: u64, len: usize) -> Result<Vec<u8>, String> {
        if offset >= self.size {
            return Ok(Vec::new());
        }
        let avail = (self.size - offset).min(len as u64) as usize;
        let mut out = Vec::with_capacity(avail);
        let mut cur = offset;
        let mut rem = avail;
        while rem > 0 {
            let want = rem.min(MAX_HOST_READ as usize) as u32;
            let chunk = files_archive_host::handle_read(self.handle, cur, want)?;
            if chunk.is_empty() {
                break;
            }
            cur += chunk.len() as u64;
            rem = rem.saturating_sub(chunk.len());
            out.extend_from_slice(&chunk);
        }
        Ok(out)
    }

    fn refill(&mut self) -> io::Result<()> {
        let want = ((self.size.saturating_sub(self.pos)).min(BUF_SIZE as u64)) as u32;
        if want == 0 {
            self.buf.clear();
            self.buf_start = self.pos;
            return Ok(());
        }
        let chunk = files_archive_host::handle_read(self.handle, self.pos, want)
            .map_err(|e| io::Error::new(io::ErrorKind::Other, e))?;
        self.buf_start = self.pos;
        self.buf = chunk;
        Ok(())
    }
}

impl Read for HandleReader {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        if out.is_empty() || self.pos >= self.size {
            return Ok(0);
        }
        // Large unbuffered reads bypass the small cache to avoid extra copying.
        if out.len() >= BUF_SIZE && (self.buf.is_empty() || self.pos < self.buf_start || self.pos >= self.buf_start + self.buf.len() as u64) {
            let want = ((self.size - self.pos).min(out.len() as u64)).min(MAX_HOST_READ as u64) as u32;
            let chunk = files_archive_host::handle_read(self.handle, self.pos, want)
                .map_err(|e| io::Error::new(io::ErrorKind::Other, e))?;
            let n = chunk.len().min(out.len());
            out[..n].copy_from_slice(&chunk[..n]);
            self.pos += n as u64;
            return Ok(n);
        }
        let buf_end = self.buf_start + self.buf.len() as u64;
        if self.pos < self.buf_start || self.pos >= buf_end {
            self.refill()?;
            if self.buf.is_empty() {
                return Ok(0);
            }
        }
        let off = (self.pos - self.buf_start) as usize;
        let avail = self.buf.len() - off;
        let n = avail.min(out.len());
        out[..n].copy_from_slice(&self.buf[off..off + n]);
        self.pos += n as u64;
        Ok(n)
    }
}

impl Seek for HandleReader {
    fn seek(&mut self, style: SeekFrom) -> io::Result<u64> {
        let new_pos: i128 = match style {
            SeekFrom::Start(n) => n as i128,
            SeekFrom::Current(delta) => self.pos as i128 + delta as i128,
            SeekFrom::End(delta) => self.size as i128 + delta as i128,
        };
        if new_pos < 0 {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "seek before start"));
        }
        self.pos = new_pos.min(self.size as i128) as u64;
        Ok(self.pos)
    }
}
