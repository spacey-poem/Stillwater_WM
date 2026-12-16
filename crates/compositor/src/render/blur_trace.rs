//! A timed trace of the blur functions (Settings > Experiments > Blur call
//! trace, `myshell-core msg blur-trace 3`): for a few seconds, every call of
//! a traced function is recorded with what called it (the chain of traced
//! scopes it ran in), whom it was for (the glass, canvas or picture), what
//! it did (redone, patched, held) and how long it took. Off, a scope costs
//! one thread-local flag check.
//!
//! In C++ terms: `Scope` is an RAII guard. `scope("name", || who)` pushes
//! the name on a thread-local stack when a trace is running; its destructor
//! records the call and pops it. `frame()` (once per primary frame) counts
//! frames and ends the trace when its time is up; the result stays until
//! the next one starts (`result_json`), and a text log of every call is
//! written to `$XDG_RUNTIME_DIR/myshell-blur-trace.log`.

use std::cell::RefCell;
use std::collections::HashMap;
use std::fmt::Write as _;
use std::time::{Duration, Instant};

use smithay::utils::{Physical, Rectangle};

type Rect = Rectangle<i32, Physical>;

/// Most calls kept (a runaway trace stops growing; the count still goes on).
const MAX_CALLS: usize = 20_000;
/// Calls listed one by one in the JSON (the log file has them all).
const LISTED: usize = 80;

struct Call {
    /// The order calls started in (a caller before what it calls).
    seq: u64,
    /// Since the trace started.
    at: Duration,
    func: &'static str,
    /// The traced scopes it ran in, outermost first ("compose > resolve_live").
    chain: String,
    who: String,
    took: Duration,
    outcome: &'static str,
    rect: Option<Rect>,
    /// Pixels it really redrew (physical), when that isn't its rect.
    work: Option<i64>,
}

#[derive(Default)]
struct Trace {
    running: bool,
    started: Option<Instant>,
    until: Option<Instant>,
    secs: f32,
    frames: u32,
    /// The scopes open now: name and whom for (empty: the parent's).
    stack: Vec<(&'static str, String)>,
    calls: Vec<Call>,
    dropped: usize,
    /// Scopes opened so far (each call's `seq`).
    opened: u64,
    /// Per-cache (hits, misses) recorded while tracing.
    caches: HashMap<&'static str, (u64, u64)>,
    /// TexturePool (hits, misses, releases, drops, last_pooled) while tracing.
    pool: (u64, u64, u64, u64, usize),
    /// The finished result, made once when the trace ends.
    done: Option<String>,
}

thread_local! {
    static TRACE: RefCell<Trace> = RefCell::new(Trace::default());
}

/// Starts a trace of `secs` seconds (a running one starts over).
pub fn start(secs: f32) {
    let secs = secs.clamp(0.2, 30.0);
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        let now = Instant::now();
        *t = Trace {
            running: true,
            started: Some(now),
            until: Some(now + Duration::from_secs_f32(secs)),
            secs,
            stack: std::mem::take(&mut t.stack),
            ..Trace::default()
        };
    });
}

/// Whether a trace is recording.
pub fn active() -> bool {
    TRACE.with(|t| t.borrow().running)
}

pub fn cache_hit(name: &'static str) {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if t.running {
            t.caches.entry(name).or_default().0 += 1;
        }
    });
}

pub fn cache_miss(name: &'static str) {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if t.running {
            t.caches.entry(name).or_default().1 += 1;
        }
    });
}

pub fn pool_event(hit: bool) {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if t.running {
            if hit {
                t.pool.0 += 1;
            } else {
                t.pool.1 += 1;
            }
        }
    });
}

pub fn pool_release(kept: bool, current_pooled: usize) {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if t.running {
            if kept {
                t.pool.2 += 1;
            } else {
                t.pool.3 += 1;
            }
            t.pool.4 = current_pooled;
        }
    });
}

/// Once per primary frame: counts it, and ends the trace when its time is up.
pub fn frame() {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if !t.running {
            return;
        }
        if t.until.is_some_and(|u| Instant::now() >= u) {
            finish(&mut t);
        } else {
            t.frames += 1;
        }
    });
}

/// A traced call; records itself when dropped (see the module notes).
pub struct Scope {
    on: bool,
    seq: u64,
    func: &'static str,
    t0: Option<Instant>,
    outcome: &'static str,
    rect: Option<Rect>,
    work: Option<i64>,
}

