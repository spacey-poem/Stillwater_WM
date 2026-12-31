//! For headphones, cheap enough to run all day: the app's left and right come from the window's left and right edges, what both
//! have alike from its middle, on a screen a metre away in a room. All of it in one go on the spectrum of short overlapping frames:
//!
//!     512 samples, faded in and out -> FFT (1024) -> split band by band -> times the ears' spectra -> FFT back, added up
//!
//! A frame a hop of 128. As frames overlap, a window that moves only means that the next frame has other spectra: they fade into
//! one another by themselves. The room's first reflections come later than a frame is long, so they are cut in parts, each
//! multiplied with the frame of that long ago; what comes after them is room.rs's.

use crate::ears::{self, Long, Pair, BINS, C};
use crate::height::Tone;
use crate::muffle::Muffle;
use crate::room::{Late, Limit};
use crate::At;

const HOP: usize = 128;
const FRAME: usize = 512;
const FFT: usize = 1024;
const HALF: usize = FFT / 2 + 1;
const TAPS: usize = FFT - FRAME; // a filter's, for a frame and its ringing to fit
const PARTS: usize = 3;
const BACK: usize = (PARTS - 1) * (FRAME / HOP) + 1; // frames kept for the reflections
const SIDE: usize = 30; // degrees to each side, a spectrum each; of the reflections every other
pub const LATE: usize = FRAME;

const PI: f32 = std::f32::consts::PI;
const DISTANCE: f32 = 1.0; // metres to the screen
const HALF_SCREEN: f32 = 0.3; // of it
const WIDER: f32 = 1.5; // times the true angle: what the lab's listener could tell apart
const FORWARD: f32 = 0.5; // of what tells ahead from behind
const COLOUR: f32 = 3.0; // dB, at most: it's a cue, the music stays the music
const USUAL_ROOM: f32 = 0.6;

fn degrees_at(x: f32) -> f32 {
    (HALF_SCREEN * x / DISTANCE).atan() * 180.0 / PI * WIDER
}

type Line = [f32; FFT];

#[inline]
fn part(x: &Line, from: usize, n: usize) -> &[f32] {
    &x[from..from + n]
}

/// 1024 points, radix 4 (Stockham's: no reordering), real and imaginary parts apart so that the inner loops are SIMD.
struct Fft {
    turns: Vec<[[f32; 6]; FFT / 4]>, // a stage each: re, im of three
}
impl Fft {
    fn new() -> Fft {
        let turns = [1024usize, 256, 64, 16, 4]
            .iter()
            .map(|n| {
                let mut t = [[0f32; 6]; FFT / 4];
                for (p, t) in t.iter_mut().enumerate().take(n / 4) {
                    for k in 0..3 {
                        let a = -2.0 * std::f64::consts::PI * (p * (k + 1)) as f64 / *n as f64;
                        t[k * 2] = a.cos() as f32;
                        t[k * 2 + 1] = a.sin() as f32;
                    }
                }
                t
            })
            .collect();
        Fft { turns }
    }
    /// In place. The way back is the same with re and im swapped, and a 1024th of it.
    fn run(&self, re: &mut Line, im: &mut Line) {
        let (mut tr, mut ti) = ([0f32; FFT], [0f32; FFT]);
        for stage in 0..5 {
            let (s, m) = (1usize << (2 * stage), FFT >> (2 * stage + 2));
            if stage % 2 == 0 {
                self.stage(stage, s, m, re, im, &mut tr, &mut ti);
            } else {
                self.stage(stage, s, m, &tr, &ti, re, im);
            }
        }
        *re = tr;
        *im = ti;
    }
    #[allow(clippy::too_many_arguments)]
    #[inline]
    fn stage(&self, stage: usize, s: usize, m: usize, xr: &Line, xi: &Line, yr: &mut Line, yi: &mut Line) {
        let turns = &self.turns[stage];
        for ((p, or), oi) in (0..m).zip(yr.chunks_exact_mut(4 * s)).zip(yi.chunks_exact_mut(4 * s)) {
            let t = turns[p];
            let get = |x, k| part(x, s * (p + k * m), s);
            let (ar, br, cr, dr) = (get(xr, 0), get(xr, 1), get(xr, 2), get(xr, 3));
            let (ai, bi, ci, di) = (get(xi, 0), get(xi, 1), get(xi, 2), get(xi, 3));
            let (o0r, rest) = or.split_at_mut(s);
            let (o1r, rest) = rest.split_at_mut(s);
            let (o2r, o3r) = rest.split_at_mut(s);
            let (o0i, rest) = oi.split_at_mut(s);
            let (o1i, rest) = rest.split_at_mut(s);
            let (o2i, o3i) = rest.split_at_mut(s);
            for q in 0..s {
                let (pr, pi, mr, mi) = (ar[q] + cr[q], ai[q] + ci[q], ar[q] - cr[q], ai[q] - ci[q]);
                let (sr, si, jr, ji) = (br[q] + dr[q], bi[q] + di[q], di[q] - bi[q], br[q] - dr[q]);
                let (ur, ui, vr, vi, zr, zi) = (mr - jr, mi - ji, pr - sr, pi - si, mr + jr, mi + ji);
                o0r[q] = pr + sr;
                o0i[q] = pi + si;
                o1r[q] = ur * t[0] - ui * t[1];
                o1i[q] = ur * t[1] + ui * t[0];
                o2r[q] = vr * t[2] - vi * t[3];
                o2i[q] = vr * t[3] + vi * t[2];
                o3r[q] = zr * t[4] - zi * t[5];
                o3i[q] = zr * t[5] + zi * t[4];
            }
        }
    }
}

