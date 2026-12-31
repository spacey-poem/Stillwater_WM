//! What comes after a room's first reflections: four delays fed back into one another, duller each time round. Higher up it is
//! brighter, longer and more of it: the air over a window near the ceiling.

const LENGTHS: [usize; 4] = [1433, 1601, 1867, 2053];

pub struct Late {
    line: [Vec<f32>; 4],
    at: [usize; 4],
    damp: [f32; 4],
}

impl Late {
    pub fn new() -> Late {
        Late { line: LENGTHS.map(|n| vec![0.0; n]), at: [0; 4], damp: [0.0; 4] }
    }
    pub fn clear(&mut self) {
        self.line.iter_mut().for_each(|l| l.fill(0.0));
        (self.at, self.damp) = ([0; 4], [0.0; 4]);
    }
    /// One sample in, `air` 0 to 1; what it adds to each side.
    #[inline]
    pub fn step(&mut self, l: f32, r: f32, air: f32) -> (f32, f32) {
        let mut sum = 0.0;
        for k in 0..4 {
            self.damp[k] += (self.line[k][self.at[k]] - self.damp[k]) * (0.45 + 0.4 * air);
            sum += self.damp[k];
        }
        for k in 0..4 {
            self.line[k][self.at[k]] = (if k & 1 == 0 { l } else { r }) + (0.6 + 0.16 * air) * (self.damp[k] - sum / 2.0) + 1e-18;
            self.at[k] = if self.at[k] + 1 == LENGTHS[k] { 0 } else { self.at[k] + 1 };
        }
        (self.damp[0] + self.damp[2], self.damp[1] + self.damp[3])
    }
}

/// Loud apps are at full scale already, and what is added here adds: turned down for that moment, never cut off.
pub struct Limit(f32);

impl Limit {
    pub fn new() -> Limit {
        Limit(1.0)
    }
    pub fn idle(&self) -> bool {
        self.0 == 1.0
    }
    /// Untouched, to the bit, while nothing is over full scale.
    pub fn run(&mut self, l: &mut [f32], r: &mut [f32], rate: f32) {
        let n = l.len();
        let peak = l.iter().chain(r.iter()).fold(0f32, |m, v| m.max(v.abs()));
        let from = self.0;
        let want = if peak * from > 0.98 && (from < 1.0 || peak > 1.0) { 0.98 / peak } else { (from + n as f32 / (0.3 * rate)).min(1.0).min(0.98 / peak.max(0.98)) };
        self.0 = want;
        if from == 1.0 && want == 1.0 {
            return;
        }
        for (i, (a, b)) in l.iter_mut().zip(r.iter_mut()).enumerate() {
            let g = from + (want - from) * ((i + 1) as f32 / 32.0).min(1.0);
            *a = (*a * g).clamp(-1.0, 1.0);
            *b = (*b * g).clamp(-1.0, 1.0);
        }
    }
}
