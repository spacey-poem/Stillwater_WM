//! `stillwater-between PROGRAM [ARGUMENTS]`: the program with somebody between it and the core (docs/split-plan.md, section 18).
//!
//! The program is this process's own (same process number, so whoever started it finds it as ever); the go-between is a child of it that
//! listens on a socket of its own, which the program has as its WAYLAND_DISPLAY. Each connection of the program's has one to the core.
//! When the core goes, those stay; the next core is told of the windows from what was noted (conn.rs, again.rs). Nothing is written
//! anywhere, nothing outlives this process.

mod again;
mod conn;
mod fences;
mod tables;
mod wire;

use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::net::UnixListener;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::rc::Rc;
use std::time::{Duration, Instant};

const NAME: &str = "wayland-between-";

fn main() {
    let mut args = std::env::args_os().skip(1);
    let Some(program) = args.next() else {
        eprintln!("usage: stillwater-between PROGRAM [ARGUMENTS]");
        std::process::exit(2);
    };
    let mut command = std::process::Command::new(&program);
    command.args(args);
    match begin() {
        Ok(Some(name)) => {
            command.env("WAYLAND_DISPLAY", name).env_remove("WAYLAND_SOCKET");
        }
        Ok(None) => {}
        // Without it the program is as it always was.
        Err(e) => eprintln!("stillwater-between: {e}; {} runs without", program.to_string_lossy()),
    }
    let e = command.exec();
    eprintln!("stillwater-between: {}: {e}", program.to_string_lossy());
    std::process::exit(127);
}

/// Starts the go-between; the program's display. None: there's none to be between, or somebody is already.
fn begin() -> std::io::Result<Option<String>> {
    let (Some(dir), Some(display)) = (std::env::var_os("XDG_RUNTIME_DIR"), std::env::var_os("WAYLAND_DISPLAY")) else { return Ok(None) };
    if std::env::var_os("WAYLAND_SOCKET").is_some() || display.is_empty() {
        return Ok(None);
    }
    let core = Path::new(&dir).join(&display);
    if core.file_name().is_some_and(|n| n.to_string_lossy().starts_with(NAME)) {
        return Ok(None);
    }
    let program = std::process::id();
    let name = format!("{NAME}{program}");
    let path = Path::new(&dir).join(&name);
    let _ = std::fs::remove_file(&path); // (of an earlier process of this number: numbers are one at a time)
    let listener = UnixListener::bind(&path)?;
    listener.set_nonblocking(true)?;
    // Whoever has the writing end is the program or came of it.
    let mut ends = [0; 2];
    if unsafe { libc::pipe(ends.as_mut_ptr()) } != 0 {
        return Err(std::io::Error::last_os_error());
    }
    let (theirs, ours) = unsafe { (OwnedFd::from_raw_fd(ends[0]), OwnedFd::from_raw_fd(ends[1])) };
    match unsafe { libc::fork() } {
        -1 => {
            let _ = std::fs::remove_file(&path);
            Err(std::io::Error::last_os_error())
        }
        0 => {
            drop(ours);
            // Twice, so it's no child the program would be surprised by.
            if unsafe { libc::fork() } != 0 {
                unsafe { libc::_exit(0) };
            }
            unsafe {
                libc::setsid();
                libc::prctl(libc::PR_SET_NAME, c"between".as_ptr());
                // Every buffer's descriptor is kept here.
                let mut l: libc::rlimit = std::mem::zeroed();
                if libc::getrlimit(libc::RLIMIT_NOFILE, &mut l) == 0 {
                    l.rlim_cur = l.rlim_max.min(65536);
                    libc::setrlimit(libc::RLIMIT_NOFILE, &l);
                }
                // Not the terminal's or a pipe's reader's business.
                if let Ok(null) = std::fs::File::open("/dev/null") {
                    libc::dup2(null.as_raw_fd(), 0);
                }
                libc::dup2(2, 1);
            }
            let _ = std::env::set_current_dir("/");
            serve(listener, theirs, core, program);
            let _ = std::fs::remove_file(&path);
            std::process::exit(0);
        }
        child => {
            unsafe { libc::waitpid(child, std::ptr::null_mut(), 0) };
            std::mem::forget(ours); // it stays open in the program
            Ok(Some(name))
        }
    }
}

fn serve(listener: UnixListener, theirs: OwnedFd, core: PathBuf, program: u32) {
    let fences = Rc::new(fences::Fences::new());
    let mut conns: Vec<conn::Conn> = Vec::new();
    let mut alone: Option<Instant> = None;
    loop {
        let mut p = vec![libc::pollfd { fd: listener.as_raw_fd(), events: libc::POLLIN, revents: 0 }];
        // (once hung up it would wake us for ever)
        p.push(libc::pollfd { fd: if alone.is_some() { -1 } else { theirs.as_raw_fd() }, events: 0, revents: 0 });
        for c in &conns {
            let (a, b) = c.wants();
            p.push(libc::pollfd { fd: c.prog.sock.as_raw_fd(), events: a, revents: 0 });
            p.push(libc::pollfd { fd: c.core.as_ref().map_or(-1, |c| c.sock.as_raw_fd()), events: b, revents: 0 });
        }
        let wait = if conns.iter().any(|c| c.away()) {
            200
        } else if alone.is_some() && conns.is_empty() {
            1000
        } else {
            -1
        };
        if unsafe { libc::poll(p.as_mut_ptr(), p.len() as _, wait) } < 0 {
            continue;
        }
        if p[1].revents != 0 {
            alone = Some(Instant::now());
        }
        let mut at = 2;
        conns.retain_mut(|c| {
            at += 2;
            c.turn(p[at - 2].revents, p[at - 1].revents, &core)
        });
        while let Ok((s, _)) = listener.accept() {
            if let Ok(w) = wire::Wire::new(s) {
                let mut c = conn::Conn::new(w, fences.clone(), program);
                if c.turn(0, 0, &core) {
                    conns.push(c);
                }
            }
        }
        // Nobody left who could connect: a moment for one on its way.
        if !conns.is_empty() {
            alone = alone.map(|_| Instant::now());
        } else if alone.is_some_and(|t| t.elapsed() > Duration::from_secs(5)) {
            return;
        }
    }
}