#[derive(Clone, Copy)]
struct Spectrum {
    re: [f32; HALF],
    im: [f32; HALF],
}
const NONE: Spectrum = Spectrum { re: [0.0; HALF], im: [0.0; HALF] };
type Both = [Spectrum; 2]; // left ear, right ear

/// to += a * h
#[inline]
fn add_times(a: &Spectrum, h: &Spectrum, to: &mut Spectrum) {
    for k in 0..HALF {
        to.re[k] += a.re[k] * h.re[k] - a.im[k] * h.im[k];
        to.im[k] += a.re[k] * h.im[k] + a.im[k] * h.re[k];
    }
}

/// `taps` of f, times `front` (a spectrum of BINS), its end faded out.
fn shaped(long: &Long, f: &[f32], front: &[C], taps: usize) -> Vec<f32> {
    let mut v = long.of(f);
    v.iter_mut().zip(front).for_each(|(a, b)| *a = a.times(*b));
    long.run(&mut v, true);
    const FADE: usize = 64;
    (0..taps).map(|i| v[i].re * if i + FADE < taps { 1.0 } else { 0.5 + 0.5 * (PI * ((i + FADE - taps) as f32 + 1.0) / FADE as f32).cos() }).collect()
}

fn spectrum_of(fft: &Fft, taps: &[f32]) -> Spectrum {
    let (mut re, mut im) = ([0f32; FFT], [0f32; FFT]);
    re[..taps.len()].copy_from_slice(taps);
    fft.run(&mut re, &mut im);
    let mut s = NONE;
    s.re.copy_from_slice(&re[..HALF]);
    s.im.copy_from_slice(&im[..HALF]);
    s
}

/// The lowest octaves: too slow for a filter this long, and nothing ears change. As strong and as late as just above.
fn deepen(s: &mut Spectrum, rate: f32) {
    let at = (140.0 * FFT as f32 / rate) as usize + 1;
    let (level, phase) = (s.re[at].hypot(s.im[at]), s.im[at].atan2(s.re[at]) / at as f32);
    for k in 0..at {
        s.re[k] = level * (phase * k as f32).cos();
        s.im[k] = level * (phase * k as f32).sin();
    }
}

