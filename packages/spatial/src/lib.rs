//! The built-in spatial sound engine: what an app plays, heard from where its window is (docs/spatial-audio-plan.md). Made only of
//! what any engine gets (sdk/wit/spatial.wit), so another package can take its place (docs/plugins.md "Spatial sound engines").
//!
//!     speakers     app's stereo -> tone for its height -> two gains a side
//!     headphones   the same tone -> measured ears, a screen a metre away in a room (phones.rs), 512 samples later
//!
//! It is a cue to where a window is and never costs quality: a window that fills the screen is left as it is, to the bit, on speakers.

mod ears;
mod height;
mod muffle;
mod phones;
mod room;

use std::cell::RefCell;

wit_bindgen::generate!({ path: "wit", world: "spatial" });

use exports::stillwater::plugin::spatial_engine::{self, Place, Setup};
use exports::stillwater::plugin::plugin;
use stillwater::plugin::settings;
use stillwater::plugin::spatial_types::Output;
use stillwater::plugin::types::Value;

const MOST_QUIETER: f32 = 2.0; // screens away: further is no quieter, it is never gone

#[derive(Clone, Copy)]
struct Set {
    strength: f32, // 0: as the app made it
    height: f32,
    away: f32, // dB a screen
    room: f32,
    minimized: f32, // how quiet and dull a minimized window is; 0: as the app made it
}

fn number(key: &str, or: f32) -> f32 {
    match settings::get(key) {
        Some(Value::Integer(n)) => n as f32,
        Some(Value::Number(n)) => n as f32,
        _ => or,
    }
}
impl Set {
    fn read() -> Set {
        Set { strength: number("strength", 100.0) / 100.0, height: number("height", 70.0) / 100.0, away: number("away", 6.0), room: number("room", 60.0) / 100.0, minimized: number("minimized", 50.0) / 100.0 }
    }
}

/// What an engine goes by: the ends of the window's stereo (-1, 1 over the screen), dB quieter, how high.
#[derive(Clone, Copy, PartialEq)]
pub struct At {
    pub left: f32,
    pub right: f32,
    pub quieter: f32,
    pub height: f32,
    pub room: f32,
    /// Its window is minimized: how much of a muffle is put on it, and nothing else.
    pub muffle: f32,
    pub plain: bool,
}

fn heard(p: &Place, s: &Set) -> At {
    // A window's frame of a few px from the edge is at the edge: its sound stays as it is.
    if p.minimized {
        return At { left: -1.0, right: 1.0, quieter: 0.0, height: 0.0, room: s.room, muffle: s.minimized, plain: true };
    }
    let edge = |v: f32| if v < -0.98 { -1.0 } else if v > 0.98 { 1.0 } else { v };
    At {
        left: -1.0 + (edge(p.left) + 1.0) * s.strength,
        right: 1.0 + (edge(p.right) - 1.0) * s.strength,
        quieter: p.away.clamp(0.0, MOST_QUIETER) * s.away * if s.strength > 0.0 { 1.0 } else { 0.0 },
        height: height::of(p.top, p.bottom) * s.height * s.strength,
        room: s.room,
        muffle: 0.0,
        plain: s.strength <= 0.0,
    }
}

// ---------- between two speakers ----------

struct Speakers {
    rate: f32,
    at: Option<At>,
    gains: [f32; 4],
    tone: height::Tone,
    air: room::Late,
    high: [f32; 2],
    ringing: bool,
    wet: f32,
    limit: room::Limit,
    muffle: muffle::Muffle,
}

/// What of the app's left goes to the left and to the right speaker, and of its right.
fn gains(a: &At) -> [f32; 4] {
    let (l, r) = (a.left.clamp(-1.0, 1.0), a.right.clamp(-1.0, 1.0));
    let g = [(1.0 - l) / 2.0, (1.0 + l) / 2.0, (1.0 - r) / 2.0, (1.0 + r) / 2.0];
    // Never louder than the app at its loudest: with both its sides in one speaker they would add up over full scale.
    let level = 10f32.powf(-a.quieter / 20.0) / (g[0] + g[2]).max(g[1] + g[3]).max(1.0);
    g.map(|v| v * level)
}