/// Opens a traced scope for `func`; `who` (only called while tracing)
/// names whom it is for, "" for the same as the scope it runs in.
pub fn scope(func: &'static str, who: impl FnOnce() -> String) -> Scope {
    let seq = TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if !t.running {
            return None;
        }
        let w = who();
        t.stack.push((func, w));
        t.opened += 1;
        Some(t.opened)
    });
    Scope { on: seq.is_some(), seq: seq.unwrap_or(0), func, t0: seq.map(|_| Instant::now()), outcome: "", rect: None, work: None }
}

impl Scope {
    /// What the call did ("redone", "held", "patched", "failed", ...).
    pub fn outcome(&mut self, o: &'static str) {
        self.outcome = o;
    }

    /// The screen region it worked on.
    pub fn rect(&mut self, r: Rect) {
        self.rect = Some(r);
    }

    /// The pixels it really redrew (physical), when less than its rect
    /// (a shadow redrawing a strip of itself).
    pub fn work(&mut self, px: i64) {
        self.work = Some(px);
    }
}

impl Drop for Scope {
    fn drop(&mut self) {
        if !self.on {
            return;
        }
        let took = self.t0.map(|t| t.elapsed()).unwrap_or_default();
        TRACE.with(|t| {
            let mut t = t.borrow_mut();
            let Some((_, own)) = t.stack.pop() else { return };
            if !t.running {
                return;
            }
            let who = if own.is_empty() {
                t.stack.iter().rev().find(|(_, w)| !w.is_empty()).map(|(_, w)| w.clone()).unwrap_or_default()
            } else {
                own
            };
            if t.calls.len() >= MAX_CALLS {
                t.dropped += 1;
                return;
            }
            let chain = t.stack.iter().map(|(f, _)| *f).collect::<Vec<_>>().join(" > ");
            let at = t.started.map(|s| s.elapsed()).unwrap_or_default().saturating_sub(took);
            let call = Call { seq: self.seq, at, func: self.func, chain, who, took, outcome: self.outcome, rect: self.rect, work: self.work };
            t.calls.push(call);
        });
    }
}

fn ms(d: Duration) -> f64 {
    (d.as_secs_f64() * 1e5).round() / 100.0
}

fn rect_json(r: Option<Rect>) -> serde_json::Value {
    match r {
        Some(r) => serde_json::json!([r.loc.x, r.loc.y, r.size.w, r.size.h]),
        None => serde_json::Value::Null,
    }
}

