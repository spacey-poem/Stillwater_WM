//! Shut off: this program draws, for people who haven't signed in yet too, from files that others wrote. All it needs comes
//! through its socket, open, so it has no files, no network, no other program and nobody to signal.

use std::collections::BTreeMap;

use landlock::{Access, AccessFs, Ruleset, RulesetAttr, ABI};
use seccompiler::{apply_filter, BpfProgram, SeccompAction, SeccompCmpArgLen, SeccompCmpOp, SeccompCondition, SeccompFilter, SeccompRule};

/// All it may ask the kernel for; anything else is refused.
const CALLS: &[libc::c_long] = &[
    libc::SYS_read, libc::SYS_write, libc::SYS_pread64, libc::SYS_pwrite64, libc::SYS_close, libc::SYS_fstat, libc::SYS_statx, libc::SYS_lseek,
    libc::SYS_mmap, libc::SYS_munmap, libc::SYS_mremap, libc::SYS_mprotect, libc::SYS_madvise, libc::SYS_brk,
    libc::SYS_futex, libc::SYS_clone3, libc::SYS_set_robust_list, libc::SYS_rseq, libc::SYS_sched_getaffinity, libc::SYS_sched_yield,
    libc::SYS_rt_sigaction, libc::SYS_rt_sigprocmask, libc::SYS_rt_sigreturn, libc::SYS_sigaltstack, libc::SYS_restart_syscall,
    libc::SYS_ppoll, libc::SYS_recvmsg, libc::SYS_sendmsg, libc::SYS_memfd_create, libc::SYS_ftruncate, libc::SYS_fcntl,
    libc::SYS_clock_gettime, libc::SYS_clock_nanosleep, libc::SYS_nanosleep, libc::SYS_getrandom, libc::SYS_gettid, libc::SYS_getpid,
    libc::SYS_exit, libc::SYS_exit_group,
    #[cfg(target_arch = "x86_64")]
    libc::SYS_poll,
];

pub fn confine() -> Result<(), String> {
    // Not one file: no rule is added. (An old kernel has fewer things to forbid, or none; the calls below are for all.)
    let files = || -> Result<(), landlock::RulesetError> { Ruleset::default().handle_access(AccessFs::from_all(ABI::V3))?.create()?.restrict_self().map(|_| ()) };
    files().map_err(|e| format!("landlock: {e}"))?;

    let arch = std::env::consts::ARCH.try_into().map_err(|_| "no list of system calls for this machine")?;
    let own = std::process::id() as u64;
    let only = |arg: u8, op: SeccompCmpOp, v: u64| -> Result<Vec<SeccompRule>, seccompiler::BackendError> {
        Ok(vec![SeccompRule::new(vec![SeccompCondition::new(arg, SeccompCmpArgLen::Qword, op, v)?])?])
    };
    let make = || -> Result<[BpfProgram; 2], seccompiler::BackendError> {
        let mut may: BTreeMap<i64, Vec<SeccompRule>> = CALLS.iter().map(|n| (*n, Vec::new())).collect();
        // Threads, no processes; a signal to itself only (abort).
        let thread = libc::CLONE_THREAD as u64;
        may.insert(libc::SYS_clone, only(0, SeccompCmpOp::MaskedEq(thread), thread)?);
        may.insert(libc::SYS_tgkill, only(0, SeccompCmpOp::Eq, own)?);
        // (A thread's name.)
        may.insert(libc::SYS_prctl, only(0, SeccompCmpOp::Eq, libc::PR_SET_NAME as u64)?);
        let no = SeccompAction::Errno(libc::EPERM as u32);
        // clone3 keeps its flags in memory, where they can't be looked at: "not there", and the C library takes clone.
        let gone = SeccompFilter::new([(libc::SYS_clone3, Vec::new())].into(), SeccompAction::Allow, SeccompAction::Errno(libc::ENOSYS as u32), arch)?;
        let list = SeccompFilter::new(may, no, SeccompAction::Allow, arch)?;
        Ok([gone.try_into()?, list.try_into()?])
    };
    let [gone, list] = make().map_err(|e| format!("seccomp: {e}"))?;
    // The list last: with it on, no more of these are taken.
    for f in [gone, list] {
        apply_filter(&f).map_err(|e| format!("seccomp: {e}"))?;
    }
    Ok(())
}

/// What still works, tried (`--check-confined`, tests/confined.rs): the names of what does and shouldn't.
pub fn leaks() -> Vec<&'static str> {
    use rustix::net::{socket, AddressFamily, SocketType};
    let mut out = Vec::new();
    let mut no = |what, works: bool| {
        if works {
            out.push(what);
        }
    };
    no("reading /etc/passwd", std::fs::read("/etc/passwd").is_ok());
    no("reading /proc", std::fs::read("/proc/self/status").is_ok());
    no("listing /", std::fs::read_dir("/").is_ok());
    no("writing /tmp", std::fs::write("/tmp/stillwater-lock-view-leak", "x").is_ok());
    no("a network socket", socket(AddressFamily::INET, SocketType::STREAM, None).is_ok());
    no("a local socket", socket(AddressFamily::UNIX, SocketType::STREAM, None).is_ok());
    no("starting a program", std::process::Command::new("/bin/true").status().is_ok());
    no("signals", rustix::process::getppid().is_some_and(|p| rustix::process::test_kill_process(p).is_ok()));
    // And what it needs does.
    no("(no threads)", std::thread::Builder::new().spawn(|| ()).map(|t| t.join().is_err()).unwrap_or(true));
    out
}
