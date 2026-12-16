//! The plugin's recordings (ms_host.record_start): the frames of a region of
//! the primary output, written raw to an encoder process's stdin. The plugin
//! picks the encoder and the file (its command line); the core spawns it with
//! a pipe on stdin, so a recording is one of the plugin's processes
//! (process_exit when it ends, replayed by its tag after a reload).
//!
//! Frames: RGBA (DRM ABGR8888 bytes), premultiplied, rows top first, w*4
//! bytes each, back to back (ffmpeg's `-f rawvideo -pixel_format rgba`).
//! They come with no timestamps: the encoder stamps them as they arrive
//! (`-use_wallclock_as_timestamps 1`). A frame is read back after an output
//! frame that changed something, at most `fps` a second (screencopy.rs
//! `serve_plugin`); while nothing changes the writer sends the last frame
//! again every KEEPALIVE, so the encoder's constant-rate output keeps real
//! time. Stopping sends the last frame once more and closes the pipe: the
//! encoder sees the end and finishes its file.
//!
//! The writing is a thread of its own per recording (a frame is megabytes; a
//! slow encoder must never stall the compositor). It holds one frame: a new
//! one replaces one not yet written (dropped, not queued).

use std::os::fd::{AsRawFd, RawFd};
use std::process::ChildStdin;
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use smithay::output::Output;
use smithay::utils::{Physical, Rectangle};

use crate::plugin::abi::Handle;

/// How often the last frame goes again while nothing changes.
const KEEPALIVE: Duration = Duration::from_millis(250);
/// An encoder that takes nothing for this long while stopping is given up on.
const STALL_LIMIT: Duration = Duration::from_secs(3);

#[derive(Default)]
struct Slot {
    frame: Option<Arc<Vec<u8>>>,
    fresh: bool,
    stop: bool,
    ended: bool,
}

struct Shared {
    slot: Mutex<Slot>,
    cv: Condvar,
}

pub struct Recording {
    pub handle: Handle,
    pub output: Output,
    /// Output-local physical px.
    pub region: Rectangle<i32, Physical>,
    pub cursor: bool,
    interval: Duration,
    last: Option<Duration>,
    /// A change came while the rate held it back: read back once it allows.
    pub owed: bool,
    /// A redraw is scheduled for what's owed.
    pub wake_pending: bool,
    shared: Arc<Shared>,
    thread: Option<JoinHandle<()>>,
}

impl Recording {
    pub fn start(handle: Handle, output: Output, region: Rectangle<i32, Physical>, cursor: bool, fps: u32, stdin: ChildStdin) -> Recording {
        let shared = Arc::new(Shared { slot: Mutex::new(Slot::default()), cv: Condvar::new() });
        let s = shared.clone();
        let thread = std::thread::Builder::new()
            .name("record".into())
            .spawn(move || write_frames(s, stdin))
            .ok();
        Recording {
            handle,
            output,
            region,
            cursor,
            interval: Duration::from_secs_f64(1.0 / fps.clamp(1, 120) as f64),
            last: None,
            owed: false,
            wake_pending: false,
            shared,
            thread,
        }
    }

    /// May a frame be read back at `now` (the rate allows it)?
    pub fn due(&self, now: Duration) -> bool {
        self.last.is_none_or(|l| now.saturating_sub(l) >= self.interval)
    }

    /// No frame read back yet (the first comes on any output frame).
    pub fn first_pending(&self) -> bool {
        self.last.is_none()
    }

    /// How long until it may.
    pub fn wait(&self, now: Duration) -> Duration {
        self.last.map_or(Duration::ZERO, |l| (l + self.interval).saturating_sub(now))
    }

    /// A frame read back at `now`, for the writer.
    pub fn push(&mut self, frame: Vec<u8>, now: Duration) {
        self.last = Some(now);
        self.owed = false;
        let mut s = self.shared.slot.lock().unwrap();
        s.frame = Some(Arc::new(frame));
        s.fresh = true;
        self.shared.cv.notify_one();
    }

    /// The encoder went away (the pipe broke): nothing more to write.
    pub fn ended(&self) -> bool {
        self.shared.slot.lock().unwrap().ended
    }

    /// The last frame once more, then the pipe closes. Returns at once.
    pub fn stop(&mut self) {
        let mut s = self.shared.slot.lock().unwrap();
        s.stop = true;
        self.shared.cv.notify_one();
    }

    /// Stops and waits for the writer to close the pipe (the compositor quitting).
    pub fn finish(&mut self) {
        self.stop();
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

impl Drop for Recording {
    fn drop(&mut self) {
        // The writer finishes on its own (at most STALL_LIMIT with a stuck encoder).
        self.stop();
    }
}

fn write_frames(shared: Arc<Shared>, stdin: ChildStdin) {
    let fd = stdin.as_raw_fd();
    // Safety: our own pipe end; non-blocking so a stuck encoder can be given up on.
    unsafe {
        let fl = libc::fcntl(fd, libc::F_GETFL);
        libc::fcntl(fd, libc::F_SETFL, fl | libc::O_NONBLOCK);
    }
    loop {
        let (frame, stopping) = {
            let mut s = shared.slot.lock().unwrap();
            if !s.fresh && !s.stop {
                s = shared.cv.wait_timeout(s, KEEPALIVE).unwrap().0;
            }
            s.fresh = false;
            (s.frame.clone(), s.stop)
        };
        if let Some(f) = frame {
            if !write_all(fd, &f, &shared) {
                shared.slot.lock().unwrap().ended = true;
                return;
            }
        }
        if stopping {
            break;
        }
    }
    shared.slot.lock().unwrap().ended = true;
    drop(stdin);  // the end: the encoder finishes its file
}

/// The whole frame, or false: the pipe broke, or the encoder stalled while stopping.
fn write_all(fd: RawFd, mut buf: &[u8], shared: &Shared) -> bool {
    let mut stalled: Option<Instant> = None;
    while !buf.is_empty() {
        // Safety: writing our buffer to our fd.
        let n = unsafe { libc::write(fd, buf.as_ptr() as *const libc::c_void, buf.len()) };
        if n > 0 {
            buf = &buf[n as usize..];
            stalled = None;
            continue;
        }
        let err = std::io::Error::last_os_error().raw_os_error().unwrap_or(0);
        if n < 0 && err == libc::EINTR {
            continue;
        }
        if n < 0 && err == libc::EAGAIN {
            let since = *stalled.get_or_insert_with(Instant::now);
            if shared.slot.lock().unwrap().stop && since.elapsed() > STALL_LIMIT {
                return false;
            }
            let mut p = libc::pollfd { fd, events: libc::POLLOUT, revents: 0 };
            // Safety: one pollfd of ours.
            unsafe { libc::poll(&mut p, 1, 200) };
            continue;
        }
        return false;  // EPIPE (SIGPIPE is ignored in Rust programs) or worse
    }
    true
}
