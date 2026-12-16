//! The process's one wasmtime engine, its deadline clock and the compiled-plugin cache.
//!
//! Deadlines use wasmtime's epochs: a counter a thread bumps every TICK; a store traps once the
//! counter passes the deadline set before each call. The thread only runs while some call is in
//! progress (`enter`/`leave`), so an idle session costs no wake-ups.

use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};
use std::thread::{self, Thread};
use std::time::{Duration, Instant};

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
static CACHE_DIR: Mutex<Option<PathBuf>> = Mutex::new(None);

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

pub fn set_cache_dir(dir: PathBuf) {
    let mut c = CACHE_DIR.lock().unwrap_or_else(|e| e.into_inner());
    if c.is_none() {
        *c = Some(dir);
    }
}

/// Compiles a component, or reads it from the cache. The cache key covers the bytes and the
/// engine (wasmtime version and settings), so a stale entry is never used.
pub fn load_component(bytes: &[u8]) -> anyhow::Result<Component> {
    use std::hash::{Hash, Hasher};
    let engine = engine()?;
    let dir = CACHE_DIR.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let Some(dir) = dir else {
        return Ok(Component::new(engine, bytes)?);
    };
    let mut h = std::collections::hash_map::DefaultHasher::new();
    bytes.hash(&mut h);
    engine.precompile_compatibility_hash().hash(&mut h);
    let path = dir.join(format!("{:016x}-{}.cwasm", h.finish(), bytes.len()));
    if path.exists() {
        // SAFETY: the file is our own output, in a 0700 folder of the user's cache; a file that
        // doesn't match this engine is refused by deserialize, and we recompile.
        if let Ok(c) = unsafe { Component::deserialize_file(engine, &path) } {
            return Ok(c);
        }
    }
    let c = Component::new(engine, bytes)?;
    if crate::state::make_private_dir(&dir).is_ok() {
        if let Ok(ser) = c.serialize() {
            let tmp = path.with_extension("tmp");
            if std::fs::write(&tmp, ser).is_ok() {
                let _ = std::fs::rename(&tmp, &path);
            }
        }
    }
    Ok(c)
}
