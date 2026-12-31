//! Frame timing: what the preview is for. CPU time per frame (building the
//! scene, effect passes, submitting), frames per second, worst frames —
//! summarised every second, sent to the shell and optionally logged.

use std::time::{Duration, Instant};

use stillwater_common::ipc::FrameStats;

/// Per-stage sums of the frames in a window: compose, submit, after, rim.
#[derive(Default, Clone, Copy)]
struct Stages {
    sum: [f32; 4],
    n: u32,
    idle: u32,
    /// GPU ns per bucket (render::gputime) over `gpu_frames` read-back frames.
    gpu: [u64; crate::render::gputime::BUCKETS],
    gpu_frames: u32,
    /// Frames under a full-screen window, by Shown.
    shown: [u32; 6],
    /// Between two pictures of a covered monitor, ms: shortest, sum, longest, how many.
    gaps: (f32, f32, f32, u32),
    torn: u32,
}

impl Stages {
    fn mean(&self, i: usize) -> f32 {
        if self.n == 0 { 0.0 } else { self.sum[i] / self.n as f32 }
    }
}

pub struct StatsCollector {
    window_start: Instant,
    frames: Vec<f32>,
    effects: Vec<f32>,
    stages: Stages,
    phase_stages: Stages,
    /// Everything since the last phase reset (`msg stats` / benchmarks).
    phase_start: Instant,
    phase_frames: Vec<f32>,
    phase_effects: Vec<f32>,
    log_every: Option<Duration>,
    last_log: Instant,
    pub animating: u32,
    pub windows: u32,
}

impl StatsCollector {
    pub fn new(log_secs: u64) -> Self {
        StatsCollector {
            window_start: Instant::now(),
            frames: Vec::with_capacity(256),
            effects: Vec::with_capacity(256),
            stages: Stages::default(),
            phase_stages: Stages::default(),
            phase_start: Instant::now(),
            phase_frames: Vec::new(),
            phase_effects: Vec::new(),
            log_every: (log_secs > 0).then(|| Duration::from_secs(log_secs)),
            last_log: Instant::now(),
            animating: 0,
            windows: 0,
        }
    }

    pub fn record(&mut self, frame: Duration, effects: Duration) {
        let (f, e) = (frame.as_secs_f32() * 1000.0, effects.as_secs_f32() * 1000.0);
        self.frames.push(f);
        self.effects.push(e);
        if self.phase_frames.len() < 1_000_000 {
            self.phase_frames.push(f);
            self.phase_effects.push(e);
        }
    }

    /// A drawn frame's stages: compose, render_frame + queue, screencopy +
    /// luminance, and the rim captures inside compose.
    pub fn record_stages(&mut self, compose: Duration, submit: Duration, after: Duration, rim: Duration) {
        let v = [compose, submit, after, rim].map(|d| d.as_secs_f32() * 1000.0);
        for st in [&mut self.stages, &mut self.phase_stages] {
            for (a, b) in st.sum.iter_mut().zip(v) {
                *a += b;
            }
            st.n += 1;
        }
    }

    /// GPU time read back since the last call (render::gputime::take).
    pub fn record_gpu(&mut self, (sums, frames): ([u64; crate::render::gputime::BUCKETS], u32)) {
        if frames == 0 {
            return;
        }
        for st in [&mut self.stages, &mut self.phase_stages] {
            for (a, b) in st.gpu.iter_mut().zip(sums) {
                *a += b;
            }
            st.gpu_frames += frames;
        }
    }

    /// How a frame of a covered monitor got there (render::cover).
    pub fn record_shown(&mut self, how: crate::render::cover::Shown) {
        self.stages.shown[how as usize] += 1;
        self.phase_stages.shown[how as usize] += 1;
    }

    pub fn record_torn(&mut self) {
        self.stages.torn += 1;
        self.phase_stages.torn += 1;
    }

    /// A covered monitor showed a picture this long after the one before.
    pub fn record_gap(&mut self, gap: Duration) {
        let ms = gap.as_secs_f32() * 1000.0;
        for g in [&mut self.stages.gaps, &mut self.phase_stages.gaps] {
            *g = (if g.3 == 0 { ms } else { g.0.min(ms) }, g.1 + ms, g.2.max(ms), g.3 + 1);
        }
    }

    /// A frame composed for nothing (render_frame found no damage).
    pub fn record_idle_compose(&mut self) {
        self.stages.idle += 1;
        self.phase_stages.idle += 1;
    }

