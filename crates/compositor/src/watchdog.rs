//! Ends a core that has stopped answering, after writing down where it stands.
//!
//! In C terms: a second pthread. Every 5 s it writes to an eventfd that the main loop reads; a loop that turns
//! answers at once. LIMIT seconds without an answer and the main thread gets a signal whose handler prints its
//! stack (to the session's log and to `stuck.log` beside it), then the process is killed: the login screen comes back
//! instead of a machine that only the power button helps.
//!
//! A second doesn't count while the main thread waits for the disk or gets its pages back from it (a machine short of
//! memory is slow, not stuck), or when this thread was kept waiting itself. Suspend doesn't either: the clock stands.
//!
//! The stuck thread may hold any lock, malloc's too. So from the moment it is stuck, this thread allocates nothing
//! and logs nothing through tracing: only system calls and memory it had before.
//!
//! STILLWATER_WATCHDOG=SECONDS sets the limit, 0 turns it off.

use std::ffi::CString;
use std::io::Write;
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering::SeqCst};
use std::time::{Duration, Instant};

use smithay::reexports::calloop::ping::make_ping;

use crate::state::State;

const LIMIT: u32 = 15;
const EVERY: u32 = 5;

static ANSWERS: AtomicU32 = AtomicU32::new(0);
/// stuck.log while it is being written; -1: none.
static FILE: AtomicI32 = AtomicI32::new(-1);
static WRITTEN: AtomicBool = AtomicBool::new(false);

/// What a second without an answer was.
#[derive(Clone, Copy)]
struct Second {
    /// The main thread waits in the kernel for a device ("D") or is stopped ("T").
    waits: bool,
    /// Pages it had to read back from the disk, ever.
    faults: u64,
    /// This thread's own second took longer than that.
    late: bool,
}

/// Counts the seconds that say it is stuck.
#[derive(Default)]
struct Silence {
    seconds: u32,
    faults: Option<u64>,
}

impl Silence {
    fn answered(&mut self) {
        *self = Silence::default();
    }

    /// How many there are now.
    fn second(&mut self, s: Second) -> u32 {
        let reading = self.faults.replace(s.faults).is_some_and(|f| f != s.faults);
        if !(s.waits || s.late || reading) {
            self.seconds += 1;
        }
        self.seconds
    }
}

/// Once, just before the loop runs.
pub fn start(handle: &smithay::reexports::calloop::LoopHandle<'static, State>) {
    let limit = std::env::var("STILLWATER_WATCHDOG").ok().and_then(|v| v.parse().ok()).unwrap_or(LIMIT);
    if limit == 0 {
        return;
    }
    let Ok((ping, source)) = make_ping() else { return };
    if handle.insert_source(source, |_, _, _| {
        ANSWERS.fetch_add(1, SeqCst);
    }).is_err() {
        return;
    }
    let state = std::env::var("XDG_STATE_HOME").ok().filter(|d| !d.is_empty()).or_else(|| std::env::var("HOME").ok().map(|h| h + "/.local/state"));
    let file = state.and_then(|d| CString::new(d + "/stillwater-core/stuck.log").ok());
    let main = unsafe { libc::getpid() };
    let signal = libc::SIGRTMIN() + 7;
    unsafe {
        // (The first call loads libgcc, which allocates: not in the handler.)
        let mut warm = [std::ptr::null_mut(); 4];
        libc::backtrace(warm.as_mut_ptr(), 4);
        let mut act: libc::sigaction = std::mem::zeroed();
        act.sa_sigaction = where_it_stands as extern "C" fn(libc::c_int) as usize;
        act.sa_flags = libc::SA_RESTART;
        libc::sigaction(signal, &act, std::ptr::null_mut());
    }
    let run = move || {
        let mut silence = Silence::default();
        let mut asked = ANSWERS.load(SeqCst);
        ping.ping();
        // Not before its first turn: shaders are compiled until then.
        while ANSWERS.load(SeqCst) == asked {
            std::thread::sleep(Duration::from_secs(1));
        }
        loop {
            std::thread::sleep(Duration::from_secs(EVERY.min(limit) as u64));
            asked = ANSWERS.load(SeqCst);
            ping.ping();
            silence.answered();
            loop {
                let t = Instant::now();
                std::thread::sleep(Duration::from_secs(1));
                if ANSWERS.load(SeqCst) != asked {
                    break;
                }
                let late = t.elapsed() > Duration::from_millis(1500);
                let (waits, faults) = main_thread(main);
                if silence.second(Second { waits, faults, late }) >= limit {
                    end(main, signal, file.as_ref(), limit);
                }
            }
        }
    };
    if std::thread::Builder::new().name("watchdog".into()).spawn(run).is_err() {
        tracing::warn!("no watchdog: its thread didn't start");
    }
}

/// /proc/self/task/TID/stat: whether it waits for a device, and its major faults.
fn main_thread(tid: i32) -> (bool, u64) {
    let mut path = [0u8; 64];
    let _ = write!(&mut path[..63], "/proc/self/task/{tid}/stat");
    let mut buf = [0u8; 1024];
    let n = unsafe {
        let fd = libc::open(path.as_ptr().cast(), libc::O_RDONLY | libc::O_CLOEXEC);
        if fd < 0 {
            return (false, 0);
        }
        let n = libc::read(fd, buf.as_mut_ptr().cast(), buf.len());
        libc::close(fd);
        n
    };
    stat_line(&buf[..n.max(0) as usize])
}

