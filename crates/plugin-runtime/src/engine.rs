//! The process's one wasmtime engine, its deadline clock and the plugins it compiled.
//!
//! Deadlines use wasmtime's epochs: a counter a thread bumps every TICK; a store traps once the
//! counter passes the deadline set before each call. The thread only runs while some call is in
//! progress (`enter`/`leave`), so an idle session costs no wake-ups.

use std::collections::BTreeMap;
use std::os::unix::fs::MetadataExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};
use std::thread::{self, Thread};
use std::time::{Duration, Instant};

use sha2::{Digest, Sha256};
use wasmtime::component::Component;
use wasmtime::{Config, Engine, OptLevel};

pub const TICK: Duration = Duration::from_millis(2);

struct Shared {
    engine: Engine,
    active: AtomicUsize,
    ticker: Thread,
}

static SHARED: OnceLock<Shared> = OnceLock::new();
static START: OnceLock<Instant> = OnceLock::new();

pub fn now_ms() -> u64 {
    START.get_or_init(Instant::now).elapsed().as_millis() as u64
}

fn shared() -> anyhow::Result<&'static Shared> {
    if let Some(s) = SHARED.get() {
        return Ok(s);
    }
    let mut config = Config::new();
    config.epoch_interruption(true);
    config.wasm_component_model(true);
    config.cranelift_opt_level(OptLevel::Speed);
    config.parallel_compilation(true);
    let engine = Engine::new(&config)?;
    let ticker_engine = engine.clone();
    let ticker = thread::Builder::new()
        .name("swr-epoch".into())
        .spawn(move || loop {
            let s = SHARED.get();
            if s.map_or(true, |s| s.active.load(Ordering::Acquire) == 0) {
                thread::park();
                continue;
            }
            thread::sleep(TICK);
            ticker_engine.increment_epoch();
        })?
        .thread()
        .clone();
    let _ = SHARED.set(Shared { engine, active: AtomicUsize::new(0), ticker });
    now_ms();
    Ok(SHARED.get().expect("set above"))
}

pub fn engine() -> anyhow::Result<&'static Engine> {
    Ok(&shared()?.engine)
}

/// Around every call into a plugin: the deadline clock runs while any call is in progress.
pub fn enter() {
    if let Some(s) = SHARED.get() {
        if s.active.fetch_add(1, Ordering::AcqRel) == 0 {
            s.ticker.unpark();
        }
    }
}

pub fn leave() {
    if let Some(s) = SHARED.get() {
        s.active.fetch_sub(1, Ordering::AcqRel);
    }
}

/// Deadline in ticks for a time limit.
pub fn ticks(ms: u32) -> u64 {
    (ms as u64 * 1000).div_ceil(TICK.as_micros() as u64).max(1)
}

/// Compiled components kept in memory, the last used at the end.
const KEPT: usize = 16;
static COMPILED: Mutex<Vec<(Key, Component)>> = Mutex::new(Vec::new());
/// Where the compile service (system/wasm-compiler) leaves compiled plugins; None: not used.
static COMPILED_DIR: Mutex<Option<PathBuf>> = Mutex::new(None);
/// precompile()'s plugins: false while compiling, true once done (or failed: loading says why).
static AHEAD: Mutex<BTreeMap<Key, bool>> = Mutex::new(BTreeMap::new());

type Key = [u8; 32];