    fn summarize(frames: &[f32], effects: &[f32], stages: &Stages, elapsed: Duration, animating: u32, windows: u32) -> FrameStats {
        let n = frames.len();
        let mut sorted = frames.to_vec();
        sorted.sort_by(|a, b| a.partial_cmp(b).unwrap());
        let mean = |v: &[f32]| if v.is_empty() { 0.0 } else { v.iter().sum::<f32>() / v.len() as f32 };
        let secs = elapsed.as_secs_f32().max(1e-3);
        use crate::render::cover::Shown as S;
        use crate::render::gputime::Bucket as B;
        // Mean GPU ms per read-back frame in bucket `b`.
        let g = |b: B| if stages.gpu_frames == 0 { 0.0 } else { stages.gpu[b as usize] as f32 / 1e6 / stages.gpu_frames as f32 };
        FrameStats {
            fps: n as f32 / secs,
            frame_ms: mean(frames),
            frame_ms_p99: if n == 0 { 0.0 } else { sorted[((n as f32 * 0.99) as usize).min(n - 1)] },
            frame_ms_max: sorted.last().copied().unwrap_or(0.0),
            effects_ms: mean(effects),
            animating,
            windows,
            compose_ms: stages.mean(0),
            submit_ms: stages.mean(1),
            after_ms: stages.mean(2),
            rim_ms: stages.mean(3),
            idle_composes: stages.idle as f32 / secs,
            gpu_busy_pct: {
                use crate::render::gputime::Bucket as B;
                let ns = stages.gpu[B::Effects as usize] + stages.gpu[B::Render as usize] + stages.gpu[B::After as usize];
                ns as f32 / 1e7 / secs
            },
            gpu_ms: g(B::Effects) + g(B::Render) + g(B::After),
            gpu_effects_ms: g(B::Effects),
            gpu_render_ms: g(B::Render),
            gpu_after_ms: g(B::After),
            gpu_shadow_ms: g(B::Shadow),
            gpu_glass_ms: g(B::Glass),
            gpu_rim_ms: g(B::Rim),
            gpu_tint_ms: g(B::Tint),
            gpu_picture_ms: g(B::Picture),
            gpu_desktop_ms: g(B::Desktop),
            gpu_window_ms: g(B::Window),
            gpu_otherfx_ms: g(B::OtherFx),
            gpu_other_ms: g(B::Other),
            full_screen: stages.shown.iter().sum(),
            direct: stages.shown[S::Direct as usize],
            drawn_over: stages.shown[S::Over as usize],
            drawn_pointer: stages.shown[S::Pointer as usize],
            drawn_format: stages.shown[S::Format as usize],
            drawn_refused: stages.shown[S::Refused as usize],
            drawn_other: stages.shown[S::Other as usize],
            shown_ms_min: stages.gaps.0,
            shown_ms: stages.gaps.1 / stages.gaps.3.max(1) as f32,
            shown_ms_max: stages.gaps.2,
            torn: stages.torn,
        }
    }

    /// The summary since the last reset; `reset` starts a new one.
    pub fn phase(&mut self, reset: bool) -> FrameStats {
        let s = Self::summarize(&self.phase_frames, &self.phase_effects, &self.phase_stages, self.phase_start.elapsed(), self.animating, self.windows);
        if reset {
            self.phase_frames.clear();
            self.phase_effects.clear();
            self.phase_stages = Stages::default();
            self.phase_start = Instant::now();
        }
        s
    }

    /// Closes the window once a second; returns the new summary then.
    pub fn poll(&mut self) -> Option<FrameStats> {
        let elapsed = self.window_start.elapsed();
        if elapsed < Duration::from_secs(1) {
            return None;
        }
        let stats = Self::summarize(&self.frames, &self.effects, &self.stages, elapsed, self.animating, self.windows);
        self.frames.clear();
        self.effects.clear();
        self.stages = Stages::default();
        self.window_start = Instant::now();
        if let Some(every) = self.log_every {
            if self.last_log.elapsed() >= every {
                self.last_log = Instant::now();
                tracing::info!(
                    "frames: {:.1} fps, cpu {:.2} ms avg / {:.2} p99 / {:.2} max, effects {:.2} ms (compose {:.2}, submit {:.2}, after {:.2}, rims {:.2}), {:.1} idle composes/s, {} windows, {} animating",
                    stats.fps, stats.frame_ms, stats.frame_ms_p99, stats.frame_ms_max, stats.effects_ms, stats.compose_ms, stats.submit_ms, stats.after_ms, stats.rim_ms, stats.idle_composes, stats.windows, stats.animating
                );
            }
        }
        Some(stats)
    }

}
