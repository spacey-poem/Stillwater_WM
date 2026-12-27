//! stillwater-pictures: the pictures the shell shows, decoded outside it: icons, covers, thumbnails, what was copied, what a
//! plugin brings. They come from anyone, and a decoder is where a crafted one does its harm; the shell draws password prompts.
//! So it hands the file over and gets pixels back, or nothing.
//!
//! Its standard input is a socket (SOCK_SEQPACKET) from who started it (plugin/stillwater/glue/picture_program.cpp), a packet each way:
//!
//! - `decode SQUARE MOST` + the file, open: decode.rs says what the two are
//! - `picture W H` + a sealed memory file of premultiplied RGBA; or `failed WHY`
//!
//! One after another, until the socket closes. No `unsafe` here; it opens no file, and its memory has a limit.
#![forbid(unsafe_code)]

mod decode;
#[cfg(test)]
mod tests;

use std::fs::File;
use std::io;
use std::mem::MaybeUninit;
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::fs::FileExt;
use std::process::ExitCode;

use rustix::fs::{fcntl_add_seals, memfd_create, MemfdFlags, SealFlags};
use rustix::io::{Errno, IoSlice, IoSliceMut};
use rustix::net::{recvmsg, sendmsg, RecvAncillaryBuffer, RecvAncillaryMessage, RecvFlags, SendAncillaryBuffer, SendAncillaryMessage, SendFlags};
use rustix::process::{setrlimit, Resource, Rlimit};

use decode::{decode, Pixels, Want};

/// The largest file looked at.
const FILE: u64 = 256 << 20;
/// All it may have of memory.
const ROOM: u64 = 3 << 30;

/// The next packet: its line and its file. None: nobody is there any more.
fn hear(sock: &OwnedFd) -> io::Result<Option<(String, Option<File>)>> {
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
    let mut control = RecvAncillaryBuffer::new(&mut space);
    let mut buf = [0; 256];
    let got = loop {
        match recvmsg(sock, &mut [IoSliceMut::new(&mut buf)], &mut control, RecvFlags::CMSG_CLOEXEC) {
            Err(Errno::INTR) => continue,
            r => break r?,
        }
    };
    if got.bytes == 0 {
        return Ok(None);
    }
    let mut file = None;
    for m in control.drain() {
        if let RecvAncillaryMessage::ScmRights(fds) = m {
            file = fds.map(File::from).last();
        }
    }
    Ok(Some((String::from_utf8_lossy(&buf[..got.bytes]).into_owned(), file)))
}

fn say(sock: &OwnedFd, line: &str, file: Option<&File>) -> io::Result<()> {
    let mut space = [MaybeUninit::uninit(); rustix::cmsg_space!(ScmRights(1))];
    let mut control = SendAncillaryBuffer::new(&mut space);
    let fds: Vec<_> = file.iter().map(|f| f.as_fd()).collect();
    if !fds.is_empty() {
        control.push(SendAncillaryMessage::ScmRights(&fds));
    }
    sendmsg(sock, &[IoSlice::new(line.as_bytes())], &mut control, SendFlags::NOSIGNAL)?;
    Ok(())
}

fn work(line: &str, file: Option<File>) -> Result<Pixels, String> {
    let n: Vec<u32> = line.strip_prefix("decode ").unwrap_or("").split(' ').filter_map(|w| w.parse().ok()).collect();
    let (&[square, most], Some(file)) = (&n[..], file) else { return Err("nothing that makes sense was asked".into()) };
    let len = file.metadata().map_err(|e| e.to_string())?.len();
    if len == 0 || len > FILE {
        return Err("an empty file, or one that is too large".into());
    }
    // Read, never mapped: it may change meanwhile.
    let mut data = vec![0; len as usize];
    file.read_exact_at(&mut data, 0).map_err(|e| e.to_string())?;
    decode(&data, Want { square, most })
}

/// In a file that can't change any more: the shell maps it.
fn sheet(p: &Pixels) -> io::Result<File> {
    let file = File::from(memfd_create("stillwater-pictures", MemfdFlags::CLOEXEC | MemfdFlags::ALLOW_SEALING)?);
    file.write_all_at(&p.px, 0)?;
    fcntl_add_seals(&file, SealFlags::SHRINK | SealFlags::GROW | SealFlags::WRITE | SealFlags::SEAL)?;
    Ok(file)
}

fn serve() -> io::Result<()> {
    let sock = io::stdin().as_fd().try_clone_to_owned()?;
    setrlimit(Resource::As, Rlimit { current: Some(ROOM), maximum: Some(ROOM) })?;
    setrlimit(Resource::Core, Rlimit { current: Some(0), maximum: Some(0) })?;
    while let Some((line, file)) = hear(&sock)? {
        match work(&line, file).and_then(|p| Ok((sheet(&p).map_err(|e| e.to_string())?, p))) {
            Ok((file, p)) => say(&sock, &format!("picture {} {}", p.w, p.h), Some(&file))?,
            Err(why) => say(&sock, &format!("failed {}", why.chars().filter(|c| !c.is_control()).take(200).collect::<String>()), None)?,
        }
    }
    Ok(())
}

fn main() -> ExitCode {
    match serve() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("stillwater-pictures: {e} (the shell starts it; there is nothing to run by hand)");
            ExitCode::FAILURE
        }
    }
}
