//! What brought the core down, written down as it goes.
//!
//! In C terms: a handler for SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT, and one for Rust's own fatal errors (a panic). Each writes
//! the reason, whose request the core was at, and the stack: to the session's log and to `crash.log` in the core's state folder.
//! A hang is told the same way by the watchdog.
//!
//! One line of it goes to `crash.now` first, for the next core: `start()` takes it away and puts it in STILLWATER_LAST_CRASH,
//! where the relay finds it (plugin/split/relay.cpp) and tells the interface of whom it concerns, which shows a notification.
//! Fields, by tabs: the reason, the program's process and its account (0 and -1: none was served), its name, the request, what else
//! the core was doing.
//!
//! Who was served is no proof: a driver's fault, or memory spoilt earlier, shows up wherever the core happens to be.
//!
//! In a handler nothing may be allocated: only system calls and memory it had before. The stack's names do allocate, so they come
//! last, with an alarm set in case that never ends.

use std::ffi::CString;
use std::io::Write;
use std::os::unix::ffi::OsStrExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicPtr, AtomicU32, Ordering::SeqCst};
use std::sync::OnceLock;

pub const LAST: &str = "STILLWATER_LAST_CRASH";

/// Where it writes; both opened only when it happens.
static NOW: OnceLock<CString> = OnceLock::new();
static LOG: OnceLock<CString> = OnceLock::new();
/// crash.log while it is being written; -1: none.
static FILE: AtomicI32 = AtomicI32::new(-1);
static TOLD: AtomicBool = AtomicBool::new(false);
/// How deep in each: drawing, the interface layer's code.
static DRAWING: AtomicU32 = AtomicU32::new(0);
static INTERFACE: AtomicU32 = AtomicU32::new(0);
static STACK: AtomicPtr<libc::c_void> = AtomicPtr::new(std::ptr::null_mut());

/// While it lives the core is at that.
pub struct At(&'static AtomicU32);
pub fn drawing() -> At {
    test_crash("draw", 0);
    DRAWING.fetch_add(1, SeqCst);
    At(&DRAWING)
}
pub fn in_interface() -> At {
    INTERFACE.fetch_add(1, SeqCst);
    At(&INTERFACE)
}
impl Drop for At {
    fn drop(&mut self) {
        self.0.fetch_sub(1, SeqCst);
    }
}

/// The folder of this core's logs.
fn folder() -> Option<PathBuf> {
    let state = std::env::var_os("XDG_STATE_HOME").filter(|d| !d.is_empty()).map(PathBuf::from);
    Some(state.or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local/state")))?.join("stillwater-core"))
}

/// Once, first thing: before there are threads.
pub fn start() {
    std::env::remove_var(LAST);
    if let Some(dir) = folder() {
        let _ = std::fs::create_dir_all(&dir); // (the watchdog's stuck.log is there too)
        let now = dir.join("crash.now");
        if let Ok(line) = std::fs::read(&now) {
            let _ = std::fs::remove_file(&now);
            let line: String = String::from_utf8_lossy(&line).lines().next().unwrap_or("").chars().take(400).collect();
            if !line.is_empty() {
                std::env::set_var(LAST, line);
            }
        }
        let _ = NOW.set(CString::new(now.as_os_str().as_bytes()).unwrap_or_default());
        let _ = LOG.set(CString::new(dir.join("crash.log").as_os_str().as_bytes()).unwrap_or_default());
    }
    unsafe {
        // (The first call loads libgcc, which allocates: not in the handler.)
        let mut warm = [std::ptr::null_mut(); 4];
        libc::backtrace(warm.as_mut_ptr(), 4);
        // A stack of its own: the usual one may be what ran out.
        const SIZE: usize = 512 * 1024;
        let own = libc::mmap(std::ptr::null_mut(), SIZE, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_PRIVATE | libc::MAP_ANONYMOUS, -1, 0);
        if own != libc::MAP_FAILED {
            STACK.store(own, SeqCst);
            libc::sigaltstack(&libc::stack_t { ss_sp: own, ss_flags: 0, ss_size: SIZE }, std::ptr::null_mut());
        }
        let mut act: libc::sigaction = std::mem::zeroed();
        act.sa_sigaction = signalled as extern "C" fn(libc::c_int, *mut libc::siginfo_t, *mut libc::c_void) as usize;
        act.sa_flags = libc::SA_SIGINFO | libc::SA_ONSTACK | libc::SA_RESETHAND;
        for s in [libc::SIGSEGV, libc::SIGBUS, libc::SIGILL, libc::SIGFPE, libc::SIGABRT] {
            libc::sigaction(s, &act, std::ptr::null_mut());
        }
    }
    let usual = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        usual(info);
        // (Another thread's ends that thread, not the core.)
        if on_main() {
            tell("panic");
            stack();
        }
    }));
}

