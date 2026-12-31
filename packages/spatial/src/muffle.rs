//! A minimized window, as if behind a door: quieter and without its highs. How much is a setting, and at 0 it is the app's own sound,
//! to the bit: minimizing is also the quick way to hear a window as it was made.

const MOST_DB: f32 = 14.0;
const OPEN_HZ: f32 = 18000.0;
const SHUT_HZ: f32 = 600.0;

/// dB down and the frequency from which it is dull, for the page too.
pub fn of(much: f32) -> (f32, f32) {
    (MOST_DB * much, OPEN_HZ * (SHUT_HZ / OPEN_HZ).powf(much))
}

#[allow(dead_code)]
pub struct Muffle {
    rate: f32,
    now: f32, // below 0: nothing heard yet
    low: [[f32; 2]; 2],
}

#[allow(dead_code)]
impl Muffle {
    pub fn new(rate: f32) -> Muffle {
        Muffle { rate, now: -1.0, low: [[0.0; 2]; 2] }
    }
    pub fn run(&mut self, to: f32, l: &mut [f32], r: &mut [f32]) {
        if self.now < 0.0 {
            self.now = to;
        }
        if self.now == 0.0 && to == 0.0 {
            // At rest it only keeps up, so that it starts without a click.
            if let (Some(a), Some(b)) = (l.last(), r.last()) {
                self.low = [[*a; 2], [*b; 2]];
            }
            return;
        }
        let n = l.len();
        for from in (0..n).step_by(32) {
            let end = (from + 32).min(n);
            let next = self.now + (to - self.now) * (1.0 - (-((end - from) as f32) / (0.06 * self.rate)).exp());
            let next = if (to - next).abs() < 1e-4 { to } else { next };
            let (a, b) = (self.now, next);
            self.now = next;
            let k = 1.0 - (-2.0 * std::f32::consts::PI * of(b).1.min(self.rate * 0.45) / self.rate).exp();
            for i in from..end {
                let m = a + (b - a) * (i + 1 - from) as f32 / (end - from) as f32;
                let (gain, dull) = (10f32.powf(-MOST_DB * m / 20.0), (m * 12.0).min(1.0));
                for (v, low) in [&mut l[i], &mut r[i]].into_iter().zip(&mut self.low) {
                    low[0] += (*v - low[0]) * k + 1e-18;
                    low[1] += (low[0] - low[1]) * k;
                    *v = (*v + (low[1] - *v) * dull) * gain;
                }
            }
        }
    }
}