/// First reflections: the source mirrored in each surface, heard from where its mirror image is, later and duller. The listener's
/// head is at 0; metres right, ahead, up.
fn reflections(azimuth: f32, rate: f32) -> Option<Pair> {
    let a = azimuth * PI / 180.0;
    let d = DISTANCE;
    let at = [d * a.sin(), d * a.cos(), 0.0];
    // Desk, floor, ceiling, left, right, front, back: across which axis, where, what it keeps.
    let walls = [(2, -0.45, 0.5), (2, -1.2, 0.45), (2, 1.3, 0.7), (0, -1.7, 0.7), (0, 2.3, 0.7), (1, d + 0.5, 0.7), (1, -2.4, 0.6)];
    let mut out = Pair([vec![0f32; TAPS * PARTS], vec![0f32; TAPS * PARTS]]);
    for (axis, place, keeps) in walls {
        let mut m: [f32; 3] = at;
        m[axis] = 2.0 * place - m[axis];
        let far = (m[0] * m[0] + m[1] * m[1] + m[2] * m[2]).sqrt();
        let late = (far - d) / 343.0 * rate;
        let one = ears::at(m[0].atan2(m[1]) * 180.0 / PI, (m[2] / far).clamp(-1.0, 1.0).asin() * 180.0 / PI)?;
        let (whole, part, gain) = (late as usize, late.fract(), keeps * d / far * 1.6);
        for (from, to) in one.0.iter().zip(&mut out.0) {
            let mut dull = 0.0;
            for (i, x) in from.iter().enumerate().take_while(|(i, _)| i + whole + 1 < TAPS * PARTS) {
                dull += (x - dull) * 0.6;
                to[i + whole] += dull * gain * (1.0 - part);
                to[i + whole + 1] += dull * gain * part;
            }
        }
    }
    Some(out)
}

/// What the ears and the room do to a sound from each direction a screen has.
struct Tables {
    direct: Vec<Both>,         // [degrees + SIDE]
    walls: Vec<[Both; PARTS]>, // [(degrees + SIDE) / 2]
}
impl Tables {
    fn new(fft: &Fft, rate: f32) -> Option<Tables> {
        let long = Long::new();
        let front = long.of(&ears::correction(&long, rate, FORWARD, COLOUR, 27)?);
        debug_assert!(front.len() == BINS);
        let mut t = Tables { direct: Vec::new(), walls: Vec::new() };
        for i in 0..=2 * SIDE {
            let az = i as f32 - SIDE as f32;
            let p = ears::at(az, 0.0)?;
            let mut both = [NONE; 2];
            for (to, f) in both.iter_mut().zip(&p.0) {
                *to = spectrum_of(fft, &shaped(&long, f, &front, TAPS));
                deepen(to, rate);
            }
            t.direct.push(both);
            if i % 2 == 0 {
                let p = reflections(az, rate)?;
                let mut parts = [[NONE; 2]; PARTS];
                for (ear, f) in p.0.iter().enumerate() {
                    let f = shaped(&long, f, &front, TAPS * PARTS);
                    for (part, taps) in f.chunks_exact(TAPS).enumerate() {
                        parts[part][ear] = spectrum_of(fft, taps);
                    }
                }
                t.walls.push(parts);
            }
        }
        // As loud as the app over the headphones by itself: straight ahead, each octave counting the same.
        let (mut power, mut weight) = (0f64, 0f64);
        for k in 1..HALF {
            let hz = k as f64 * rate as f64 / FFT as f64;
            if !(40.0..=10000.0).contains(&hz) {
                continue;
            }
            let p = |s: &Spectrum| (s.re[k] * s.re[k] + s.im[k] * s.im[k]) as f64 / hz / 2.0;
            for ear in 0..2 {
                power += p(&t.direct[SIDE][ear]);
                power += t.walls[SIDE / 2].iter().map(|w| (USUAL_ROOM * USUAL_ROOM) as f64 * p(&w[ear])).sum::<f64>();
            }
            weight += 1.0 / hz;
        }
        let level = (weight / power).sqrt() as f32;
        for s in t.direct.iter_mut().flatten().chain(t.walls.iter_mut().flatten().flatten()) {
            s.re.iter_mut().chain(&mut s.im).for_each(|v| *v *= level);
        }
        Some(t)
    }
}

pub struct Phones {
    rate: f32,
    fft: Fft,
    window: [f32; FRAME],
    tables: Tables,
    s: State,
}

