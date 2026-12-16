//! GPU time per frame, split by stage and by what was drawn: GL timestamp
//! queries (GL_EXT_disjoint_timer_query), read back a few frames later so
//! nothing waits on the GPU. The CPU-side stats (`frame_ms`, `effects_ms`)
//! only time issuing the draws; this is what the GPU then spends on them.
//!
//! A frame: `frame_begin()`, then `stage(Bucket::X)` at the end of each stage
//! (compose: the effect captures and blurs; render: the scene; after:
//! screencopy, luminance), then `frame_end()`. Inside render, each effect
//! element's draw runs in `span(bucket, ..)`. What render spends outside
//! the spans (client surfaces drawn by smithay, the clear, the cursor) is
//! `Other`. Results go to `StatsCollector::record_gpu` (`msg stats`).
//!
//! In C terms: a per-thread struct with a pool of query names; each frame
//! appends (kind, label, query) records to a list; each later frame checks
//! whether the oldest list's last query has a result and, if so, reads them
//! all and adds the differences into per-bucket sums.

use std::cell::RefCell;
use std::collections::VecDeque;
use std::ffi::c_void;

/// Where a frame's GPU time went (`msg stats` gpu_* fields, same order).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Bucket {
    /// compose(): desktop/window pictures, live blurs (the blur passes).
    Effects = 0,
    /// The whole scene draw (render_frame / render_output).
    Render,
    /// After the frame: screencopy, luminance sampling.
    After,
    // Inside Render:
    Shadow,
    /// Glass: an item's backdrop (cached, far or live) through the glass program.
    Glass,
    /// Rims and blooms.
    Rim,
    Tint,
    /// Cached pictures drawn as elements (a window's or canvas's picture).
    Picture,
    /// The wallpaper and the desktop canvas.
    Desktop,
    /// Clipped client surfaces (windows with rounded corners, clips).
    Window,
    /// Any other effect element (fills, outlines, dims, canvases).
    OtherFx,
    /// Render less every span: plain client surfaces, the clear, the cursor.
    Other,
}

pub const BUCKETS: usize = 12;

const GL_TIMESTAMP_EXT: u32 = 0x8E28;
const GL_QUERY_RESULT: u32 = 0x8866;
const GL_QUERY_RESULT_AVAILABLE: u32 = 0x8867;
const GL_GPU_DISJOINT_EXT: u32 = 0x8FBB;
const GL_EXTENSIONS: u32 = 0x1F03;

type GenQueries = unsafe extern "C" fn(i32, *mut u32);
type QueryCounter = unsafe extern "C" fn(u32, u32);
type GetQueryObjectuiv = unsafe extern "C" fn(u32, u32, *mut u32);
type GetQueryObjectui64v = unsafe extern "C" fn(u32, u32, *mut u64);
type GetIntegerv = unsafe extern "C" fn(u32, *mut i32);
type GetString = unsafe extern "C" fn(u32) -> *const u8;
type Flush = unsafe extern "C" fn();

struct Gl {
    gen: GenQueries,
    counter: QueryCounter,
    get_uiv: GetQueryObjectuiv,
    get_u64: GetQueryObjectui64v,
    get_int: GetIntegerv,
    flush: Flush,
}

#[derive(Clone, Copy)]
enum Mark {
    /// A stage's start and end: in one GL batch (flushed after the end), so
    /// their difference is the GPU's time on it, not time it sat waiting for
    /// the next batch.
    StageStart,
    StageEnd(Bucket),
    SpanStart,
    SpanEnd(Bucket),
}

#[derive(Default)]
struct State {
    /// None: not tried yet; Some(None): no timer queries here.
    gl: Option<Option<Gl>>,
    free: Vec<u32>,
    /// The frame being recorded (None outside frame_begin..frame_end).
    current: Option<Vec<(Mark, u32)>>,
    pending: VecDeque<Vec<(Mark, u32)>>,
    depth: u32,
    /// Spans count only inside the scene draw (between the Effects and Render
    /// marks): captures and screencopy draw elements too, into their own stage.
    spans_on: bool,
    /// Finished frames not yet taken: per-bucket ns sums and their count.
    sums: [u64; BUCKETS],
    frames: u32,
}

thread_local! {
    static STATE: RefCell<State> = RefCell::new(State::default());
}

/// Off with MYSHELL_CORE_GPU_TIME=0.
fn enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("MYSHELL_CORE_GPU_TIME").map(|v| v != "0").unwrap_or(true))
}

fn load() -> Option<Gl> {
    let p = |n: &str| unsafe { smithay::backend::egl::get_proc_address(n) as *const c_void };
    unsafe {
        let get_string = p("glGetString");
        if get_string.is_null() {
            return None;
        }
        let get_string: GetString = std::mem::transmute(get_string);
        let ext = get_string(GL_EXTENSIONS);
        if ext.is_null() {
            return None;
        }
        let ext = std::ffi::CStr::from_ptr(ext as *const std::ffi::c_char).to_string_lossy();
        if !ext.split(' ').any(|e| e == "GL_EXT_disjoint_timer_query") {
            tracing::info!("gpu time: no GL_EXT_disjoint_timer_query");
            return None;
        }
        let f = [p("glGenQueriesEXT"), p("glQueryCounterEXT"), p("glGetQueryObjectuivEXT"), p("glGetQueryObjectui64vEXT"), p("glGetIntegerv"), p("glFlush")];
        if f.iter().any(|x| x.is_null()) {
            return None;
        }
        tracing::info!("gpu time: timestamp queries on");
        Some(Gl {
            gen: std::mem::transmute(f[0]),
            counter: std::mem::transmute(f[1]),
            get_uiv: std::mem::transmute(f[2]),
            get_u64: std::mem::transmute(f[3]),
            get_int: std::mem::transmute(f[4]),
            flush: std::mem::transmute(f[5]),
        })
    }
}

