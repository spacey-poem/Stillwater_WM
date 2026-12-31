//! Measured ears made fit for a screen: their colour mostly taken out again, what tells the sides (and ahead from behind) kept.
//! All of it once, in `start`.

use crate::stillwater::plugin::ears;

pub const BINS: usize = 4096;
const PI: f32 = std::f32::consts::PI;

pub struct Pair(pub [Vec<f32>; 2]); // left ear, right ear

pub fn at(azimuth: f32, elevation: f32) -> Option<Pair> {
    ears::at(azimuth, elevation).map(|r| Pair([r.left, r.right]))
}

#[derive(Clone, Copy, Default)]
pub struct C {
    pub re: f32,
    pub im: f32,
}
impl C {
    pub fn times(self, o: C) -> C {
        C { re: self.re * o.re - self.im * o.im, im: self.re * o.im + self.im * o.re }
    }
    pub fn power(self) -> f32 {
        self.re * self.re + self.im * self.im
    }
}

/// A transform of BINS points, for the tables; the sound's own is in phones.rs.
pub struct Long {
    turns: Vec<C>,
}
impl Long {
    pub fn new() -> Long {
        Long { turns: (0..BINS / 2).map(|k| { let a = -2.0 * std::f64::consts::PI * k as f64 / BINS as f64; C { re: a.cos() as f32, im: a.sin() as f32 } }).collect() }
    }
    pub fn run(&self, v: &mut [C], back: bool) {
        let n = v.len();
        let mut j = 0;
        for i in 1..n {
            let mut bit = n >> 1;
            while j & bit != 0 {
                j ^= bit;
                bit >>= 1;
            }
            j ^= bit;
            if i < j {
                v.swap(i, j);
            }
        }
        let mut len = 2;
        while len <= n {
            for part in v.chunks_exact_mut(len) {
                let (lo, hi) = part.split_at_mut(len / 2);
                for (k, (a, b)) in lo.iter_mut().zip(hi).enumerate() {
                    let mut w = self.turns[k * (BINS / len)];
                    if back {
                        w.im = -w.im;
                    }
                    let t = b.times(w);
                    (*a, *b) = (C { re: a.re + t.re, im: a.im + t.im }, C { re: a.re - t.re, im: a.im - t.im });
                }
            }
            len *= 2;
        }
        if back {
            v.iter_mut().for_each(|c| *c = C { re: c.re / n as f32, im: c.im / n as f32 });
        }
    }
    pub fn of(&self, f: &[f32]) -> Vec<C> {
        let mut v = vec![C::default(); BINS];
        for (c, x) in v.iter_mut().zip(f) {
            c.re = *x;
        }
        self.run(&mut v, false);
        v
    }
}

fn db(v: f32) -> f32 {
    10f32.powf(v / 20.0)
}

/// A pair's power by frequency, both ears' mean.
fn power_of(long: &Long, p: &Pair, rate: f32, lowest: f32) -> Vec<f32> {
    let (l, r) = (long.of(&p.0[0]), long.of(&p.0[1]));
    let mut power: Vec<f32> = (0..=BINS / 2).map(|i| (l[i].power() + r[i].power()) / 2.0).collect();
    // The lowest: there the measuring loudspeaker gives out, not the ears.
    let low = (lowest * BINS as f32 / rate) as usize + 1;
    let at = power[low];
    power[..low].fill(at);
    power
}

/// Its natural log level, smoothed over `width` (a frequency ratio) each way.
fn smooth_log(power: &[f32], width: f32) -> Vec<f32> {
    (0..power.len())
        .map(|i| {
            let (a, b) = ((i as f32 / width) as usize, ((i as f32 * width) as usize + 1).min(power.len() - 1));
            0.5 * (power[a..=b].iter().sum::<f32>() / (b - a + 1) as f32 + 1e-12).ln()
        })
        .collect()
}

/// The minimum-phase filter with these log levels: the cepstrum folded onto positive time.
fn minimum_phase(long: &Long, want: &[f32], taps: usize) -> Vec<f32> {
    let mut c: Vec<C> = (0..BINS).map(|i| C { re: want[if i <= BINS / 2 { i } else { BINS - i }], im: 0.0 }).collect();
    long.run(&mut c, true);
    for i in 1..BINS / 2 {
        c[i] = C { re: c[i].re * 2.0, im: c[i].im * 2.0 };
        c[BINS - i] = C::default();
    }
    long.run(&mut c, false);
    for v in &mut c {
        let e = v.re.exp();
        *v = C { re: e * v.im.cos(), im: e * v.im.sin() };
    }
    long.run(&mut c, true);
    let (hold, fade) = (taps * 3 / 4, (taps / 4) as f32);
    (0..taps).map(|i| c[i].re * if i > hold { 0.5 + 0.5 * (PI * (i - hold) as f32 / fade).cos() } else { 1.0 }).collect()
}

/// The same for every direction of a screen: sound from up to `side` degrees to either side keeps no more than `most` dB of the
/// colour the ears give it, and `forward` times what they do to sound from ahead over sound from behind.
pub fn correction(long: &Long, rate: f32, forward: f32, most: f32, side: i32) -> Option<Vec<f32>> {
    // What these ears do to sound from all around.
    let mut mean = vec![0f32; BINS / 2 + 1];
    let mut weights = 0.0;
    for el in (-40..=80).step_by(20) {
        for az in (-180..180).step_by(20) {
            let weight = (el as f32 * PI / 180.0).cos();
            for (m, p) in mean.iter_mut().zip(power_of(long, &at(az as f32, el as f32)?, rate, 150.0)) {
                *m += p * weight;
            }
            weights += weight;
        }
    }
    mean.iter_mut().for_each(|v| *v /= weights);
    let around = smooth_log(&mean, 1.06);
    let mut ahead = smooth_log(&power_of(long, &at(0.0, 0.0)?, rate, 150.0), 1.12);
    let behind = smooth_log(&power_of(long, &at(180.0, 0.0)?, rate, 150.0), 1.12);
    // Its shape only: more of it must not be louder, or louder would pass for in front.
    let (mut level, mut count) = (0f64, 0f64);
    for i in 0..ahead.len() {
        ahead[i] -= behind[i];
        let hz = i as f64 * rate as f64 / BINS as f64;
        if hz > 200.0 && hz < 12000.0 {
            level += ahead[i] as f64 / hz;
            count += 1.0 / hz;
        }
    }
    ahead.iter_mut().for_each(|v| *v -= (level / count) as f32);

    let mut mean = vec![0f32; BINS / 2 + 1];
    let mut n = 0.0;
    for az in (-side..=side).step_by(3) {
        for (m, p) in mean.iter_mut().zip(power_of(long, &at(az as f32, 0.0)?, rate, 45.0)) {
            *m += p;
        }
        n += 1.0;
    }
    mean.iter_mut().for_each(|v| *v /= n);
    let m = db(most).ln();
    let want: Vec<f32> = smooth_log(&mean, 1.04)
        .into_iter()
        .enumerate()
        .map(|(i, v)| {
            let much = (i as f32 * rate / BINS as f32 / 400.0 - 0.5).clamp(0.0, 1.0); // none to the bass: ears do nothing there
            (much * (v - around[i] + forward * ahead[i]).clamp(-m, m) - v).clamp(db(-18.0).ln(), db(24.0).ln())
        })
        .collect();
    Some(minimum_phase(long, &want, BINS / 2))
}
