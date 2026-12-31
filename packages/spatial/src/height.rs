//! Up and down by tone: two speakers, or somebody else's ears, can't put a sound above or below, but what is above sounds
//! crisper and what is below duller to everybody. So this is a cue and no more:
//!
//!     up     8 kHz raised, 4 to 6 kHz taken out
//!     down   7 to 9 kHz taken out, and the bass comes back from the chest and the desk a millisecond later: a dip near 500 Hz
//!
//! A window in the middle, or as high as the screen, is left alone, to the bit. Shared with the settings page, which draws it.

const PI: f32 = std::f32::consts::PI;

struct Bell {
    hz: f32,
    q: f32,
    up: f32,   // dB at the top of the screen
    down: f32, // dB at its bottom
}
const BELLS: [Bell; 3] = [
    Bell { hz: 8000.0, q: 1.2, up: 8.0, down: 0.0 },
    Bell { hz: 4900.0, q: 1.7, up: -9.0, down: 0.0 },
    Bell { hz: 8000.0, q: 2.2, up: 0.0, down: -11.0 },
];
const BOUNCE_S: f32 = 0.001;
const BOUNCE: f32 = 0.3;
const BOUNCE_HZ: f32 = 1200.0; // above that it is lost in clothes and wood

fn db_of(b: &Bell, h: f32) -> f32 {
    b.up * h.max(0.0) + b.down * (-h).max(0.0)
}

/// How far up (1) or down (-1) a window counts as: its middle, none for the first bit.
pub fn of(top: f32, bottom: f32) -> f32 {
    let m = ((top.clamp(-1.5, 1.5) + bottom.clamp(-1.5, 1.5)) / 2.0).clamp(-1.0, 1.0);
    m.signum() * ((m.abs() - 0.04) / 0.76).clamp(0.0, 1.0) // full where a small window can get to
}

/// dB at a frequency, for the picture of it.
#[allow(dead_code)]
pub fn level(h: f32, hz: f32) -> f32 {
    let mut db = 0.0;
    for b in &BELLS {
        let (a, w) = (10f32.powf(db_of(b, h) / 40.0), hz / b.hz);
        // The analogue bell: (s^2 + s A/Q + 1) / (s^2 + s/(A Q) + 1)
        let (re, up, dn) = (1.0 - w * w, w * a / b.q, w / (a * b.q));
        db += 10.0 * ((re * re + up * up) / (re * re + dn * dn)).log10();
    }
    let (g, w) = (BOUNCE * (-h).max(0.0), 2.0 * PI * hz * BOUNCE_S);
    let (lr, li) = { let x = hz / BOUNCE_HZ; let d = 1.0 + x * x; (1.0 / d, -x / d) };
    let (cr, ci) = (w.cos() - 1.0, -w.sin());
    let (re, im) = (1.0 + g * (lr * cr - li * ci), g * (lr * ci + li * cr));
    db + 10.0 * (re * re + im * im).max(1e-9).log10()
}

#[derive(Default, Clone, Copy)]
struct Turn {
    a1: f32,
    a2: f32,
    a3: f32,
    m1: f32,
}

#[allow(dead_code)]
pub struct Tone {
    rate: f32,
    h: f32,
    turns: [Turn; BELLS.len()],
    kept: [[[f32; 2]; BELLS.len()]; 2],
    line: [Vec<f32>; 2], // the bass of the last millisecond
    at: usize,
    low: [f32; 2],
    ease: f32,
}

#[allow(dead_code)]
impl Tone {
    pub fn new(rate: f32) -> Tone {
        let n = (BOUNCE_S * rate).round() as usize;
        Tone { rate, h: 0.0, turns: Default::default(), kept: Default::default(), line: [vec![0.0; n], vec![0.0; n]], at: 0, low: [0.0; 2], ease: 1.0 - (-2.0 * PI * BOUNCE_HZ / rate).exp() }
    }
    pub fn reset(&mut self) {
        *self = Tone::new(self.rate);
    }
    /// Turned to a height; the filters are of a kind that may turn while they sound.
    fn turn(&mut self, h: f32) {
        self.h = h;
        for (b, t) in BELLS.iter().zip(&mut self.turns) {
            let hz = b.hz.min(self.rate * 0.45);
            let (a, g) = (10f32.powf(db_of(b, h) / 40.0), (PI * hz / self.rate).tan());
            let k = 1.0 / (b.q * a);
            t.a1 = 1.0 / (1.0 + g * (g + k));
            t.a2 = g * t.a1;
            t.a3 = g * t.a2;
            t.m1 = k * (a * a - 1.0);
        }
    }
    /// In place, on the way to height `to`. Nothing is touched while it is 0.
    pub fn run(&mut self, to: f32, l: &mut [f32], r: &mut [f32]) {
        if self.h == 0.0 && to == 0.0 {
            self.kept = Default::default();
            return self.listen(l, r);
        }
        let n = l.len();
        for from in (0..n).step_by(32) {
            let to_ = from + 32.min(n - from);
            let next = self.h + (to - self.h) * (1.0 - (-((to_ - from) as f32) / (0.02 * self.rate)).exp());
            if next != self.h || self.turns[0].a1 == 0.0 {
                self.turn(if (to - next).abs() < 2e-4 { to } else { next });
            }
            let bounce = BOUNCE * (-self.h).max(0.0);
            for i in from..to_ {
                for (c, v) in [&mut l[i], &mut r[i]].into_iter().enumerate() {
                    self.low[c] += (*v - self.low[c]) * self.ease;
                    let late = std::mem::replace(&mut self.line[c][self.at], self.low[c]);
                    let mut x = *v + bounce * (late - self.low[c]);
                    for (t, k) in self.turns.iter().zip(&mut self.kept[c]) {
                        let v3 = x - k[1];
                        let v1 = t.a1 * k[0] + t.a2 * v3;
                        let v2 = k[1] + t.a2 * k[0] + t.a3 * v3;
                        *k = [2.0 * v1 - k[0] + 1e-18, 2.0 * v2 - k[1] + 1e-18];
                        x += t.m1 * v1;
                    }
                    *v = x;
                }
                self.at = (self.at + 1) % self.line[0].len();
            }
        }
    }
    /// At rest it only keeps up with the bass, so that it starts without a click.
    fn listen(&mut self, l: &[f32], r: &[f32]) {
        for (a, b) in l.iter().zip(r) {
            self.low[0] += (a - self.low[0]) * self.ease;
            self.low[1] += (b - self.low[1]) * self.ease;
            self.line[0][self.at] = self.low[0];
            self.line[1][self.at] = self.low[1];
            self.at = (self.at + 1) % self.line[0].len();
        }
    }
}