/// What of the sound so far there is.
struct State {
    into: [[f32; FRAME]; 2],
    next: [[f32; HOP]; 2],
    out: [[f32; HOP]; 2],
    sum: [Line; 2],
    fill: usize,
    silent: u32,
    at: Option<At>,
    aimed: Option<At>,
    ears: [Both; 3], // of what both sides share, of the left's, of the right's
    walls: [Both; PARTS],
    past: Vec<Spectrum>,
    now: usize,
    powers: [[f32; HALF]; 3], // left, right, both at once
    late: Late,
    high: [f32; 2],
    limit: Limit,
    tone: Tone,
    dry: [Vec<f32>; 2], // as it came, as late as the rest
    dry_at: usize,
    mix: f32,
    muffle: Muffle,
}
impl State {
    fn new(rate: f32) -> State {
        State {
            into: [[0.0; FRAME]; 2],
            next: [[0.0; HOP]; 2],
            out: [[0.0; HOP]; 2],
            sum: [[0.0; FFT]; 2],
            fill: 0,
            silent: 0,
            at: None,
            aimed: None,
            ears: [[NONE; 2]; 3],
            walls: [[NONE; 2]; PARTS],
            past: vec![NONE; BACK],
            now: 0,
            powers: [[0.0; HALF]; 3],
            late: Late::new(),
            high: [0.0; 2],
            limit: Limit::new(),
            tone: Tone::new(rate),
            dry: [vec![0.0; LATE], vec![0.0; LATE]],
            dry_at: 0,
            mix: -1.0,
            muffle: Muffle::new(rate),
        }
    }
}

fn edge(at: &At) -> f32 {
    // A side alone is as loud as it was over the app's own headphones; side by side they are one source again, and it is half of that.
    0.5 + 0.2071 * ((at.right - at.left) / 2.0 / 0.2).clamp(0.0, 1.0)
}

impl Phones {
    pub fn new(rate: u32) -> Result<Phones, String> {
        if !(16000..=200000).contains(&rate) {
            return Err(format!("no sound at {rate} Hz"));
        }
        let (fft, rate) = (Fft::new(), rate as f32);
        let tables = Tables::new(&fft, rate).ok_or("no measured ears are installed (libmysofa)")?;
        // The four a sample is in: 1.
        let window = std::array::from_fn(|i| 0.25 * (1.0 - (2.0 * PI * (i as f32 + 0.5) / FRAME as f32).cos()));
        Ok(Phones { rate, fft, window, tables, s: State::new(rate) })
    }
    pub fn reset(&mut self) {
        self.s = State::new(self.rate);
    }

    /// In place. `plain`: as it came, as late, but for the muffle.
    pub fn run(&mut self, to: At, l: &mut [f32], r: &mut [f32]) {
        let n = l.len();
        let want = if to.plain { 0.0 } else { 1.0 };
        if self.s.mix < 0.0 {
            self.s.mix = want;
        }
        let mut late = [[0f32; 2]; 256];
        for from in (0..n).step_by(256) {
            let some = 256.min(n - from);
            for i in 0..some {
                let at = self.s.dry_at;
                late[i] = [std::mem::replace(&mut self.s.dry[0][at], l[from + i]), std::mem::replace(&mut self.s.dry[1][at], r[from + i])];
                self.s.dry_at = (at + 1) % LATE;
            }
            let (l, r) = (&mut l[from..from + some], &mut r[from..from + some]);
            self.s.tone.run(to.height, l, r);
            let mut done = 0;
            while done < some {
                let k = (some - done).min(HOP - self.s.fill);
                let f = self.s.fill;
                for (c, x) in [&mut *l, &mut *r].into_iter().enumerate() {
                    self.s.next[c][f..f + k].copy_from_slice(&x[done..done + k]);
                    x[done..done + k].copy_from_slice(&self.s.out[c][f..f + k]);
                }
                done += k;
                self.s.fill += k;
                if self.s.fill == HOP {
                    self.s.fill = 0;
                    self.hop(to);
                }
            }
            if self.s.mix < 1.0 || want < 1.0 {
                let step = if want > self.s.mix { 1.0 } else { -1.0 } / (0.04 * self.rate);
                for i in 0..some {
                    self.s.mix = if self.s.mix == want { want } else { (self.s.mix + step).clamp(0.0, 1.0) };
                    l[i] = late[i][0] + (l[i] - late[i][0]) * self.s.mix;
                    r[i] = late[i][1] + (r[i] - late[i][1]) * self.s.mix;
                }
            }
        }
        self.s.muffle.run(to.muffle, l, r);
    }