impl State {
    fn mark(&mut self, m: Mark) {
        let Some(Some(gl)) = &self.gl else { return };
        let Some(cur) = self.current.as_mut() else { return };
        if self.free.is_empty() {
            let mut q = [0u32; 64];
            unsafe { (gl.gen)(64, q.as_mut_ptr()) };
            self.free.extend(q.iter().copied().filter(|&n| n != 0));
            if self.free.is_empty() {
                return;
            }
        }
        let q = self.free.pop().unwrap();
        unsafe { (gl.counter)(q, GL_TIMESTAMP_EXT) };
        cur.push((m, q));
    }

    /// Reads back every pending frame whose last query is done (oldest first).
    fn collect(&mut self) {
        let Some(Some(gl)) = &self.gl else { return };
        // A disjoint event (clock change, reset) makes in-flight results meaningless.
        let mut disjoint = 0i32;
        unsafe { (gl.get_int)(GL_GPU_DISJOINT_EXT, &mut disjoint) };
        while let Some(frame) = self.pending.front() {
            let Some(&(_, last)) = frame.last() else {
                self.pending.pop_front();
                continue;
            };
            let mut avail = 0u32;
            unsafe { (gl.get_uiv)(last, GL_QUERY_RESULT_AVAILABLE, &mut avail) };
            if avail == 0 && self.pending.len() < 8 {
                break;
            }
            let frame = self.pending.pop_front().unwrap();
            if avail != 0 && disjoint == 0 {
                let mut ts = Vec::with_capacity(frame.len());
                for &(_, q) in &frame {
                    let mut t = 0u64;
                    unsafe { (gl.get_u64)(q, GL_QUERY_RESULT, &mut t) };
                    ts.push(t);
                }
                let mut add = [0u64; BUCKETS];
                let mut stage_start = None;
                let mut span_start = Vec::new();
                let mut spans = 0u64;
                for (i, &(m, _)) in frame.iter().enumerate() {
                    match m {
                        Mark::StageStart => stage_start = Some(ts[i]),
                        Mark::StageEnd(b) => {
                            if let Some(p) = stage_start.take() {
                                add[b as usize] += ts[i].saturating_sub(p);
                            }
                        }
                        Mark::SpanStart => span_start.push(ts[i]),
                        Mark::SpanEnd(b) => {
                            if let Some(s) = span_start.pop() {
                                let d = ts[i].saturating_sub(s);
                                add[b as usize] += d;
                                spans += d;
                            }
                        }
                    }
                }
                add[Bucket::Other as usize] = add[Bucket::Render as usize].saturating_sub(spans);
                for (s, a) in self.sums.iter_mut().zip(add) {
                    *s += a;
                }
                self.frames += 1;
            }
            self.free.extend(frame.iter().map(|&(_, q)| q));
        }
    }
}

/// The start of a frame (the renderer's GL context current).
pub fn frame_begin() {
    if !enabled() {
        return;
    }
    STATE.with_borrow_mut(|s| {
        if s.gl.is_none() {
            s.gl = Some(load());
        }
        if !matches!(s.gl, Some(Some(_))) {
            return;
        }
        s.current = Some(Vec::with_capacity(64));
        s.depth = 0;
        s.spans_on = false;
        s.mark(Mark::StageStart);
    });
}

/// The end of stage `b` (Effects, Render or After).
pub fn stage(b: Bucket) {
    STATE.with_borrow_mut(|s| {
        s.mark(Mark::StageEnd(b));
        if let Some(Some(gl)) = &s.gl {
            unsafe { (gl.flush)() };
        }
        s.mark(Mark::StageStart);
        s.spans_on = b == Bucket::Effects;
    });
}

/// The end of the frame: queued for reading back once the GPU is done when
/// `drawn`; a frame that drew nothing isn't counted (its queries are reused).
pub fn frame_end(drawn: bool) {
    STATE.with_borrow_mut(|s| {
        if let Some(mut cur) = s.current.take() {
            if let Some(&(Mark::StageStart, q)) = cur.last() {
                cur.pop();
                s.free.push(q);
            }
            if drawn {
                s.pending.push_back(cur);
            } else {
                s.free.extend(cur.iter().map(|&(_, q)| q));
            }
        }
        s.collect();
    });
}

/// `f` (an element's draw) timed into `b`. Nested spans count once (the outer one).
pub fn span<R>(b: Bucket, f: impl FnOnce() -> R) -> R {
    let outer = STATE.with_borrow_mut(|s| {
        if s.current.is_none() || !s.spans_on {
            return false;
        }
        s.depth += 1;
        if s.depth == 1 {
            s.mark(Mark::SpanStart);
        }
        true
    });
    let r = f();
    if outer {
        STATE.with_borrow_mut(|s| {
            if s.depth == 1 {
                s.mark(Mark::SpanEnd(b));
            }
            s.depth = s.depth.saturating_sub(1);
        });
    }
    r
}

/// The frames read back since the last call: per-bucket ns sums and how many frames.
pub fn take() -> ([u64; BUCKETS], u32) {
    STATE.with_borrow_mut(|s| {
        let r = (s.sums, s.frames);
        s.sums = [0; BUCKETS];
        s.frames = 0;
        r
    })
}
