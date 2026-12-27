//! What the shell and this program say to each other, over the socket pair the
//! shell started it with: a line of text a packet, pictures as sealed memory files beside it. The files are read
//! and written with ordinary file calls, never mapped: nothing the other side does to one can crash us.
//!
//! A screenshot's jobs (still.rs) are one packet each way. Scroll capture (glue/scroll_capture_glue.cpp) is a talk.
//! From the shell:
//!
//! - `start WINDOW X Y SCALE CAP HERE DEBUG W H` + picture (the window as it is) [+ a folder for every picture
//!   measured, DEBUG 1]
//! - `lifted`: the scroll went and the fingers are off; `refused`: it didn't go (locked, or a button held)
//! - `damage N x y w h ...`: what was drawn since the last answer or the lift (window-local logical px)
//! - `picture W H` + picture; `nopicture`: it can't be drawn, or changed size
//! - `stop KEEP WHY`: over now (KEEP 1: what is stitched is wanted)
//!
//! To the shell:
//!
//! - `scroll X Y DX DY`: at a point of the window (logical px), then `lifted`
//! - `damage`, `picture`: asks for one
//! - `status TEXT`; `log TEXT`
//! - `view TILES W H STRIDE` [+ picture: another file than before]: what is stitched so far
//! - `done KEEP TILES W H STRIDE BACKX BACKY X Y WHY` [+ picture, json]: the last packet. BACK: the scroll that
//!   takes the window back to where it was

use std::fs::File;
use std::io;
use std::mem::MaybeUninit;
use std::os::fd::{AsFd, BorrowedFd, OwnedFd};
use std::os::unix::fs::FileExt;
use std::time::{Duration, Instant};

use rustix::event::{poll, PollFd, PollFlags, Timespec};
use rustix::fs::{fcntl_add_seals, memfd_create, MemfdFlags, SealFlags};
use rustix::io::{Errno, IoSlice, IoSliceMut};
use rustix::net::{recvmsg, sendmsg, RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags, ReturnFlags, SendAncillaryBuffer, SendAncillaryMessage, SendFlags};

use crate::image::{Image, Rect};

/// The longest packet either side sends.
const PACKET: usize = 16 << 10;
/// The most files beside one.
const FILES: usize = 4;
/// A picture's longest side: more is nonsense.
pub const SIDE: i32 = 1 << 18;

/// Why the talk is over.
#[derive(Debug)]
pub enum Over {
    /// The shell says so.
    Stop { keep: bool, why: String },
    /// The shell is gone, or something is broken: nobody to tell.
    Gone(String),
}

impl From<io::Error> for Over {
    fn from(e: io::Error) -> Over {
        Over::Gone(e.to_string())
    }
}
impl From<Errno> for Over {
    fn from(e: Errno) -> Over {
        Over::Gone(io::Error::from(e).to_string())
    }
}

fn nonsense(line: &str) -> Over {
    Over::Gone(format!("the shell said {line:?}"))
}

/// One packet from the shell, as words.
pub struct Said {
    line: String,
    pub files: Vec<File>,
}

impl Said {
    pub fn what(&self) -> &str {
        self.line.split(' ').next().unwrap_or("")
    }
    /// The words after the first, each as a T; all of them, or it's nonsense.
    pub fn numbers<T: std::str::FromStr>(&self) -> Result<Vec<T>, Over> {
        self.line.split(' ').skip(1).map(|w| w.parse().map_err(|_| nonsense(&self.line))).collect()
    }
    pub fn word<T: std::str::FromStr>(&self, i: usize) -> Option<T> {
        self.line.split(' ').nth(i)?.parse().ok()
    }
    /// Everything after the first `n` words.
    pub fn rest(&self, n: usize) -> &str {
        self.line.splitn(n + 1, ' ').nth(n).unwrap_or("")
    }
    /// The picture beside it.
    pub fn picture(&self, w: i32, h: i32) -> Result<Image, Over> {
        let Some(file) = self.files.first().filter(|_| (1..=SIDE).contains(&w) && (1..=SIDE).contains(&h)) else {
            return Err(nonsense(&self.line));
        };
        let mut img = Image::new(w, h);
        file.read_exact_at(&mut img.px, 0)?;
        Ok(img)
    }
}

pub struct Wire {
    fd: OwnedFd,
}