impl Speakers {
    fn new(rate: f32) -> Speakers {
        Speakers { rate, at: None, gains: [1.0, 0.0, 0.0, 1.0], tone: height::Tone::new(rate), air: room::Late::new(), high: [0.0; 2], ringing: false, wet: 0.0, limit: room::Limit::new(), muffle: muffle::Muffle::new(rate) }
    }
    fn reset(&mut self) {
        *self = Speakers::new(self.rate);
    }
    fn run(&mut self, to: At, l: &mut [f32], r: &mut [f32]) {
        let n = l.len();
        let mut now = self.at.unwrap_or(to);
        let far = (to.left - now.left).abs().max((to.right - now.right).abs()) > 0.4;
        let ease = 1.0 - (-(n as f32) / (if far { 0.04 } else { 0.006 } * self.rate)).exp();
        let go = |v: f32, w: f32| if (w - v).abs() < 1e-4 { w } else { v + (w - v) * ease };
        let slow = 1.0 - (-(n as f32) / (0.03 * self.rate)).exp();
        let slowly = |v: f32, w: f32| if (w - v).abs() < 1e-3 { w } else { v + (w - v) * slow };
        now = At { left: go(now.left, to.left), right: go(now.right, to.right), quieter: go(now.quieter, to.quieter), height: slowly(now.height, to.height), room: slowly(now.room, to.room), ..to };
        let a = if self.at.is_some() { self.gains } else { gains(&now) };
        let b = gains(&now);
        (self.at, self.gains) = (Some(now), b);

        self.tone.run(to.height, l, r);
        // The air above: only the highs of a high window.
        let wet_of = |a: &At| 0.22 * a.height.max(0.0) * a.room;
        let (up, wet_was, wet) = (now.height.max(0.0), self.wet, wet_of(&now));
        self.wet = wet;
        let mut air = [[0f32; 2]; 64];
        let mut most = 0f32;
        for from in (0..n).step_by(64) {
            let some = 64.min(n - from);
            if wet > 0.0 || wet_was > 0.0 || self.ringing {
                for i in 0..some {
                    let (x, y) = (l[from + i], r[from + i]);
                    self.high[0] += (x - self.high[0]) * 0.18;
                    self.high[1] += (y - self.high[1]) * 0.18;
                    let wet = wet_was + (wet - wet_was) * (from + i + 1) as f32 / n as f32;
                    let (p, q) = self.air.step((x - self.high[0]) * wet, (y - self.high[1]) * wet, up);
                    air[i] = [p, q];
                    most = most.max(p.abs()).max(q.abs());
                }
            }
            for i in 0..some {
                let t = (from + i + 1) as f32 / n as f32;
                let g = |k: usize| if a[k] == b[k] { b[k] } else { a[k] + (b[k] - a[k]) * t };
                let (x, y) = (l[from + i], r[from + i]);
                l[from + i] = x * g(0) + y * g(2);
                r[from + i] = x * g(1) + y * g(3);
                if self.ringing || wet > 0.0 || wet_was > 0.0 {
                    let q = 10f32.powf(-now.quieter / 20.0);
                    l[from + i] += air[i][0] * q;
                    r[from + i] += air[i][1] * q;
                }
            }
        }
        if wet > 0.0 {
            self.ringing = true;
        } else if self.ringing && most < 1e-5 {
            self.ringing = false;
            self.air.clear();
        }
        if to.height != 0.0 || self.ringing || !self.limit.idle() {
            self.limit.run(l, r, self.rate);
        }
        self.muffle.run(to.muffle, l, r);
    }
}

// ---------- the engine ----------

enum Way {
    Speakers(Box<Speakers>),
    Headphones(Box<phones::Phones>),
}
struct Engine {
    set: Set,
    way: Way,
}

thread_local! {
    static ENGINE: RefCell<Option<Engine>> = const { RefCell::new(None) };
}

struct Plugin;

impl spatial_engine::Guest for Plugin {
    fn start(s: Setup) -> Result<u32, String> {
        let (way, late) = match s.output {
            Output::Speakers => (Way::Speakers(Box::new(Speakers::new(s.rate as f32))), 0),
            Output::Headphones => (Way::Headphones(Box::new(phones::Phones::new(s.rate)?)), phones::LATE as u32),
        };
        ENGINE.with(|e| *e.borrow_mut() = Some(Engine { set: Set::read(), way }));
        Ok(late)
    }
    fn process(at: Place, mut left: Vec<f32>, mut right: Vec<f32>) -> (Vec<f32>, Vec<f32>) {
        ENGINE.with(|e| {
            if let Some(e) = &mut *e.borrow_mut() {
                let to = heard(&at, &e.set);
                match &mut e.way {
                    Way::Speakers(s) => s.run(to, &mut left, &mut right),
                    Way::Headphones(p) => p.run(to, &mut left, &mut right),
                }
            }
        });
        (left, right)
    }
    fn reset() {
        ENGINE.with(|e| match e.borrow_mut().as_mut().map(|e| &mut e.way) {
            Some(Way::Speakers(s)) => s.reset(),
            Some(Way::Headphones(p)) => p.reset(),
            None => {}
        });
    }
}

impl plugin::Guest for Plugin {
    fn init(_stash: Option<Vec<u8>>) -> Result<(), String> {
        Ok(())
    }
    fn stash() -> Vec<u8> {
        Vec::new()
    }
    fn timer(_id: u32) {}
    fn setting_changed(_key: String, _v: Value) {
        ENGINE.with(|e| {
            if let Some(e) = &mut *e.borrow_mut() {
                e.set = Set::read();
            }
        });
    }
    fn run_command(_id: String, _args: Vec<String>) -> Result<String, String> {
        Err("no commands".into())
    }
}

export!(Plugin);