fn lock<T>(m: &Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

/// std's Hash fed into SHA-256: wasmtime gives its version, settings and CPU features only as a
/// `Hash`.
struct ShaHasher(Sha256);
impl std::hash::Hasher for ShaHasher {
    fn write(&mut self, bytes: &[u8]) {
        self.0.update(bytes);
    }
    fn finish(&self) -> u64 {
        0
    }
}

/// What a compiled plugin is named by: SHA-256 over the engine (version, settings, CPU) and the
/// wasm. Both the service and the reader compute it from the wasm itself.
pub fn key(bytes: &[u8]) -> anyhow::Result<Key> {
    use std::hash::Hash;
    let mut e = ShaHasher(Sha256::new());
    engine()?.precompile_compatibility_hash().hash(&mut e);
    let mut h = Sha256::new();
    h.update(e.0.finalize());
    h.update(bytes);
    Ok(h.finalize().into())
}

pub fn key_name(key: &Key) -> String {
    let mut s = String::with_capacity(70);
    for b in key {
        s.push_str(&format!("{b:02x}"));
    }
    s + ".cwasm"
}

pub fn set_compiled_dir(dir: PathBuf) {
    *lock(&COMPILED_DIR) = Some(dir);
}

/// The service's file for `key`, if there is one this process may trust: compiled plugins are
/// native code, so neither the file nor its folder may be writable by this account (or anyone but
/// the one other account that owns both).
fn compiled_file(key: &Key) -> Option<PathBuf> {
    let dir = lock(&COMPILED_DIR).clone()?;
    let me = unsafe { libc::geteuid() };
    let d = std::fs::symlink_metadata(&dir).ok()?;
    if !d.is_dir() || d.uid() == me || d.mode() & 0o022 != 0 {
        return None;
    }
    let path = dir.join(key_name(key));
    let f = std::fs::symlink_metadata(&path).ok()?;
    (f.is_file() && f.uid() == d.uid() && f.mode() & 0o022 == 0).then_some(path)
}

pub fn has_compiled_file(bytes: &[u8]) -> bool {
    key(bytes).is_ok_and(|k| compiled_file(&k).is_some())
}

/// Compiles for the service: the bytes compiled_file() leads to.
pub fn compile(bytes: &[u8]) -> anyhow::Result<Vec<u8>> {
    Ok(engine()?.precompile_component(bytes)?)
}

fn kept(key: &Key) -> Option<Component> {
    let mut kept = lock(&COMPILED);
    let i = kept.iter().position(|(k, _)| k == key)?;
    let hit = kept.remove(i);
    let c = hit.1.clone();
    kept.push(hit);
    Some(c)
}

fn keep(key: Key, c: &Component) {
    let mut kept = lock(&COMPILED);
    kept.retain(|(k, _)| *k != key);
    if kept.len() >= KEPT {
        kept.remove(0);
    }
    kept.push((key, c.clone()));
}

/// Compiling a bar's wasm allocates hundreds of MB, over a dozen threads, and frees them: glibc keeps
/// what each thread's heap had for as long as the process runs. Given back once it's done.
fn compile_here(engine: &Engine, bytes: &[u8]) -> anyhow::Result<Component> {
    let c = Component::new(engine, bytes);
    #[cfg(target_env = "gnu")]
    // SAFETY: only returns free memory to the system.
    unsafe {
        libc::malloc_trim(0);
    }
    Ok(c?)
}

/// A component and whether it had to be compiled here. First what this process has already (a hot
/// reload of the interface layer, a plugin turned off and on), then the compile service's folder
/// when the host set one, else compiled here, in memory: nothing this account can write is ever
/// read as compiled code.
pub fn load_component(bytes: &[u8]) -> anyhow::Result<(Component, bool)> {
    let engine = engine()?;
    let key = key(bytes)?;
    if let Some(c) = kept(&key) {
        return Ok((c, false));
    }
    if let Some(path) = compiled_file(&key) {
        // SAFETY: written by the compile service from these very bytes, in a folder only its
        // account can write (compiled_file); one that doesn't match this engine is refused here.
        if let Ok(c) = unsafe { Component::deserialize_file(engine, &path) } {
            keep(key, &c);
            return Ok((c, false));
        }
    }
    let c = compile_here(engine, bytes)?;
    keep(key, &c);
    Ok((c, true))
}

/// Compiles on a thread of its own, for a host whose thread mustn't wait. true: go on and load
/// (compiled, here or by the service, or it can't be: loading says why); false: ask again later.
pub fn precompile(bytes: Vec<u8>) -> bool {
    let Ok(key) = key(&bytes) else { return true };
    if kept(&key).is_some() || compiled_file(&key).is_some() {
        return true;
    }
    {
        let mut ahead = lock(&AHEAD);
        if let Some(done) = ahead.get(&key) {
            return *done;
        }
        if ahead.len() >= 256 {
            ahead.retain(|_, done| !*done);
        }
        ahead.insert(key, false);
    }
    let spawned = thread::Builder::new().name("swr-compile".into()).spawn(move || {
        let _ = std::panic::catch_unwind(|| {
            if let Ok(c) = engine().and_then(|e| compile_here(e, &bytes)) {
                keep(key, &c);
            }
        });
        lock(&AHEAD).insert(key, true);
    });
    if spawned.is_err() {
        lock(&AHEAD).insert(key, true);
        return true;
    }
    false
}