impl Wire {
    pub fn new(fd: OwnedFd) -> Wire {
        Wire { fd }
    }
    pub fn say(&self, line: &str, files: &[&File]) -> Result<(), Over> {
        let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(FILES))];
        let mut control = SendAncillaryBuffer::new(&mut space);
        let fds: Vec<_> = files.iter().map(|f| f.as_fd()).collect();
        if !fds.is_empty() && !control.push(SendAncillaryMessage::ScmRights(&fds)) {
            return Err(Over::Gone("too many files for a packet".into()));
        }
        // A line that says more than fits is cut (a log line's names, never numbers).
        let line = &line.as_bytes()[..line.len().min(PACKET)];
        loop {
            match sendmsg(&self.fd, &[IoSlice::new(line)], &mut control, SendFlags::NOSIGNAL) {
                Err(Errno::INTR) => continue,
                r => return Ok(r.map(drop)?),
            }
        }
    }
    /// The next packet; None: none came until then.
    fn hear(&self, until: Option<Instant>) -> Result<Option<Said>, Over> {
        loop {
            let left = until.map(|t| t.saturating_duration_since(Instant::now()));
            let left = left.map(|d| Timespec { tv_sec: d.as_secs() as _, tv_nsec: d.subsec_nanos() as _ });
            match poll(&mut [PollFd::new(&self.fd, PollFlags::IN)], left.as_ref()) {
                Err(Errno::INTR) => continue,
                Err(e) => return Err(e.into()),
                Ok(0) => return Ok(None),
                Ok(_) => break,
            }
        }
        let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(FILES))];
        let mut control = RecvAncillaryBuffer::new(&mut space);
        let mut buf = vec![0u8; PACKET];
        let got = recvmsg(&self.fd, &mut [IoSliceMut::new(&mut buf)], &mut control, RecvFlags::CMSG_CLOEXEC)?;
        if got.bytes == 0 {
            return Err(Over::Gone("the shell is gone".into()));
        }
        if got.flags.intersects(ReturnFlags::TRUNC | ReturnFlags::CTRUNC) {
            return Err(Over::Gone("a packet that was cut".into()));
        }
        let mut files = Vec::new();
        for m in control.drain() {
            if let RecvAncillaryMessage::ScmRights(fds) = m {
                files.extend(fds.map(File::from));
            }
        }
        buf.truncate(got.bytes);
        let line = String::from_utf8(buf).map_err(|_| Over::Gone("a packet that is no text".into()))?;
        if let Some(rest) = line.strip_prefix("stop ") {
            let (keep, why) = rest.split_once(' ').unwrap_or((rest, ""));
            return Err(Over::Stop { keep: keep == "1", why: why.into() });
        }
        Ok(Some(Said { line, files }))
    }
    /// To poll beside other things.
    pub fn as_fd(&self) -> BorrowedFd<'_> {
        self.fd.as_fd()
    }
    /// The next packet.
    pub fn wait(&self) -> Result<Said, Over> {
        loop {
            if let Some(s) = self.hear(None)? {
                return Ok(s);
            }
        }
    }
    /// A rest, unless the shell stops it.
    pub fn rest(&self, d: Duration) -> Result<(), Over> {
        match self.hear(Some(Instant::now() + d))? {
            None => Ok(()),
            Some(s) => Err(nonsense(&s.line)), // nothing was asked
        }
    }
    /// Asks for what was drawn since the last time.
    pub fn damage(&self) -> Result<Vec<Rect>, Over> {
        self.say("damage", &[])?;
        let s = self.wait()?;
        if s.what() != "damage" {
            return Err(nonsense(&s.line));
        }
        let n: Vec<i32> = s.numbers()?;
        Ok(n[1.min(n.len())..].chunks_exact(4).map(|r| Rect::new(r[0], r[1], r[2], r[3])).collect())
    }
    /// Asks for the window's picture. None: it can't be drawn, or changed size.
    pub fn picture(&self) -> Result<Option<Image>, Over> {
        self.say("picture", &[])?;
        let s = self.wait()?;
        match s.what() {
            "nopicture" => Ok(None),
            "picture" => match s.numbers()?[..] {
                [w, h] => s.picture(w, h).map(Some),
                _ => Err(nonsense(&s.line)),
            },
            _ => Err(nonsense(&s.line)),
        }
    }
}

/// A file in memory that the shell gets: it can grow, never shrink (sealed so: the shell maps it).
pub struct Sheet {
    pub file: File,
    len: u64,
}

impl Sheet {
    pub fn new() -> Result<Sheet, Over> {
        let fd = memfd_create("stillwater-capture", MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING)?;
        fcntl_add_seals(&fd, SealFlags::SHRINK)?;
        Ok(Sheet { file: fd.into(), len: 0 })
    }
    pub fn with(px: &[u8]) -> Result<Sheet, Over> {
        let mut s = Sheet::new()?;
        s.reach(px.len() as u64)?;
        s.put(px, 0)?;
        Ok(s)
    }
    /// At least this long.
    pub fn reach(&mut self, len: u64) -> Result<(), Over> {
        if len > self.len {
            self.file.set_len(len)?;
            self.len = len;
        }
        Ok(())
    }
    pub fn put(&self, px: &[u8], at: u64) -> Result<(), Over> {
        Ok(self.file.write_all_at(px, at)?)
    }
}