    /// The spectra for where it is now: between the two nearest directions, with the loudness and the dullness of being away.
    fn aim(&mut self, at: At) {
        if self.s.aimed == Some(at) {
            return;
        }
        self.s.aimed = Some(at);
        let gain = 10f32.powf(-at.quieter / 20.0);
        // Away, a little duller too: a low pass, 10 kHz at 6 dB.
        let a = if at.quieter > 0.01 { 1.0 - (-2.0 * PI * (60000.0 / at.quieter / self.rate).min(4.0)).exp() } else { 1.0 };
        let mut away = NONE;
        for k in 0..HALF {
            let w = 2.0 * PI * k as f32 / FFT as f32;
            let (dr, di) = (1.0 - (1.0 - a) * w.cos(), (1.0 - a) * w.sin());
            let n = dr * dr + di * di;
            away.re[k] = gain * a * dr / n;
            away.im[k] = -gain * a * di / n;
        }
        let between = |p: &Spectrum, q: &Spectrum, f: f32, level: f32, o: &mut Spectrum| {
            for k in 0..HALF {
                let (re, im) = ((p.re[k] + (q.re[k] - p.re[k]) * f) * level, (p.im[k] + (q.im[k] - p.im[k]) * f) * level);
                o.re[k] = re * away.re[k] - im * away.im[k];
                o.im[k] = re * away.im[k] + im * away.re[k];
            }
        };
        let mid = (at.left + at.right) / 2.0;
        let side = SIDE as f32;
        for (s, x) in [mid, at.left, at.right].into_iter().enumerate() {
            let d = degrees_at(x).clamp(-side, side) + side;
            let i = (d as usize).min(2 * SIDE - 1);
            for ear in 0..2 {
                between(&self.tables.direct[i][ear], &self.tables.direct[i + 1][ear], d - i as f32, if s == 0 { 1.0 } else { edge(&at) }, &mut self.s.ears[s][ear]);
            }
        }
        let d = (degrees_at(mid).clamp(-side, side) + side) / 2.0;
        let i = (d as usize).min(SIDE - 1);
        for part in 0..PARTS {
            for ear in 0..2 {
                between(&self.tables.walls[i][part][ear], &self.tables.walls[i + 1][part][ear], d - i as f32, at.room, &mut self.s.walls[part][ear]);
            }
        }
    }