/// Ends the trace: groups the calls, writes the log, keeps the JSON.
fn finish(t: &mut Trace) {
    t.running = false;
    // Recorded as they returned (callees first): listed as they started.
    t.calls.sort_by_key(|c| c.seq);
    struct Group {
        func: &'static str,
        chain: String,
        who: String,
        count: u32,
        total: Duration,
        max: Duration,
        outcomes: Vec<(&'static str, u32)>,
        area: i64,
        work: i64,
        worked: u32,
    }
    let mut groups: Vec<Group> = Vec::new();
    let mut index: HashMap<(&'static str, String, String), usize> = HashMap::new();
    for c in &t.calls {
        let key = (c.func, c.chain.clone(), c.who.clone());
        let i = *index.entry(key).or_insert_with(|| {
            groups.push(Group {
                func: c.func,
                chain: c.chain.clone(),
                who: c.who.clone(),
                count: 0,
                total: Duration::ZERO,
                max: Duration::ZERO,
                outcomes: Vec::new(),
                area: 0,
                work: 0,
                worked: 0,
            });
            groups.len() - 1
        });
        let g = &mut groups[i];
        g.count += 1;
        g.total += c.took;
        g.max = g.max.max(c.took);
        if let Some(r) = c.rect {
            g.area += r.size.w as i64 * r.size.h as i64;
        }
        if let Some(w) = c.work {
            g.work += w;
            g.worked += 1;
        }
        let o = if c.outcome.is_empty() { "called" } else { c.outcome };
        match g.outcomes.iter_mut().find(|(k, _)| *k == o) {
            Some((_, n)) => *n += 1,
            None => g.outcomes.push((o, 1)),
        }
    }
    groups.sort_by(|a, b| b.total.cmp(&a.total));
    let total: Duration = t.calls.iter().filter(|c| c.chain.is_empty()).map(|c| c.took).sum();

    let mut cache_rows: Vec<(&'static str, u64, u64)> = t.caches.iter().map(|(&k, &(h, m))| (k, h, m)).collect();
    cache_rows.sort_by_key(|r| r.0);

    let json = serde_json::json!({
        "state": "done",
        "secs": t.secs,
        "frames": t.frames,
        "calls": t.calls.len() + t.dropped,
        "total_ms": ms(total),
        "caches": cache_rows.iter().map(|(name, h, m)| {
            let tot = h + m;
            let rate = if tot > 0 { (*h as f64 / tot as f64 * 1000.0).round() / 10.0 } else { 0.0 };
            serde_json::json!({ "name": name, "hits": h, "misses": m, "hit_pct": rate })
        }).collect::<Vec<_>>(),
        "pool": {
            "hits": t.pool.0,
            "misses": t.pool.1,
            "releases": t.pool.2,
            "drops": t.pool.3,
            "pooled": t.pool.4,
        },
        "groups": groups.iter().map(|g| serde_json::json!({
            "func": g.func,
            "chain": g.chain,
            "who": g.who,
            "count": g.count,
            "total_ms": ms(g.total),
            "max_ms": ms(g.max),
            "avg_area": if g.count > 0 { g.area / g.count as i64 } else { 0 },
            // Redrawn pixels per call (only scopes that report it).
            "avg_work": if g.worked > 0 { g.work / g.count as i64 } else { -1 },
            "outcomes": g.outcomes.iter().map(|(k, n)| serde_json::json!([k, n])).collect::<Vec<_>>(),
        })).collect::<Vec<_>>(),
        "first": t.calls.iter().take(LISTED).map(|c| serde_json::json!({
            "at_ms": ms(c.at),
            "func": c.func,
            "chain": c.chain,
            "who": c.who,
            "ms": ms(c.took),
            "outcome": c.outcome,
            "rect": rect_json(c.rect),
            "work": c.work,
        })).collect::<Vec<_>>(),
    });
    t.done = Some(json.to_string());

    let mut log = format!(
        "blur trace: {:.1} s, {} frames, {} calls{}\n",
        t.secs,
        t.frames,
        t.calls.len() + t.dropped,
        if t.dropped > 0 { format!(" ({} past the cap not listed)", t.dropped) } else { String::new() }
    );
    if !cache_rows.is_empty() || t.pool.0 + t.pool.1 + t.pool.2 + t.pool.3 > 0 {
        let _ = writeln!(log, "caches:");
        for (name, h, m) in &cache_rows {
            let tot = h + m;
            let pct = if tot > 0 { *h as f64 / tot as f64 * 100.0 } else { 0.0 };
            let _ = writeln!(log, "  {:<18} hits {:>6}  misses {:>6}  ({:.1}%)", name, h, m, pct);
        }
        let _ = writeln!(
            log,
            "  {:<18} hits {:>6}  misses {:>6}  releases {:>5}  drops {:>5}  pooled {}",
            "tex_pool", t.pool.0, t.pool.1, t.pool.2, t.pool.3, t.pool.4
        );
    }
    log.push('\n');
    let _ = writeln!(log, "{:>9}  {:>7}  {:<9}  call", "at ms", "ms", "outcome");
    for c in &t.calls {
        let depth = c.chain.matches(" > ").count() + usize::from(!c.chain.is_empty());
        let _ = write!(log, "{:>9.2}  {:>7.2}  {:<9}  {}{}", ms(c.at), ms(c.took), c.outcome, "  ".repeat(depth), c.func);
        if !c.who.is_empty() {
            let _ = write!(log, " [{}]", c.who);
        }
        if let Some(r) = c.rect {
            let _ = write!(log, " {}x{}+{}+{}", r.size.w, r.size.h, r.loc.x, r.loc.y);
        }
        if let Some(w) = c.work {
            let _ = write!(log, " redrew {w} px");
        }
        log.push('\n');
    }
    if let Some(dir) = std::env::var_os("XDG_RUNTIME_DIR") {
        let path = std::path::Path::new(&dir).join("myshell-blur-trace.log");
        if let Err(e) = std::fs::write(&path, log) {
            tracing::warn!("blur trace: {}: {e}", path.display());
        }
    }
    tracing::info!(
        "blur trace done: {} frames, {} calls; {}",
        t.frames,
        t.calls.len() + t.dropped,
        groups
            .iter()
            .take(6)
            .map(|g| format!("{} [{}] x{} {:.2} ms", g.func, g.who, g.count, ms(g.total)))
            .collect::<Vec<_>>()
            .join(", ")
    );
}

/// The trace as one line of JSON: `{"state":"idle"}`, `{"state":
/// "recording","left_ms":..}` or the finished result.
pub fn result_json() -> String {
    TRACE.with(|t| {
        let mut t = t.borrow_mut();
        if t.running && t.until.is_some_and(|u| Instant::now() >= u) {
            // No frame came to end it (an idle screen).
            finish(&mut t);
        }
        if t.running {
            let left = t.until.map(|u| u.saturating_duration_since(Instant::now())).unwrap_or_default();
            return serde_json::json!({"state": "recording", "left_ms": left.as_millis() as u64, "calls": t.calls.len()}).to_string();
        }
        t.done.clone().unwrap_or_else(|| r#"{"state":"idle"}"#.to_string())
    })
}
