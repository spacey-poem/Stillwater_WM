//! A recording: the core starts this program with the region's frames on its standard input (crates/compositor/src/record.rs: raw RGBA, no
//! times), and it is ffmpeg that takes them from there and packs them: H.264 has no encoder in Rust that is fast enough. What is
//! here is all around it: which of its encoders, the file, its end.
//!
//! - `encoders`: the one to use, printed; nothing and 1 when there is none
//! - `record ENCODER W H FPS SOUND FOLDER STAMP NAME`: into FOLDER/NAME's/STAMP.mp4 (still.rs: folder_name). SOUND 1: with what is playing.
//!   Prints `file PATH` as it begins, then `saved PATH` or `failed WHY`. ffmpeg gets no name of ours, only the open file
//!
//! It ends when the frames do (the core closes the pipe). An ffmpeg that doesn't finish its file then is asked: SIGINT after 4 s (it
//! finishes it too), SIGTERM after 8, and is killed after 16.

use std::ffi::{OsStr, OsString};
use std::fs::File;
use std::io::{self, Read, Write};
use std::os::fd::AsFd;
use std::path::Path;
use std::process::{Command, ExitCode, Stdio};
use std::time::{Duration, Instant};

use rustix::event::{poll, PollFd, PollFlags, Timespec};
use rustix::process::{pidfd_open, pidfd_send_signal, Pid, PidfdFlags, Signal};

use crate::still::{folder_in, folder_name, last_line, new_file, plain};

/// ffmpeg's encoders, the best first.
const ENCODERS: [&str; 4] = ["libx264", "libopenh264", "h264_vaapi", "mpeg4"];
/// After the end of the frames.
const ASKED: [(Duration, Signal); 3] = [(Duration::from_secs(4), Signal::INT), (Duration::from_secs(8), Signal::TERM), (Duration::from_secs(16), Signal::KILL)];

pub fn encoder_in(list: &str) -> Option<&'static str> {
    ENCODERS.into_iter().find(|e| list.lines().any(|l| l.split_whitespace().nth(1) == Some(e)))
}

/// ffmpeg's arguments: `w` x `h` frames from its standard input, the video to its standard output (a file).
pub fn arguments(encoder: &str, w: u32, h: u32, fps: u32, sound: bool) -> Vec<String> {
    let mut a: Vec<String> = Vec::new();
    let mut add = |s: &str| a.extend(s.split(' ').map(String::from));
    add("-hide_banner -nostdin -loglevel error -y");
    add(&format!("-thread_queue_size 64 -f rawvideo -pixel_format rgba -video_size {w}x{h} -framerate {fps} -use_wallclock_as_timestamps 1 -i pipe:0"));
    if sound {
        // PulseAudio's (and pipewire-pulse's) name for the default output's monitor: what's playing, following
        // headphones or speakers. -shortest: the video's end is the end.
        add("-thread_queue_size 1024 -f pulse -i @DEFAULT_MONITOR@ -map 0:v -map 1:a -shortest");
    }
    // 4:2:0 wants even sizes: at a fractional scale an even logical size can be odd in px.
    let pad = "pad=ceil(iw/2)*2:ceil(ih/2)*2";
    match encoder {
        "h264_vaapi" => add(&format!("-vaapi_device /dev/dri/renderD128 -vf {pad},format=nv12,hwupload -c:v h264_vaapi")),
        "libx264" => add(&format!("-vf {pad},format=yuv420p -c:v libx264 -preset veryfast -crf 23")),
        "libopenh264" => add(&format!("-vf {pad},format=yuv420p -c:v libopenh264 -b:v 8M")),
        _ => add(&format!("-vf {pad},format=yuv420p -c:v mpeg4 -q:v 3")),
    }
    add(&format!("-fps_mode cfr -r {fps}"));
    if sound {
        add("-c:a aac -b:a 160k");
    }
    // The file by its descriptor, which can be sought in as a pipe can't (the index goes to the front last).
    add("-movflags +faststart -f mp4 /proc/self/fd/1");
    a
}

fn say(what: &str, path: &Path) -> io::Result<()> {
    let mut out = io::stdout().lock();
    out.write_all(what.as_bytes())?;
    out.write_all(b" ")?;
    out.write_all(path.as_os_str().as_encoded_bytes())?;
    out.write_all(b"\n")?;
    out.flush()
}

fn no_sense() -> io::Error {
    io::Error::other("a recording that makes no sense")
}