fn on_main() -> bool {
    unsafe { libc::syscall(libc::SYS_gettid) == libc::getpid() as libc::c_long }
}

extern "C" fn signalled(signal: libc::c_int, info: *mut libc::siginfo_t, _: *mut libc::c_void) {
    let name = match signal {
        libc::SIGSEGV => "segmentation fault",
        libc::SIGBUS => "bus error",
        libc::SIGILL => "illegal instruction",
        libc::SIGFPE => "arithmetic fault",
        _ => "abort",
    };
    // (A panic that can't unwind ends in an abort: it has been told.)
    if tell(name) {
        let sent = unsafe { !info.is_null() && (*info).si_code == libc::SI_USER };
        if sent && signal != libc::SIGABRT {
            let _ = writeln!(Both, "sent by process {}", unsafe { (*info).si_pid() });
        }
        stack();
    }
    // It is the signal's usual again (SA_RESETHAND) and comes once this returns.
    unsafe { libc::raise(signal) };
}

/// write!() straight to both, without a buffer of its own.
struct Both;
impl Write for Both {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        for fd in [2, FILE.load(SeqCst)] {
            if fd >= 0 {
                unsafe { libc::write(fd, b.as_ptr().cast(), b.len()) };
            }
        }
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

/// /proc/PID/comm into `to`: how long it is. A process's name for itself: no tab, line's end or the like is kept.
fn comm(pid: u32, to: &mut [u8; 16]) -> usize {
    let mut path = [0u8; 32];
    let _ = write!(&mut path[..31], "/proc/{pid}/comm");
    let n = unsafe {
        let fd = libc::open(path.as_ptr().cast(), libc::O_RDONLY | libc::O_CLOEXEC);
        if fd < 0 {
            return 0;
        }
        let n = libc::read(fd, to.as_mut_ptr().cast(), to.len());
        libc::close(fd);
        n.max(0) as usize
    };
    let n = to[..n].iter().position(|c| *c == b'\n').unwrap_or(n);
    to[..n].iter_mut().filter(|c| !(0x20..0x7f).contains(*c)).for_each(|c| *c = b'?');
    n
}

/// "between-PID": the go-between of that program (crates/between).
fn behind(name: &[u8]) -> Option<u32> {
    std::str::from_utf8(name.strip_prefix(b"between-")?).ok()?.parse().ok()
}

/// The reason and what the core is at; false: it has been told already.
pub fn tell(reason: &str) -> bool {
    if TOLD.swap(true, SeqCst) {
        return false;
    }
    let served = wayland_backend::server::serving();
    let (mut pid, uid) = served.map_or((0, -1), |s| (s.pid as u32, s.uid as i64));
    let (interface, request) = served.map_or(("", ""), |s| (s.interface, s.request));
    let dot = if served.is_some() { "." } else { "" };
    let mut name = [0u8; 16];
    let mut n = if pid > 0 { comm(pid, &mut name) } else { 0 };
    if let Some(p) = behind(&name[..n]) {
        pid = p;
        n = comm(p, &mut name);
    }
    let name = std::str::from_utf8(&name[..n]).unwrap_or("");
    let at = if INTERFACE.load(SeqCst) > 0 {
        "interface"
    } else if DRAWING.load(SeqCst) > 0 {
        "drawing"
    } else {
        ""
    };
    unsafe {
        let mut line = [0u8; 512];
        let mut left = &mut line[..];
        let _ = writeln!(left, "{reason}\t{pid}\t{uid}\t{name}\t{interface}{dot}{request}\t{at}");
        let len = 512 - left.len();
        if let Some(f) = NOW.get() {
            let fd = libc::open(f.as_ptr(), libc::O_WRONLY | libc::O_CREAT | libc::O_TRUNC | libc::O_CLOEXEC, 0o600);
            if fd >= 0 {
                libc::write(fd, line.as_ptr().cast(), len);
                libc::close(fd);
            }
        }
        if let Some(f) = LOG.get() {
            let fd = libc::open(f.as_ptr(), libc::O_WRONLY | libc::O_CREAT | libc::O_APPEND | libc::O_CLOEXEC, 0o600);
            if fd >= 0 && libc::lseek(fd, 0, libc::SEEK_END) > 512 * 1024 {
                libc::ftruncate(fd, 0);
            }
            FILE.store(fd, SeqCst);
        }
        let now = libc::time(std::ptr::null_mut());
        let mut tm: libc::tm = std::mem::zeroed();
        libc::gmtime_r(&now, &mut tm);
        let _ = writeln!(
            Both,
            "\ncrash: {}-{:02}-{:02}T{:02}:{:02}:{:02}Z: {reason}",
            tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec
        );
    }
    let _ = match served {
        Some(_) => writeln!(Both, "crash: serving {name} (process {pid}, account {uid}): {interface}.{request}"),
        None => writeln!(Both, "crash: serving nobody"),
    };
    if !at.is_empty() {
        let _ = writeln!(Both, "crash: at: {at}");
    }
    true
}

fn stack() {
    unsafe {
        // Should the names never come (it was in malloc, say), it ends all the same.
        libc::signal(libc::SIGALRM, libc::SIG_DFL);
        let mut set: libc::sigset_t = std::mem::zeroed();
        libc::sigaddset(&mut set, libc::SIGALRM);
        libc::pthread_sigmask(libc::SIG_UNBLOCK, &set, std::ptr::null_mut());
        libc::alarm(8);
        let mut at = [std::ptr::null_mut(); 64];
        let n = libc::backtrace(at.as_mut_ptr(), 64);
        for fd in [2, FILE.load(SeqCst)] {
            if fd >= 0 {
                libc::backtrace_symbols_fd(at.as_ptr(), n, fd); // addresses: allocates nothing
            }
        }
    }
    let _ = writeln!(Both, "{}", std::backtrace::Backtrace::force_capture());
}

/// MYSHELL_CORE_HEADLESS_CRASH=FILE (test runs only): once FILE says "commit segv|panic|abort" the next window's commit ends the core
/// so; "draw segv...": the next picture; "commit segv PID": that program's.
pub fn test_crash(where_: &str, pid: u32) {
    static AT: OnceLock<Option<String>> = OnceLock::new();
    let Some(file) = AT.get_or_init(|| stillwater_common::ipc::env_var("HEADLESS_CRASH")) else { return };
    let Ok(said) = std::fs::read_to_string(file) else { return };
    let mut words = said.split_whitespace();
    if words.next() != Some(where_) {
        return;
    }
    let how = words.next().unwrap_or("").to_owned();
    if words.next().is_some_and(|p| p.parse() != Ok(pid)) {
        return;
    }
    let _ = std::fs::remove_file(file);
    let _drawing = (where_ == "draw").then(|| {
        DRAWING.fetch_add(1, SeqCst);
        At(&DRAWING)
    });
    spoil(&how);
}

#[inline(never)]
fn spoil(how: &str) {
    match how {
        "panic" => panic!("told to by the test"),
        "abort" => unsafe { libc::abort() },
        _ => unsafe { std::ptr::write_volatile(std::hint::black_box(8 as *mut u32), 1) },
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn who_is_behind() {
        assert_eq!(super::behind(b"between-1234"), Some(1234));
        assert_eq!(super::behind(b"between"), None);
        assert_eq!(super::behind(b"code"), None);
    }
}