fn stat_line(line: &[u8]) -> (bool, u64) {
    // The name, in brackets, may hold anything: from its last bracket on.
    let from = line.iter().rposition(|c| *c == b')').map_or(line.len(), |i| i + 1);
    let mut words = line[from..].split(|c| *c == b' ').filter(|w| !w.is_empty());
    let waits = words.next().is_some_and(|w| matches!(w, b"D" | b"T" | b"t"));
    let faults = words.nth(8).and_then(|w| std::str::from_utf8(w).ok()?.parse().ok()).unwrap_or(0);
    (waits, faults)
}

fn say(bytes: &[u8]) {
    for fd in [2, FILE.load(SeqCst)] {
        if fd >= 0 {
            unsafe { libc::write(fd, bytes.as_ptr().cast(), bytes.len()) };
        }
    }
}

/// write!() straight to both, without a buffer of its own.
struct Both;
impl Write for Both {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        say(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn end(main: i32, signal: i32, file: Option<&CString>, limit: u32) -> ! {
    unsafe {
        if let Some(f) = file {
            let fd = libc::open(f.as_ptr(), libc::O_WRONLY | libc::O_CREAT | libc::O_APPEND | libc::O_CLOEXEC, 0o600);
            if fd >= 0 && libc::lseek(fd, 0, libc::SEEK_END) > 512 * 1024 {
                libc::ftruncate(fd, 0);
            }
            FILE.store(fd, SeqCst);
        }
        crate::crash::tell("hang");
        let now = libc::time(std::ptr::null_mut());
        let mut tm: libc::tm = std::mem::zeroed();
        libc::gmtime_r(&now, &mut tm);
        let _ = writeln!(
            Both,
            "\nwatchdog: {}-{:02}-{:02}T{:02}:{:02}:{:02}Z: the core didn't answer for {limit} s; it is ended. Where it stood:",
            tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec
        );
        libc::syscall(libc::SYS_tgkill, main, main, signal);
        for _ in 0..50 {
            if WRITTEN.load(SeqCst) {
                break;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        libc::kill(main, libc::SIGKILL);
        loop {
            libc::pause();
        }
    }
}

/// On the stuck thread.
extern "C" fn where_it_stands(_: libc::c_int) {
    let mut at = [std::ptr::null_mut(); 64];
    unsafe {
        let n = libc::backtrace(at.as_mut_ptr(), 64);
        for fd in [2, FILE.load(SeqCst)] {
            if fd >= 0 {
                libc::backtrace_symbols_fd(at.as_ptr(), n, fd); // addresses: allocates nothing
            }
        }
    }
    // With names. This allocates: was it stuck in malloc, the addresses above are what there is.
    let _ = writeln!(Both, "{}", std::backtrace::Backtrace::force_capture());
    WRITTEN.store(true, SeqCst);
}

/// MYSHELL_CORE_HEADLESS_STUCK=FILE (headless runs only): once FILE is there the main thread gets stuck as it says.
pub fn test_stuck() {
    static NAPPED: AtomicBool = AtomicBool::new(false);
    let Some(file) = stillwater_common::ipc::env_var("HEADLESS_STUCK") else { return };
    match std::fs::read_to_string(file).as_deref().map(str::trim) {
        Ok("lock") => stuck_on_a_lock(),
        Ok("spin") => loop {
            std::hint::spin_loop();
        },
        Ok("nap") if !NAPPED.swap(true, SeqCst) => std::thread::sleep(Duration::from_millis(2500)),
        _ => {}
    }
}

/// As on 24 December 2026: a lock taken twice.
#[inline(never)]
fn stuck_on_a_lock() {
    let m = std::sync::Mutex::new(0);
    let _a = m.lock();
    let _b = m.lock();
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_silence_counts() {
        let quiet = Second { waits: false, faults: 7, late: false };
        let mut s = Silence::default();
        assert_eq!((1..=3).map(|_| s.second(quiet)).collect::<Vec<_>>(), [1, 2, 3]);
        assert_eq!(s.second(Second { waits: true, ..quiet }), 3);
        assert_eq!(s.second(Second { late: true, ..quiet }), 3);
        assert_eq!(s.second(Second { faults: 9, ..quiet }), 3); // it read pages back
        assert_eq!(s.second(Second { faults: 9, ..quiet }), 4);
        s.answered();
        assert_eq!(s.second(quiet), 1);
    }

    #[test]
    fn stat() {
        assert_eq!(stat_line(b"12 (a) D) x) S 1 2 3 0 -1 4194560 100 0 42 0 9 9"), (false, 42));
        assert_eq!(stat_line(b"12 (core) D 1 2 3 0 -1 4194560 100 0 5 0"), (true, 5));
        assert_eq!(stat_line(b""), (false, 0));
        assert!(!main_thread(unsafe { libc::getpid() }).0);
    }
}