    fn hop(&mut self, to: At) {
        // It glides (25 ms): the window's steps are frames, the ear hears them.
        let glide = 1.0 - (-(HOP as f32) / (0.025 * self.rate)).exp();
        let go = |v: f32, w: f32, near: f32| if (w - v).abs() * (1.0 - glide) < near { w } else { v + (w - v) * glide };
        let at = match self.s.at {
            None => to,
            Some(a) => At {
                left: go(a.left, to.left, 1e-3),
                right: go(a.right, to.right, 1e-3),
                quieter: go(a.quieter, to.quieter, 0.02),
                room: go(a.room, to.room, 1e-3),
                height: go(a.height, to.height, 1e-3),
                ..to
            },
        };
        self.s.at = Some(at);

        let mut most = 0f32;
        for (into, next) in self.s.into.iter_mut().zip(&self.s.next) {
            into.copy_within(HOP.., 0);
            into[FRAME - HOP..].copy_from_slice(next);
            most = next.iter().fold(most, |m, v| m.max(v.abs()));
        }
        self.s.silent = if most > 1e-6 { 0 } else { self.s.silent.saturating_add(1) };
        if self.s.silent > 600 {
            // More than a second of nothing: the room is quiet too.
            self.s.out = [[0.0; HOP]; 2];
            return;
        }
        self.aim(At { height: 0.0, muffle: 0.0, plain: false, ..at });

        let (mut re, mut im) = ([0f32; FFT], [0f32; FFT]);
        let s = &mut self.s;
        for i in 0..FRAME {
            re[i] = s.into[0][i] * self.window[i];
            im[i] = s.into[1][i] * self.window[i];
        }
        self.fft.run(&mut re, &mut im); // both sides in one: a real signal's halves mirror each other
        let (mut l, mut r, mut shared) = (NONE, NONE, NONE);
        for k in 0..HALF {
            let m = (FFT - k) & (FFT - 1);
            l.re[k] = (re[k] + re[m]) / 2.0;
            l.im[k] = (im[k] - im[m]) / 2.0;
            r.re[k] = (im[k] + im[m]) / 2.0;
            r.im[k] = (re[m] - re[k]) / 2.0;
        }
        // What both have alike, band by band: 1: the same, as loud; 0: nothing in common, or on one side.
        let ease = 1.0 - (-(HOP as f32) / (0.02 * self.rate)).exp();
        let (mut power, mut alike, mut take) = ([0f32; HALF + 4], [0f32; HALF + 4], [0f32; HALF]);
        let [ll, rr, lr] = &mut s.powers;
        for k in 0..HALF {
            ll[k] += (l.re[k] * l.re[k] + l.im[k] * l.im[k] - ll[k]) * ease + 1e-20;
            rr[k] += (r.re[k] * r.re[k] + r.im[k] * r.im[k] - rr[k]) * ease + 1e-20;
            lr[k] += (l.re[k] * r.re[k] + l.im[k] * r.im[k] - lr[k]) * ease + 1e-20;
            power[k + 2] = ll[k] + rr[k];
            alike[k + 2] = 2.0 * lr[k];
        }
        for k in 0..HALF {
            let p = 1e-12 + power[k] + power[k + 1] + power[k + 2] + power[k + 3] + power[k + 4];
            let a = alike[k] + alike[k + 1] + alike[k + 2] + alike[k + 3] + alike[k + 4];
            take[k] = (a / p).clamp(0.0, 1.0);
        }
        let edge = edge(&at);
        s.now = (s.now + 1) % BACK;
        let all = &mut s.past[s.now]; // for the room, from the middle
        for k in 0..HALF {
            shared.re[k] = (l.re[k] + r.re[k]) / 2.0 * take[k];
            shared.im[k] = (l.im[k] + r.im[k]) / 2.0 * take[k];
            l.re[k] -= shared.re[k];
            l.im[k] -= shared.im[k];
            r.re[k] -= shared.re[k];
            r.im[k] -= shared.im[k];
            all.re[k] = shared.re[k] + edge * (l.re[k] + r.re[k]);
            all.im[k] = shared.im[k] + edge * (l.im[k] + r.im[k]);
        }
        let mut ear = [NONE; 2];
        for (e, to) in ear.iter_mut().enumerate() {
            add_times(&shared, &s.ears[0][e], to);
            add_times(&l, &s.ears[1][e], to);
            add_times(&r, &s.ears[2][e], to);
            if at.room > 0.0 {
                for part in 0..PARTS {
                    add_times(&s.past[(s.now + BACK - part * (FRAME / HOP)) % BACK], &s.walls[part][e], to);
                }
            }
        }
        // Both ears back in one, too.
        for k in 0..HALF {
            let (lr, li, rr, ri) = (ear[0].re[k], ear[0].im[k], ear[1].re[k], ear[1].im[k]);
            re[k] = lr - ri;
            im[k] = li + rr;
            if k > 0 && k < FFT / 2 {
                re[FFT - k] = lr + ri;
                im[FFT - k] = rr - li;
            }
        }
        self.fft.run(&mut im, &mut re); // swapped: the way back
        for i in 0..FFT {
            s.sum[0][i] += re[i] / FFT as f32;
            s.sum[1][i] += im[i] / FFT as f32;
        }

        let (up, down) = (at.height.max(0.0), (-at.height).max(0.0));
        let wet = 0.3 * at.room * (1.0 + 1.2 * up - 0.4 * down) * 10f32.powf(-at.quieter / 20.0);
        for i in 0..HOP {
            // Of a high window only the highs: air, not a hall.
            let (l, r) = (s.into[0][i], s.into[1][i]);
            s.high[0] += (l - s.high[0]) * 0.18;
            s.high[1] += (r - s.high[1]) * 0.18;
            let (p, q) = s.late.step((l - up * s.high[0]) * wet, (r - up * s.high[1]) * wet, up);
            s.sum[0][i] += p;
            s.sum[1][i] += q;
        }
        for c in 0..2 {
            s.out[c].copy_from_slice(&s.sum[c][..HOP]);
            s.sum[c].copy_within(HOP.., 0);
            s.sum[c][FFT - HOP..].fill(0.0);
        }
        let [a, b] = &mut s.out;
        s.limit.run(a, b, self.rate);
    }
}
