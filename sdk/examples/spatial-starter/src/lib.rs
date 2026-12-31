//! The smallest spatial sound engine: a window's sides, its height, out of sight, minimized. README.md.

use std::cell::RefCell;

wit_bindgen::generate!({ path: "wit", world: "spatial" });

use exports::stillwater::plugin::plugin;
use exports::stillwater::plugin::spatial_engine::{self, Place, Setup};
use stillwater::plugin::settings;
use stillwater::plugin::types::Value;

fn number(key: &str, or: f32) -> f32 {
    match settings::get(key) {
        Some(Value::Integer(n)) => n as f32,
        Some(Value::Number(n)) => n as f32,
        _ => or,
    }
}

/// How it sounds just now, or is to: the app's left in each speaker, its right in each, then what is under
/// 2.5 kHz times the one and what is over it times the other.
type Sound = [f32; 6];

struct Engine {
    now: Option<Sound>,
    glide: f32,     // a sample's step towards where it is to be
    low: [f32; 2],  // each side's lows, a one-pole filter
    split: f32,
    tilt: f32,      // settings
    minimized: f32,
}

impl Engine {
    fn read(&mut self) {
        self.tilt = number("tilt", 60.0) / 100.0;
        self.minimized = number("minimized", 6.0);
    }
    fn wants(&self, p: &Place) -> Sound {
        let db = |v: f32| 10f32.powf(v / 20.0);
        if p.minimized {
            let g = db(-self.minimized);  // (0 dB: as the app made it)
            return [g, 0.0, 0.0, g, 1.0, 1.0];
        }
        let edge = |v: f32| if v.abs() > 0.98 { v.signum() } else { v };  // a frame's width from the edge is at it
        let (l, r) = (edge(p.left), edge(p.right));
        let g = [(1.0 - l) / 2.0, (1.0 + l) / 2.0, (1.0 - r) / 2.0, (1.0 + r) / 2.0];
        // Both sides in one speaker would be louder than the app at its loudest.
        let level = db(-6.0 * p.away.clamp(0.0, 2.0)) / (g[0] + g[2]).max(g[1] + g[3]).max(1.0);
        let height = (edge(p.top) + edge(p.bottom)) / 2.0;  // -1 the bottom edge, 0 the middle or all of it, 1 the top
        [g[0] * level, g[1] * level, g[2] * level, g[3] * level,
            // Only ever less of one, never more of the other: the app may be as loud as can be already.
            db(-3.0 * self.tilt * height.clamp(0.0, 1.0)), db(-10.0 * self.tilt * (-height).clamp(0.0, 1.0))]
    }
}

thread_local! { static ENGINE: RefCell<Option<Engine>> = const { RefCell::new(None) }; }
struct Plugin;

impl spatial_engine::Guest for Plugin {
    fn start(s: Setup) -> Result<u32, String> {
        let rate = s.rate as f32;
        let part = |seconds: f32| 1.0 - (-1.0 / (seconds * rate)).exp();
        let mut e = Engine { now: None, glide: part(0.015), low: [0.0; 2], split: part(1.0 / (6.2832 * 2500.0)), tilt: 0.0, minimized: 0.0 };
        e.read();
        ENGINE.with(|x| *x.borrow_mut() = Some(e));
        Ok(0)  // it comes out at once
    }

    fn process(at: Place, mut left: Vec<f32>, mut right: Vec<f32>) -> (Vec<f32>, Vec<f32>) {
        #[cfg(any(feature = "traps", feature = "hangs"))]
        {   // After three seconds of sound, so in use already.
            thread_local! { static HEARD: std::cell::Cell<usize> = const { std::cell::Cell::new(0) }; }
            let n = HEARD.get() + left.len();
            HEARD.set(n);
            if cfg!(feature = "traps") && n > 144_000 { panic!("a fault, to see what happens") }
            while cfg!(feature = "hangs") && n > 144_000 { std::hint::black_box(n); }
        }
        ENGINE.with(|x| {
            let mut x = x.borrow_mut();
            let Some(e) = x.as_mut() else { return };
            let to = e.wants(&at);
            let mut now = e.now.unwrap_or(to);
            for (l, r) in left.iter_mut().zip(right.iter_mut()) {
                for (n, t) in now.iter_mut().zip(to) {
                    *n += (t - *n) * e.glide;
                    if (t - *n).abs() < 1e-5 { *n = t }  // there: exactly
                }
                let mut tone = |v: f32, side: usize| {
                    e.low[side] += (v - e.low[side]) * e.split;
                    if now[4] == 1.0 && now[5] == 1.0 { v } else { e.low[side] * now[4] + (v - e.low[side]) * now[5] }
                };
                let (a, b) = (tone(*l, 0), tone(*r, 1));
                *l = a * now[0] + b * now[2];
                *r = a * now[1] + b * now[3];
            }
            e.now = Some(now);
        });
        (left, right)
    }

    fn reset() {
        ENGINE.with(|x| if let Some(e) = x.borrow_mut().as_mut() { (e.now, e.low) = (None, [0.0; 2]) });
    }
}

impl plugin::Guest for Plugin {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> { Ok(()) }
    fn stash() -> Vec<u8> { Vec::new() }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {
        ENGINE.with(|x| if let Some(e) = x.borrow_mut().as_mut() { e.read() });
    }
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> { Err("no commands".into()) }
}

export!(Plugin);