fn record(args: &[OsString]) -> io::Result<()> {
    let [encoder, w, h, fps, sound, folder, stamp, name] = args else { return Err(no_sense()) };
    let number = |s: &OsStr, most: u32| s.to_str().and_then(|s| s.parse::<u32>().ok()).filter(|n| (1..=most).contains(n)).ok_or_else(no_sense);
    let encoder = ENCODERS.into_iter().find(|e| *encoder == **e).ok_or_else(no_sense)?;
    let (w, h, fps) = (number(w, 1 << 16)?, number(h, 1 << 16)?, number(fps, 240)?);
    let stamp = stamp.to_str().filter(|s| plain(s)).ok_or_else(no_sense)?;
    std::fs::create_dir_all(folder)?;
    let app = folder_name(&name.to_string_lossy());
    let dir = folder_in(File::open(folder)?.as_fd(), &app)?;
    let (file, stem) = new_file(dir.as_fd(), stamp, "mp4")?;
    let path = Path::new(folder).join(app).join(stem + ".mp4");
    say("file", &path)?;
    let done = pack(&arguments(encoder, w, h, fps, sound == "1"), &file);
    let empty = file.metadata()?.len() == 0;
    match done {
        Ok(()) if !empty => say("saved", &path),
        r => {
            if empty {
                std::fs::remove_file(&path).ok();
            }
            Err(r.err().unwrap_or_else(|| io::Error::other("ffmpeg wrote nothing")))
        }
    }
}

/// ffmpeg from the first frame to the end of its file.
fn pack(args: &[String], file: &File) -> io::Result<()> {
    let mut child = match Command::new("ffmpeg").args(args).stdin(Stdio::inherit()).stdout(file.try_clone()?).stderr(Stdio::piped()).spawn() {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Err(io::Error::other("ffmpeg is not installed")),
        r => r?,
    };
    // What it complains, the end of it.
    let mut complaints = child.stderr.take().ok_or_else(no_sense)?;
    let said = std::thread::spawn(move || {
        let (mut all, mut some) = (Vec::new(), [0; 4096]);
        while let Ok(n @ 1..) = complaints.read(&mut some) {
            all.extend_from_slice(&some[..n]);
            let more = all.len().saturating_sub(16 << 10);
            all.drain(..more);
        }
        all
    });
    let pid = Pid::from_raw(child.id() as i32).ok_or_else(no_sense)?;
    let process = pidfd_open(pid, PidfdFlags::empty())?;
    let frames = io::stdin();
    let mut over: Option<Instant> = None; // when the frames ended
    let mut asked = 0;
    let status = loop {
        if let Some(status) = child.try_wait()? {
            break status;
        }
        let mut fds = vec![PollFd::new(&process, PollFlags::IN)];
        let mut wait = None;
        if let Some(t) = over {
            if let Some(&(after, signal)) = ASKED.get(asked) {
                let left = after.saturating_sub(t.elapsed());
                if left.is_zero() {
                    pidfd_send_signal(&process, signal)?;
                    asked += 1;
                    continue;
                }
                wait = Some(Timespec { tv_sec: left.as_secs() as _, tv_nsec: left.subsec_nanos() as _ });
            }
        } else {
            // Its other end closed: nothing else is asked of it, the frames are ffmpeg's.
            fds.push(PollFd::new(&frames, PollFlags::empty()));
        }
        match poll(&mut fds, wait.as_ref()) {
            Err(rustix::io::Errno::INTR) => continue,
            r => r?,
        };
        if fds.get(1).is_some_and(|f| !f.revents().is_empty()) {
            over = Some(Instant::now());
        }
    };
    let said = said.join().unwrap_or_default();
    // Asked by us, it finishes its file and leaves with 255.
    if status.success() || (1..ASKED.len()).contains(&asked) {
        return Ok(());
    }
    let why = last_line(&said);
    Err(io::Error::other(if why.is_empty() { format!("ffmpeg ended with {status}") } else { why }))
}

pub fn main(job: &OsStr, args: &[OsString]) -> ExitCode {
    if job == "encoders" {
        let list = Command::new("ffmpeg").args(["-hide_banner", "-encoders"]).stdin(Stdio::null()).stderr(Stdio::null()).output();
        let list = list.map(|o| String::from_utf8_lossy(&o.stdout).into_owned()).unwrap_or_default();
        return match encoder_in(&list) {
            Some(e) => {
                println!("{e}");
                ExitCode::SUCCESS
            }
            None => ExitCode::FAILURE,
        };
    }
    if job != "record" {
        eprintln!("stillwater-capture: the screenshot tool's process; the shell starts it (there is nothing to run by hand)");
        return ExitCode::from(2);
    }
    match record(args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            println!("failed {e}");
            ExitCode::FAILURE
        }
    }
}
