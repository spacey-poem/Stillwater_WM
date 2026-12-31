//! Touchscreens.
//!
//! An app that knows touch (it made a wl_touch: GTK, Qt, Chrome, Firefox, Xwayland) gets the fingers as they are and does
//! the rest itself. Everybody else, and what the interface draws, gets a mouse made of them:
//!   - a tap is a click (two close together a double click);
//!   - a finger that moves on scrolls, and what it threw glides on;
//!   - held for HOLD_MS, a ring shows: lifted then it is a right click, moved it drags;
//!   - on a slider, a scrollbar, a title bar it drags at once (touch_areas.rs; the interface is asked: MS_ASK_TOUCH);
//!   - two fingers scroll or pinch, tapped they are a right click.
//! One finger in from an edge the interface named (ms_host.touch_edges: a bar is hidden there) draws that out, over any app:
//! it goes to the interface as it moves (MS_GESTURE_EDGE), and the app forgets it.
//! Three or four fingers are the trackpad's swipes, over any app: it is told to forget the ones it had (wl_touch.cancel).
//! Not behind the lock, and not in game mode, where every finger is the game's.
//!
//! `Hand` is the state machine, without the core (C terms: a struct and functions that return a list of what to do); the
//! rest carries that list out.

use std::time::{Duration, Instant};

use smithay::backend::input::{AxisSource, ButtonState, InputBackend, InputEvent, TouchEvent as _};
use smithay::backend::input::{Device as _, Event as _};
use smithay::input::pointer::{
    GesturePinchBeginEvent, GesturePinchEndEvent, GesturePinchUpdateEvent, GrabStartData, MotionEvent as PointerMotion,
};
use smithay::input::touch::{DownEvent, MotionEvent, TouchHandle, UpEvent};
use smithay::output::Output;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::wayland_server::Resource;
use smithay::utils::{Logical, Point, Serial, SERIAL_COUNTER};

use crate::asks::Ask;
use crate::plugin::abi::*;
use crate::remote_input::{Button, RemoteInput, Scroll};
use crate::state::State;
use smithay::wayland::tablet_manager::TabletSeatTrait as _;

type At = Point<f64, Logical>;

const HOLD_MS: u64 = 500;
/// Moved less than this it is still a tap.
const SLOP: f64 = 10.0;
/// The third finger of a swipe comes within this of the first.
const SWIPE_MS: u64 = 400;
/// A two-finger tap is over within this.
const TAP2_MS: u64 = 300;
/// The fingers' distance changes by this: a pinch.
const PINCH_PX: f64 = 24.0;
/// A second tap this soon and this near is on the first one's very point.
const DOUBLE_MS: u64 = 400;
const DOUBLE_PX: f64 = 24.0;
/// A trackpad's finger px for one of the screen's: a finger on a screen goes further.
const SWIPE_SCALE: f64 = 0.5;
/// How a thrown page slows down, and when it stops (px/s).
const GLIDE: f64 = 0.325;
const GLIDE_FROM: f64 = 150.0;
const GLIDE_TO: f64 = 20.0;

/// A finger this near an edge may be drawing something out of it, and is once it went this far, inward more than along
/// (before a toolkit takes a title bar's drag for its own: GTK's 8 px).
const EDGE_PX: f64 = 12.0;
const EDGE_SLOP: f64 = 6.0;

const LEFT: u32 = 0x110;
const RIGHT: u32 = 0x111;

/// What a finger that moves does at once where it came down.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Grab {
    No,
    /// It drags.
    Any,
    /// It drags if it moves to the side, else it scrolls.
    Sideways,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Do {
    Move(At),
    Button(u32, bool),
    /// The content goes with the finger by this.
    Scroll(f64, f64),
    /// Lifted, at this speed (px/s).
    ScrollEnd(f64, f64),
    PinchBegin,
    Pinch(f64, f64, f64),
    PinchEnd,
    SwipeBegin(u32),
    Swipe(f64, f64),
    SwipeEnd,
    /// In from that edge (ms_side).
    EdgeBegin(u32),
    Edge(f64, f64),
    /// Lifted; true: called off.
    EdgeEnd(bool),
    /// The app is to forget its fingers.
    Forget,
    Ring(Option<At>),
}

#[derive(Clone, Copy, PartialEq, Debug)]
enum Mode {
    /// No finger, or none that counts any more until all are up.
    Rest,
    /// The app's own.
    App,
    /// One finger, down since `t`; `grab` None: not known yet. It clicks at `from`: the first tap's place for the second of two.
    Wait { from: At, down: At, t: u64, grab: Option<Grab>, held: bool },
    /// `along`: 1 up and down only, 2 sideways only.
    Scroll { along: u8 },
    Drag,
    Two { apart: f64, mid: At },
    Scroll2,
    Pinch { apart: f64 },
    Swipe { moved: At, begun: bool },
    Edge,
}

#[derive(Default)]
pub struct Hand {
    fingers: Vec<(u32, At)>,
    mode: Mode,
    first: u64,
    /// The one finger came down by this edge, there.
    edge: Option<(u32, At)>,
    last_tap: Option<(u64, At)>,
    /// The scrolling finger lately, for its speed.
    trail: Vec<(u64, At)>,
}

impl Default for Mode {
    fn default() -> Mode {
        Mode::Rest
    }
}

fn dist(a: At, b: At) -> f64 {
    (a.x - b.x).hypot(a.y - b.y)
}

impl Hand {
    pub fn empty(&self) -> bool {
        self.fingers.is_empty()
    }

    fn mid(&self) -> At {
        let n = self.fingers.len().max(1) as f64;
        let s = self.fingers.iter().fold(At::default(), |s, f| s + f.1);
        (s.x / n, s.y / n).into()
    }

    fn apart(&self) -> f64 {
        match self.fingers[..] {
            [a, b, ..] => dist(a.1, b.1).max(1.0),
            _ => 1.0,
        }
    }

    /// A finger comes down: `app`: on an app that knows touch; `swipes`: three fingers are the core's here.
    pub fn down(&mut self, id: u32, at: At, now: u64, app: bool, swipes: bool) -> Vec<Do> {
        self.fingers.retain(|f| f.0 != id);
        self.fingers.push((id, at));
        let n = self.fingers.len();
        let mut out = Vec::new();
        self.edge = None;
        if n == 1 {
            self.first = now;
            self.trail.clear();
            if app {
                self.mode = Mode::App;
                return out;
            }
            let from = match self.last_tap.take() {
                Some((t, p)) if now.saturating_sub(t) <= DOUBLE_MS && dist(p, at) <= DOUBLE_PX => p,
                _ => at,
            };
            self.mode = Mode::Wait { from, down: at, t: now, grab: None, held: false };
            out.push(Do::Move(from));
            return out;
        }
        if n == 3 && swipes && now.saturating_sub(self.first) <= SWIPE_MS && !matches!(self.mode, Mode::Drag | Mode::Rest | Mode::Edge) {
            match self.mode {
                Mode::App => out.push(Do::Forget),
                Mode::Scroll { .. } | Mode::Scroll2 => out.push(Do::ScrollEnd(0.0, 0.0)),
                Mode::Pinch { .. } => out.push(Do::PinchEnd),
                Mode::Wait { held: true, .. } => out.push(Do::Ring(None)),
                _ => {}
            }
            self.mode = Mode::Swipe { moved: At::default(), begun: false };
            return out;
        }
        if let (2, Mode::Wait { held, .. }) = (n, self.mode) {
            if held {
                out.push(Do::Ring(None));
            }
            self.mode = Mode::Two { apart: self.apart(), mid: self.mid() };
        }
        out
    }

    /// The finger that just came down is by an edge something can be drawn out of.
    pub fn at_edge(&mut self, side: u32) {
        if let ([(_, at)], Mode::App | Mode::Wait { .. }) = (&self.fingers[..], self.mode) {
            self.edge = Some((side, *at));
        }
    }

    /// It has gone far enough to say whether it draws that out.
    fn from_edge(&mut self, at: At) -> Option<Vec<Do>> {
        let (side, down) = self.edge?;
        let d = at - down;
        if d.x.hypot(d.y) < EDGE_SLOP {
            return None;
        }
        self.edge = None;
        let (inward, along) = match side {
            MS_SIDE_LEFT => (d.x, d.y),
            MS_SIDE_RIGHT => (-d.x, d.y),
            MS_SIDE_TOP => (d.y, d.x),
            _ => (-d.y, d.x),
        };
        // (A title bar may have asked for its window to be moved as it was touched: that has not begun yet.)
        let before = match self.mode {
            Mode::App => Some(Do::Forget),
            Mode::Drag => Some(Do::Button(LEFT, false)),
            Mode::Wait { held: false, .. } => None,
            _ => return None,
        };
        if inward <= along.abs() {
            return None;
        }
        self.mode = Mode::Edge;
        Some(before.into_iter().chain([Do::EdgeBegin(side), Do::Edge(d.x, d.y)]).collect())
    }

    pub fn moved(&mut self, id: u32, at: At, now: u64) -> Vec<Do> {
        let Some(i) = self.fingers.iter().position(|f| f.0 == id) else { return Vec::new() };
        let was = std::mem::replace(&mut self.fingers[i].1, at);
        let d = at - was;
        let n = self.fingers.len() as f64;
        let first = i == 0;
        let mut out = Vec::new();
        if let Some(todo) = self.from_edge(at) {
            return todo;
        }
        match self.mode {
            Mode::Edge if first => out.push(Do::Edge(d.x, d.y)),
            Mode::Wait { .. } => out = self.leave(now),
            Mode::Scroll { along } if first => {
                self.trail(now, at);
                out.push(match along {
                    1 => Do::Scroll(0.0, d.y),
                    2 => Do::Scroll(d.x, 0.0),
                    _ => Do::Scroll(d.x, d.y),
                });
            }
            Mode::Drag if first => out.push(Do::Move(at)),
            Mode::Two { apart, mid } => {
                let (now_apart, now_mid) = (self.apart(), self.mid());
                if (now_apart - apart).abs() > PINCH_PX {
                    self.mode = Mode::Pinch { apart };
                    out.push(Do::PinchBegin);
                    out.push(Do::Pinch(0.0, 0.0, now_apart / apart));
                } else if dist(now_mid, mid) > SLOP {
                    self.mode = Mode::Scroll2;
                    self.trail(now, mid);
                    self.trail(now, now_mid);
                    out.push(Do::Scroll(now_mid.x - mid.x, now_mid.y - mid.y));
                }
            }
            Mode::Scroll2 => {
                let m = self.mid();
                self.trail(now, m);
                out.push(Do::Scroll(d.x / n, d.y / n));
            }
            Mode::Pinch { apart } => out.push(Do::Pinch(d.x / n, d.y / n, self.apart() / apart)),
            Mode::Swipe { moved, begun } => {
                let moved: At = (moved.x + d.x / n, moved.y + d.y / n).into();
                if begun {
                    out.push(Do::Swipe(d.x / n, d.y / n));
                } else if moved.x.hypot(moved.y) > 4.0 {
                    out.push(Do::SwipeBegin(self.fingers.len() as u32));
                    out.push(Do::Swipe(moved.x, moved.y));
                    self.mode = Mode::Swipe { moved, begun: true };
                } else {
                    self.mode = Mode::Swipe { moved, begun: false };
                }
            }
            _ => {}
        }
        out
    }

    /// The one finger may have gone far enough to say what it does.
    fn leave(&mut self, now: u64) -> Vec<Do> {
        let (Mode::Wait { down, grab, held, .. }, Some(&(_, at))) = (self.mode, self.fingers.first()) else { return Vec::new() };
        let d = at - down;
        if d.x.hypot(d.y) <= SLOP {
            return Vec::new();
        }
        let drags = held
            || match grab {
                Some(Grab::Any) => true,
                Some(Grab::Sideways) => d.x.abs() > d.y.abs(),
                Some(Grab::No) => false,
                None => return Vec::new(),
            };
        if drags {
            self.mode = Mode::Drag;
            let mut out = vec![Do::Button(LEFT, true), Do::Move(at)];
            if held {
                out.insert(0, Do::Ring(None));
            }
            return out;
        }
        let along = if d.y.abs() > 2.0 * d.x.abs() { 1 } else if d.x.abs() > 2.0 * d.y.abs() { 2 } else { 0 };
        self.mode = Mode::Scroll { along };
        self.trail(now, at);
        vec![if along == 1 { Do::Scroll(0.0, d.y) } else if along == 2 { Do::Scroll(d.x, 0.0) } else { Do::Scroll(d.x, d.y) }]
    }

    /// What was asked about the point it came down on.
    pub fn grab(&mut self, g: Grab, now: u64) -> Vec<Do> {
        if let Mode::Wait { grab, .. } = &mut self.mode {
            *grab = Some(g);
        }
        self.leave(now)
    }

    /// HOLD_MS after a finger came down.
    pub fn tick(&mut self, now: u64) -> Vec<Do> {
        match &mut self.mode {
            Mode::Wait { from, t, held, .. } if !*held && now >= *t + HOLD_MS => {
                *held = true;
                vec![Do::Ring(Some(*from))]
            }
            _ => Vec::new(),
        }
    }

    pub fn up(&mut self, id: u32, now: u64) -> Vec<Do> {
        let Some(i) = self.fingers.iter().position(|f| f.0 == id) else { return Vec::new() };
        self.fingers.remove(i);
        self.edge = None;
        let mut out = Vec::new();
        let rest = match self.mode {
            Mode::Wait { from, held, .. } => {
                if held {
                    out.extend([Do::Ring(None), Do::Button(RIGHT, true), Do::Button(RIGHT, false)]);
                } else {
                    self.last_tap = Some((now, from));
                    out.extend([Do::Button(LEFT, true), Do::Button(LEFT, false)]);
                }
                true
            }
            Mode::Scroll { along } if i == 0 => {
                let v = self.speed(now);
                out.push(match along {
                    1 => Do::ScrollEnd(0.0, v.1),
                    2 => Do::ScrollEnd(v.0, 0.0),
                    _ => Do::ScrollEnd(v.0, v.1),
                });
                true
            }
            Mode::Scroll2 => {
                let v = self.speed(now);
                out.push(Do::ScrollEnd(v.0, v.1));
                true
            }
            Mode::Drag if i == 0 => {
                out.push(Do::Button(LEFT, false));
                true
            }
            Mode::Edge if i == 0 => {
                out.push(Do::EdgeEnd(false));
                true
            }
            Mode::Two { .. } => {
                if now.saturating_sub(self.first) <= TAP2_MS {
                    out.extend([Do::Button(RIGHT, true), Do::Button(RIGHT, false)]);
                }
                true
            }
            Mode::Pinch { .. } => {
                out.push(Do::PinchEnd);
                true
            }
            Mode::Swipe { begun, .. } => {
                if begun {
                    out.push(Do::SwipeEnd);
                }
                true
            }
            _ => false,
        };
        if rest || self.fingers.is_empty() {
            self.mode = Mode::Rest;
        }
        out
    }

    /// Everything let go, with nothing done by it.
    pub fn cancel(&mut self) -> Vec<Do> {
        self.fingers.clear();
        self.last_tap = None;
        self.edge = None;
        match std::mem::take(&mut self.mode) {
            Mode::App => vec![Do::Forget],
            Mode::Wait { held: true, .. } => vec![Do::Ring(None)],
            Mode::Scroll { .. } | Mode::Scroll2 => vec![Do::ScrollEnd(0.0, 0.0)],
            Mode::Drag => vec![Do::Button(LEFT, false)],
            Mode::Pinch { .. } => vec![Do::PinchEnd],
            Mode::Swipe { begun: true, .. } => vec![Do::SwipeEnd],
            Mode::Edge => vec![Do::EdgeEnd(true)],
            _ => Vec::new(),
        }
    }

    /// The app asked for its window to be moved or resized by this finger: from here on it drags.
    fn drags(&mut self, id: u32) -> bool {
        let Some(i) = self.fingers.iter().position(|f| f.0 == id) else { return false };
        self.fingers.swap(0, i);
        self.mode = Mode::Drag;
        true
    }

    fn trail(&mut self, now: u64, at: At) {
        self.trail.retain(|p| now.saturating_sub(p.0) <= 100);
        self.trail.push((now, at));
    }

    fn speed(&self, now: u64) -> (f64, f64) {
        match (self.trail.first(), self.trail.last()) {
            (Some(a), Some(b)) if b.0 > a.0 && now.saturating_sub(b.0) <= 50 => {
                let dt = (b.0 - a.0) as f64 / 1000.0;
                ((b.1.x - a.1.x) / dt, (b.1.y - a.1.y) / dt)
            }
            _ => (0.0, 0.0),
        }
    }
}

/// The nearest of `sides` (bits 1 << ms_side) of a screen as large as `size` that `p` is by.
fn edge_at(p: At, size: At, sides: u32) -> Option<u32> {
    if p.x < 0.0 || p.y < 0.0 || p.x > size.x || p.y > size.y {
        return None;
    }
    [(MS_SIDE_LEFT, p.x), (MS_SIDE_TOP, p.y), (MS_SIDE_RIGHT, size.x - p.x), (MS_SIDE_BOTTOM, size.y - p.y)]
        .into_iter()
        .filter(|(side, off)| sides >> side & 1 != 0 && *off <= EDGE_PX)
        .min_by(|a, b| a.1.total_cmp(&b.1))
        .map(|(side, _)| side)
}

/// A finger as it comes in, from the screen or `msg touch`.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Finger {
    Down(At),
    Moved(At),
    Up,
}

#[derive(Default)]
pub struct Touch {
    hand: Hand,
    handle: Option<TouchHandle<State>>,
    /// Which monitor a touchscreen belongs to, where the machine says (udev's WL_OUTPUT).
    outputs: Vec<(String, String)>,
    /// The mouse was last a finger: no arrow, and nothing is hovered once it lifted.
    pub finger: bool,
    pub away: bool,
    /// ms_host.cursor_hide.
    hidden: bool,
    /// Fingers that don't count: they only turned the screen on, or a pen is near.
    woke: Vec<u32>,
    asleep: bool,
    question: u64,
    glide: u64,
    gliding: bool,
    swipe_taken: bool,
    pinch_taken: bool,
    /// Whose pop-up has the pointer.
    pub popup: Option<smithay::reexports::wayland_server::backend::ClientId>,
}

impl State {
    /// A touchscreen is there: apps see it from now on.
    pub fn touch_added(&mut self, id: String, output: Option<String>) {
        if let Some(o) = output {
            self.touch.outputs.retain(|(d, _)| *d != id);
            self.touch.outputs.push((id, o));
        }
        if self.touch.handle.is_none() {
            self.touch.handle = Some(self.seat.add_touch());
            tracing::info!("a touchscreen");
        }
    }

    /// ms_posture. A machine with more than one such switch is folded once one says so.
    pub fn posture(&self) -> u32 {
        use crate::plugin::abi::{MS_POSTURE_FOLDS, MS_POSTURE_TABLET, MS_POSTURE_TOUCH};
        let flag = |on: bool, f: u32| if on { f } else { 0 };
        flag(!self.folds.is_empty(), MS_POSTURE_FOLDS) | flag(self.folds.values().any(|on| *on), MS_POSTURE_TABLET) | flag(self.touch.handle.is_some(), MS_POSTURE_TOUCH)
    }

    /// The monitor a touchscreen is on: the one named, else the built-in one, else the main one.
    fn touch_output(&self, device: &str) -> Option<&Output> {
        let named = self.touch.outputs.iter().find(|(d, _)| d == device).and_then(|(_, o)| self.outputs.iter().find(|x| x.name() == *o));
        let internal = || self.outputs.iter().find(|o| ["eDP", "LVDS", "DSI"].iter().any(|p| o.name().starts_with(p)));
        named.or_else(internal).or_else(|| self.primary_output())
    }

    /// Where on the monitor as it stands: the screen's own sensor doesn't turn with the picture, a tablet beside it isn't the
    /// screen's.
    pub fn touch_at<B: InputBackend>(&self, e: &impl smithay::backend::input::AbsolutePositionEvent<B>) -> Option<At> {
        let id = e.device().id();
        if self.touch.outputs.iter().any(|(d, o)| *d == id && o.is_empty()) {
            let geo = self.output_geometry(self.primary_output()?);
            return Some(e.position_transformed(geo.size) + geo.loc.to_f64());
        }
        let o = self.touch_output(&id)?;
        let (geo, t) = (self.output_geometry(o), o.current_transform());
        let raw = t.invert().transform_size(geo.size);
        Some(t.transform_point_in(e.position_transformed(raw), &raw.to_f64()) + geo.loc.to_f64())
    }

    /// A pen (pen.rs), or a tablet beside the screen (`direct` false: all of it is the main monitor).
    pub fn pen_added(&mut self, id: String, output: Option<String>, direct: bool, tablet: &smithay::wayland::tablet_manager::TabletDescriptor) {
        if let Some(o) = if direct { output } else { Some(String::new()) } {
            self.touch.outputs.retain(|(d, _)| *d != id);
            self.touch.outputs.push((id, o));
        }
        let dh = self.display_handle.clone();
        self.seat.tablet_seat().add_tablet::<State>(&dh, tablet);
        tracing::info!("a pen: {}", tablet.name);
    }

    /// Fingers and pen are let go.
    pub fn hands_off(&mut self) {
        self.touch_cancel();
        self.pen_gone();
    }

    /// A pen shows an arrow as the mouse does; gone, there is none till the mouse moves.
    pub fn touch_shows(&mut self, on: bool) {
        self.touch.finger = !on;
        self.touch.away = false;
        self.cursor_hides();
    }

    pub fn on_touch<B: InputBackend>(&mut self, event: InputEvent<B>) {
        let id = |s: smithay::backend::input::TouchSlot| i32::from(s).max(0) as u32;
        match event {
            InputEvent::TouchDown { event } => {
                if self.touch.handle.is_none() {
                    self.touch_added(event.device().id(), None);
                }
                let Some(p) = self.touch_at::<B>(&event) else { return };
                self.touch_finger(id(event.slot()), Finger::Down(p));
            }
            InputEvent::TouchMotion { event } => {
                let Some(p) = self.touch_at::<B>(&event) else { return };
                self.touch_finger(id(event.slot()), Finger::Moved(p));
            }
            InputEvent::TouchUp { event } => self.touch_finger(id(event.slot()), Finger::Up),
            InputEvent::TouchFrame { .. } => self.touch_frame(),
            InputEvent::TouchCancel { .. } => self.touch_cancel(),
            _ => {}
        }
    }

    pub fn touch_frame(&mut self) {
        if let Some(h) = self.touch.handle.clone() {
            h.frame(self);
        }
    }

    /// The sensor gave up, or something else has the screen now: every finger is let go.
    pub fn touch_cancel(&mut self) {
        let todo = self.touch.hand.cancel();
        self.touch_do(todo);
        self.touch_glide_ends();
        self.osk_fingers_off();
    }

    /// Before a finger turns a dark screen on: that is all it does, as nobody saw what it would touch.
    pub fn touch_wakes(&mut self) {
        self.touch.asleep = self.outputs.iter().any(|o| self.output_power.is_off(o));
    }

    pub fn touch_finger(&mut self, id: u32, f: Finger) {
        if matches!(f, Finger::Down(_)) {
            self.touch.woke.retain(|w| *w != id);
            if std::mem::take(&mut self.touch.asleep) || self.pen.is_near() {
                self.touch.woke.push(id);
            }
        }
        if self.touch.woke.contains(&id) {
            if f == Finger::Up {
                self.touch.woke.retain(|w| *w != id);
            }
            return;
        }
        if self.osk_finger(id, f) {
            self.touch.finger = true;
            self.cursor_hides();
            return;
        }
        let now = self.start.elapsed().as_millis() as u64;
        let handle = self.touch.handle.clone();
        let (time, serial) = (now as u32, SERIAL_COUNTER.next_serial());
        let slot = Some(id).into();
        match f {
            Finger::Down(p) => {
                self.field_press(p, crate::text_field::By::Finger);
                self.touch_glide_ends();  // (a page that glides stops under the finger)
                let first = self.touch.hand.empty();
                if first {
                    self.touch.finger = true;
                    self.touch.away = false;
                    self.cursor_hides();
                }
                let under = self.surface_under(p);
                let knows = under.as_ref().and_then(|(s, _)| s.client()).is_some_and(|c| handle.as_ref().is_some_and(|h| h.known_to(&c)));
                let app = if first { knows } else { self.touch.hand.mode == Mode::App };
                if app && first {
                    self.touch_press(p, under.as_ref().map(|u| &u.0));
                }
                let todo = self.touch.hand.down(id, p, now, app, !self.wm.locked && !self.game_keys);
                self.touch_do(todo);
                if first {
                    if let Some(side) = self.touch_edge(p) {
                        self.touch.hand.at_edge(side);
                    }
                }
                if app && knows && self.touch.hand.mode == Mode::App {
                    if let Some(h) = &handle {
                        h.down(self, under.clone(), &DownEvent { slot, location: p, serial, time });
                    }
                }
                if !app && first {
                    self.touch_ask(p, under);
                    let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_millis(HOLD_MS + 1)), |_, _, s: &mut State| {
                        let now = s.start.elapsed().as_millis() as u64;
                        let todo = s.touch.hand.tick(now);
                        s.touch_do(todo);
                        TimeoutAction::Drop
                    });
                }
            }
            Finger::Moved(p) => {
                self.field_moved(p);
                if self.touch.hand.mode == Mode::App {
                    if let Some(h) = &handle {
                        let under = self.surface_under(p);
                        if self.dnd_on {
                            self.pointer.set_location(p);  // (what is dragged is drawn there)
                            self.needs_redraw = true;
                        }
                        h.motion(self, under, &MotionEvent { slot, location: p, time });
                    }
                }
                let todo = self.touch.hand.moved(id, p, now);
                self.touch_do(todo);
            }
            Finger::Up => {
                self.field_lifted();
                if self.touch.hand.mode == Mode::App {
                    if let Some(h) = &handle {
                        h.up(self, &UpEvent { slot, serial, time });
                    }
                }
                let todo = self.touch.hand.up(id, now);
                self.touch_do(todo);
                if self.touch.hand.empty() {
                    self.touch_leave();
                }
            }
        }
    }

    /// The edge that finger may draw something of the interface's out of: one it named, of what is left of the main monitor.
    fn touch_edge(&self, p: At) -> Option<u32> {
        if self.asks.edges == 0 || self.wm.locked || self.game_keys {
            return None;
        }
        edge_at(p - self.main_area().loc.to_f64(), {
            let size = self.main_area().size;
            (size.w as f64, size.h as f64).into()
        }, self.asks.edges)
    }

    /// The lock's pen: its tip is a finger there, so that a pen on the password's field brings the lock's keyboard as a finger does.
    /// False: the lock doesn't take fingers, or there is no lock.
    pub fn touch_as_pen(&mut self, f: Finger) -> bool {
        const PEN: u32 = 99;
        let (now, serial, slot) = (self.start.elapsed().as_millis() as u32, SERIAL_COUNTER.next_serial(), Some(PEN).into());
        let Some(h) = self.touch.handle.clone() else { return false };
        match f {
            Finger::Down(p) => {
                let under = self.surface_under(p);
                if !self.wm.locked || !under.as_ref().and_then(|(s, _)| s.client()).is_some_and(|c| h.known_to(&c)) {
                    return false;
                }
                h.down(self, under, &DownEvent { slot, location: p, serial, time: now });
            }
            Finger::Moved(p) => {
                let under = self.surface_under(p);
                h.motion(self, under, &MotionEvent { slot, location: p, time: now });
            }
            Finger::Up => h.up(self, &UpEvent { slot, serial, time: now }),
        }
        h.frame(self);
        true
    }

    /// A finger on an app that knows touch does what a press does to the desktop: the window gets the keyboard, popouts and
    /// other apps' pop-ups close.
    pub(crate) fn touch_press(&mut self, p: At, under: Option<&smithay::reexports::wayland_server::protocol::wl_surface::WlSurface>) {
        if self.wm.locked {
            return;
        }
        let theirs = under.and_then(|s| s.client()).map(|c| c.id());
        if self.pointer.is_grabbed() && self.touch.popup.is_some() && self.touch.popup != theirs {
            // A click beside the pop-up, as the mouse's.
            self.touch_do(vec![Do::Move(p), Do::Button(LEFT, true), Do::Button(LEFT, false)]);
            return;
        }
        self.pointer_to_plugin(p);
        self.plugin_button(LEFT, true);
        self.plugin_button(LEFT, false);
        match self.window_at(p) {
            Some(id) if self.wm.keyless(id) => {}
            Some(id) => {
                self.wm.focus_window(Some(id));
                self.focus_changed_by_wm();
            }
            None => self.focus_layer_under(p),
        }
        self.apart_person_clicked();
        self.needs_redraw = true;
    }

    /// Whether a finger there drags at once: the surface has said, the interface is asked.
    fn touch_ask(&mut self, p: At, under: Option<(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface, At)>) {
        self.touch.question += 1;
        let q = self.touch.question;
        let said = match under {
            Some((s, origin)) => Some(crate::touch_areas::grab_at(&s, p - origin)),
            None if self.wm.locked || !self.plugin_has_ask() => Some(Grab::No),
            None => {
                self.plugin_now_pointer();
                let yes = self.ask(&mut Some(Ask::Touch(q)), &MsAsk { what: ASK_TOUCH, ..MsAsk::default() });
                yes.map(|y| if y { Grab::Any } else { Grab::No })
            }
        };
        if let Some(g) = said {
            self.touch_grabs(q, g);
        }
    }

    pub fn touch_grabs(&mut self, question: u64, g: Grab) {
        if question == self.touch.question {
            let now = self.start.elapsed().as_millis() as u64;
            let todo = self.touch.hand.grab(g, now);
            self.touch_do(todo);
        }
    }

    /// An app that knows touch, or pens, has them now.
    pub fn hands_in_app(&self) -> bool {
        self.touch.hand.mode == Mode::App || self.pen.has_app()
    }

    /// xdg_toplevel.move and the like by a finger: the app forgets it, and from here on it is a held mouse button.
    pub fn touch_takes(&mut self, serial: Serial) -> Option<GrabStartData<State>> {
        if let Some(start) = self.pen_takes(serial) {
            return Some(start);
        }
        let h = self.touch.handle.clone().filter(|h| h.has_grab(serial))?;
        let start = h.grab_start_data()?;
        if self.touch.hand.mode != Mode::App || !self.touch.hand.drags(i32::from(start.slot).max(0) as u32) {
            return None;
        }
        h.cancel(self);
        self.touch_motion(start.location, false);
        self.plugin_button(LEFT, true);
        Some(GrabStartData { focus: None, button: LEFT, location: start.location })
    }

    /// The pointer to `p`; not `enter`: over nothing.
    pub(crate) fn touch_motion(&mut self, p: At, enter: bool) {
        let under = if enter { self.surface_under(p) } else { None };
        let pointer = self.pointer.clone();
        self.apart_meets(under.as_ref().map(|(s, _)| s));
        pointer.motion(self, under, &PointerMotion { location: p, serial: SERIAL_COUNTER.next_serial(), time: self.time_ms() });
        pointer.frame(self);
        self.pointer_to_plugin(p);
        self.needs_redraw = true;
    }

    /// The last finger is up: nothing is pointed at, so no hover stays and no tip comes.
    pub(crate) fn touch_leave(&mut self) {
        if self.touch.away || self.pointer.is_grabbed() {
            return;
        }
        self.touch.away = true;
        let pointer = self.pointer.clone();
        let location = pointer.current_location();
        pointer.motion(self, None, &PointerMotion { location, serial: SERIAL_COUNTER.next_serial(), time: self.time_ms() });
        pointer.frame(self);
        self.pointer_to_plugin((-1e4, -1e4).into());
    }

    /// A real pointer moved.
    pub fn touch_over(&mut self) {
        if self.touch.finger && self.touch.hand.empty() {
            self.touch.finger = false;
            self.touch.away = false;
            self.touch_glide_ends();
            self.cursor_hides();
        }
    }

    /// ms_host.cursor_hide.
    pub fn cursor_hide(&mut self, on: bool) {
        self.touch.hidden = on;
        self.cursor_hides();
    }

    fn cursor_hides(&mut self) {
        let hidden = self.touch.hidden || self.touch.finger;
        if std::mem::replace(&mut self.cursor_hidden, hidden) != hidden {
            self.needs_redraw = true;
        }
    }

    pub(crate) fn touch_do(&mut self, todo: Vec<Do>) {
        for d in todo {
            self.touch_do_one(d);
        }
    }

    fn touch_do_one(&mut self, d: Do) {
        let time = self.time_ms();
        match d {
            Do::Move(p) => self.touch_motion(p, true),
            Do::Button(code, pressed) => {
                let b = Button::new(time as u64 * 1000, code, if pressed { ButtonState::Pressed } else { ButtonState::Released });
                if pressed {
                    self.sticky_button(true);
                }
                if self.wm.locked {
                    self.on_locked_button::<RemoteInput>(b);
                } else {
                    self.on_pointer_button::<RemoteInput>(b);
                }
                if !pressed {
                    self.sticky_button(false);
                }
            }
            Do::Scroll(x, y) => self.touch_scroll(x, y),
            Do::ScrollEnd(x, y) => {
                let over_node = self.node_under(self.pointer.current_location()) != 0;
                let over_surface = self.surface_under(self.pointer.current_location()).is_some();
                let glides = x.hypot(y) > GLIDE_FROM && (over_surface || over_node);
                if glides {
                    self.touch_glide(x, y, over_node);
                } else {
                    self.touch_scroll_stop();
                }
            }
            Do::PinchBegin => {
                let mid = self.touch.hand.mid();
                self.pointer_to_plugin(mid);
                self.touch.pinch_taken = self.plugin_gesture(MsGesture { kind: GESTURE_PINCH, phase: GESTURE_BEGIN, fingers: 2, scale: 1.0, ..Default::default() });
                if !self.touch.pinch_taken {
                    let pointer = self.pointer.clone();
                    pointer.gesture_pinch_begin(self, &GesturePinchBeginEvent { serial: SERIAL_COUNTER.next_serial(), time, fingers: 2 });
                }
            }
            Do::Pinch(x, y, scale) => {
                if self.touch.pinch_taken {
                    self.plugin_gesture(MsGesture { kind: GESTURE_PINCH, phase: GESTURE_UPDATE, dx: x, dy: y, scale, ..Default::default() });
                } else {
                    let pointer = self.pointer.clone();
                    pointer.gesture_pinch_update(self, &GesturePinchUpdateEvent { time, delta: (x, y).into(), scale, rotation: 0.0 });
                }
            }
            Do::PinchEnd => {
                if self.touch.pinch_taken {
                    self.touch.pinch_taken = false;
                    self.plugin_gesture(MsGesture { kind: GESTURE_PINCH, phase: GESTURE_END, ..Default::default() });
                } else {
                    let pointer = self.pointer.clone();
                    pointer.gesture_pinch_end(self, &GesturePinchEndEvent { serial: SERIAL_COUNTER.next_serial(), time, cancelled: false });
                }
            }
            Do::SwipeBegin(fingers) => {
                self.touch.swipe_taken = self.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_BEGIN, fingers, ..Default::default() });
                if !self.touch.swipe_taken {
                    self.swipe_begin(fingers);
                }
            }
            Do::Swipe(x, y) => {
                let (dx, dy) = (x * SWIPE_SCALE, y * SWIPE_SCALE);
                if self.touch.swipe_taken {
                    self.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_UPDATE, dx, dy, ..Default::default() });
                } else {
                    self.swipe_update(dx, dy);
                }
            }
            Do::SwipeEnd => {
                if self.touch.swipe_taken {
                    self.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_END, ..Default::default() });
                } else {
                    self.swipe_end(false);
                }
            }
            Do::EdgeBegin(side) => {
                self.plugin_gesture(MsGesture { kind: GESTURE_EDGE, phase: GESTURE_BEGIN, fingers: side, ..Default::default() });
            }
            Do::Edge(dx, dy) => {
                self.plugin_gesture(MsGesture { kind: GESTURE_EDGE, phase: GESTURE_UPDATE, dx, dy, ..Default::default() });
            }
            Do::EdgeEnd(off) => {
                self.plugin_gesture(MsGesture { kind: GESTURE_EDGE, phase: if off { GESTURE_CANCEL } else { GESTURE_END }, ..Default::default() });
            }
            Do::Forget => {
                if let Some(h) = self.touch.handle.clone() {
                    h.cancel(self);
                }
            }
            Do::Ring(at) => {
                self.fx.touch_ring = at;
                self.needs_redraw = true;
            }
        }
    }

    fn touch_scroll(&mut self, x: f64, y: f64) {
        // The page is to stay under the finger, whatever the touchpad's speed is set to.
        let k = -1.0 / (self.input_cfg.touchpad_scroll as f64).max(0.05);
        let px = |v: f64| (v != 0.0).then_some(v * k);
        self.on_pointer_axis::<RemoteInput>(Scroll::new(self.time_ms() as u64 * 1000, [px(x), px(y)], AxisSource::Finger));
    }

    fn touch_scroll_stop(&mut self) {
        self.on_pointer_axis::<RemoteInput>(Scroll::new(self.time_ms() as u64 * 1000, [Some(0.0), Some(0.0)], AxisSource::Finger));
    }

    fn touch_glide_ends(&mut self) {
        if std::mem::take(&mut self.touch.gliding) {
            self.touch.glide += 1;
            self.touch_scroll_stop();
        }
    }

    /// A thrown page goes on, slower and slower, until a finger or the mouse comes.
    fn touch_glide(&mut self, x: f64, y: f64, plugin_node: bool) {
        self.touch.glide += 1;
        self.touch.gliding = true;
        let (id, mut v, mut last) = (self.touch.glide, (x, y), Instant::now());
        // The finger is gone, the page still has the scroll: for an app glide park the shell
        // pointer right away so no shell hover stays; for a shell node (launcher, palette, etc.)
        // keep pointer_to_plugin at the spot so its contains() check passes during glide (hover
        // stays suppressed by MS_INPUT_TOUCH_ONLY).
        self.touch.away = true;
        if !plugin_node {
            self.pointer_to_plugin((-1e4, -1e4).into());
        }
        let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_millis(8)), move |_, _, s: &mut State| {
            if s.touch.glide != id {
                return TimeoutAction::Drop;
            }
            let dt = last.elapsed().as_secs_f64().min(0.05);
            last = Instant::now();
            s.touch_scroll(v.0 * dt, v.1 * dt);
            let k = (-dt / GLIDE).exp();
            v = (v.0 * k, v.1 * k);
            if v.0.hypot(v.1) < GLIDE_TO {
                s.touch_glide_ends();
                s.touch.away = false;
                s.touch_leave();
                return TimeoutAction::Drop;
            }
            TimeoutAction::ToDuration(Duration::from_millis(8))
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn p(x: f64, y: f64) -> At {
        (x, y).into()
    }
    fn down(h: &mut Hand, id: u32, x: f64, y: f64, t: u64) -> Vec<Do> {
        h.down(id, p(x, y), t, false, true)
    }
    const CLICK: [Do; 2] = [Do::Button(LEFT, true), Do::Button(LEFT, false)];
    const MENU: [Do; 2] = [Do::Button(RIGHT, true), Do::Button(RIGHT, false)];

    #[test]
    fn the_second_tap_may_land_beside_the_first() {
        let mut h = Hand::default();
        h.down(0, (100.0, 100.0).into(), 0, false, true);
        h.grab(Grab::No, 5);
        h.up(0, 60);
        assert_eq!(h.down(0, (109.0, 93.0).into(), 160, false, true), [Do::Move((100.0, 100.0).into())]);
        assert_eq!(h.grab(Grab::No, 165), []);
        assert_eq!(h.up(0, 220), [Do::Button(LEFT, true), Do::Button(LEFT, false)]);
    }

    #[test]
    fn a_tap_clicks_and_two_are_on_one_point() {
        let mut h = Hand::default();
        assert_eq!(down(&mut h, 0, 100.0, 100.0, 0), [Do::Move(p(100.0, 100.0))]);
        assert_eq!(h.grab(Grab::No, 5), []);
        assert_eq!(h.moved(0, p(104.0, 103.0), 30), []);
        assert_eq!(h.up(0, 80), CLICK);
        assert_eq!(down(&mut h, 0, 110.0, 95.0, 250), [Do::Move(p(100.0, 100.0))]);
        assert_eq!(h.up(0, 300), CLICK);
        assert_eq!(down(&mut h, 0, 110.0, 95.0, 1200), [Do::Move(p(110.0, 95.0))]);
    }

    #[test]
    fn a_finger_that_moves_scrolls_and_throws() {
        let mut h = Hand::default();
        down(&mut h, 0, 100.0, 300.0, 0);
        h.grab(Grab::No, 0);
        assert_eq!(h.moved(0, p(102.0, 280.0), 20), [Do::Scroll(0.0, -20.0)]);
        assert_eq!(h.tick(600), []);
        assert_eq!(h.moved(0, p(110.0, 260.0), 40), [Do::Scroll(0.0, -20.0)]);
        assert_eq!(h.up(0, 45), [Do::ScrollEnd(0.0, -1000.0)]);
        // Stopped before it lifted: nothing is thrown.
        down(&mut h, 0, 100.0, 300.0, 2000);
        h.grab(Grab::No, 2000);
        h.moved(0, p(100.0, 280.0), 2020);
        h.moved(0, p(100.0, 260.0), 2040);
        assert_eq!(h.up(0, 2300), [Do::ScrollEnd(0.0, 0.0)]);
    }

    #[test]
    fn held_it_is_the_right_button_or_a_drag() {
        let mut h = Hand::default();
        down(&mut h, 0, 50.0, 50.0, 0);
        h.grab(Grab::No, 0);
        assert_eq!(h.tick(499), []);
        assert_eq!(h.tick(501), [Do::Ring(Some(p(50.0, 50.0)))]);
        let up = h.up(0, 700);
        assert_eq!(up[0], Do::Ring(None));
        assert_eq!(up[1..], MENU);
        down(&mut h, 0, 50.0, 50.0, 1000);
        h.grab(Grab::No, 1000);
        h.tick(1501);
        assert_eq!(h.moved(0, p(80.0, 50.0), 1600), [Do::Ring(None), Do::Button(LEFT, true), Do::Move(p(80.0, 50.0))]);
        assert_eq!(h.moved(0, p(90.0, 60.0), 1620), [Do::Move(p(90.0, 60.0))]);
        assert_eq!(h.up(0, 1700), [Do::Button(LEFT, false)]);
    }

    #[test]
    fn a_slider_goes_at_once_but_only_sideways() {
        let mut h = Hand::default();
        down(&mut h, 0, 50.0, 50.0, 0);
        assert_eq!(h.moved(0, p(70.0, 52.0), 10), [], "not known yet");
        assert_eq!(h.grab(Grab::Sideways, 12), [Do::Button(LEFT, true), Do::Move(p(70.0, 52.0))]);
        h.up(0, 50);
        down(&mut h, 0, 50.0, 50.0, 1000);
        h.grab(Grab::Sideways, 1000);
        assert_eq!(h.moved(0, p(52.0, 70.0), 1010), [Do::Scroll(0.0, 20.0)]);
        h.up(0, 1200);
        down(&mut h, 0, 50.0, 50.0, 3000);
        h.grab(Grab::Any, 3000);
        assert_eq!(h.moved(0, p(52.0, 70.0), 3010)[0], Do::Button(LEFT, true));
    }

    #[test]
    fn two_fingers_scroll_pinch_or_tap() {
        let two = |t| {
            let mut h = Hand::default();
            down(&mut h, 0, 100.0, 100.0, t);
            h.grab(Grab::Any, t);
            down(&mut h, 1, 200.0, 100.0, t + 20);
            h
        };
        let mut h = two(0);
        assert_eq!(h.up(1, 100), MENU);
        assert_eq!(h.up(0, 110), []);
        let mut h = two(0);
        h.moved(0, p(100.0, 85.0), 40);
        assert_eq!(h.moved(1, p(200.0, 85.0), 41), [Do::Scroll(0.0, -15.0)]);
        assert_eq!(h.moved(1, p(200.0, 75.0), 60), [Do::Scroll(0.0, -5.0)]);
        assert!(matches!(h.up(0, 70)[..], [Do::ScrollEnd(_, v)] if v < -100.0));
        assert_eq!(h.moved(1, p(200.0, 10.0), 80), [], "the one left does nothing");
        let mut h = two(0);
        assert_eq!(h.moved(1, p(250.0, 100.0), 40), [Do::PinchBegin, Do::Pinch(0.0, 0.0, 1.5)]);
        assert_eq!(h.up(1, 400), [Do::PinchEnd]);
    }

    #[test]
    fn three_and_four_fingers_swipe_over_anything() {
        for app in [false, true] {
            for n in [3u32, 4] {
                let mut h = Hand::default();
                let mut todo = Vec::new();
                for i in 0..n {
                    todo.extend(h.down(i, p(100.0 * i as f64, 200.0), i as u64 * 15, app, true));
                }
                assert_eq!(todo.contains(&Do::Forget), app);
                let mut all = Vec::new();
                for step in 1..=10 {
                    for i in 0..n {
                        all.extend(h.moved(i, p(100.0 * i as f64 - 6.0 * step as f64, 200.0), 60 + step));
                    }
                }
                assert_eq!(all[0], Do::SwipeBegin(n));
                let x: f64 = all.iter().map(|d| if let Do::Swipe(x, _) = d { *x } else { 0.0 }).sum();
                assert!((x + 60.0).abs() < 1e-6, "{x}");
                assert_eq!(h.up(2, 300), [Do::SwipeEnd]);
                assert_eq!(h.up(0, 310), []);
            }
        }
        // Not in a game, not late, not in the middle of a drag.
        let mut h = Hand::default();
        for i in 0..3 {
            assert_eq!(h.down(i, p(9.0, 9.0), 0, true, false), []);
        }
        let mut h = Hand::default();
        h.down(0, p(0.0, 0.0), 0, true, true);
        h.down(1, p(50.0, 0.0), 300, true, true);
        assert_eq!(h.down(2, p(90.0, 0.0), 900, true, true), []);
    }

    #[test]
    fn in_from_an_edge() {
        let size = p(1280.0, 800.0);
        let top = 1 << MS_SIDE_TOP;
        assert_eq!(edge_at(p(600.0, 5.0), size, top), Some(MS_SIDE_TOP));
        assert_eq!(edge_at(p(600.0, 20.0), size, top), None);
        assert_eq!(edge_at(p(3.0, 400.0), size, top), None);
        assert_eq!(edge_at(p(1279.0, 797.0), size, 1 << MS_SIDE_BOTTOM | 1 << MS_SIDE_RIGHT), Some(MS_SIDE_RIGHT));
        assert_eq!(edge_at(p(600.0, -3.0), size, top), None);
        for app in [true, false] {
            // Inward: the edge's, and the app forgets it.
            let mut h = Hand::default();
            h.down(0, p(600.0, 4.0), 0, app, true);
            h.at_edge(MS_SIDE_TOP);
            assert_eq!(h.moved(0, p(601.0, 9.0), 10), []);
            let todo = h.moved(0, p(602.0, 14.0), 20);
            assert_eq!(todo.contains(&Do::Forget), app);
            assert_eq!(todo[todo.len() - 2..], [Do::EdgeBegin(MS_SIDE_TOP), Do::Edge(2.0, 10.0)]);
            assert_eq!(h.moved(0, p(602.0, 30.0), 30), [Do::Edge(0.0, 16.0)]);
            assert_eq!(h.up(0, 40), [Do::EdgeEnd(false)]);
            assert!(h.empty());
            // Along it, and a tap: as ever.
            h.down(0, p(600.0, 4.0), 1000, app, true);
            h.at_edge(MS_SIDE_TOP);
            h.grab(Grab::No, 1000);
            let todo = h.moved(0, p(630.0, 14.0), 1020);
            assert!(!todo.contains(&Do::EdgeBegin(MS_SIDE_TOP)) && !todo.contains(&Do::Forget));
            assert!(!h.moved(0, p(630.0, 90.0), 1030).contains(&Do::EdgeBegin(MS_SIDE_TOP)));
            h.up(0, 1040);
            // Three from there are a swipe.
            for i in 0..3 {
                h.down(i, p(600.0 + 50.0 * i as f64, 4.0), 2000, app, true);
                if i == 0 {
                    h.at_edge(MS_SIDE_TOP);
                }
            }
            let mut all = Vec::new();
            for i in 0..3 {
                all.extend(h.moved(i, p(600.0 + 50.0 * i as f64, 40.0), 2050));
            }
            assert_eq!(all[0], Do::SwipeBegin(3));
        }
        // An app that has its window moved as soon as it is touched: inward is still the edge's, along it the window's.
        for (to, edge) in [(p(601.0, 16.0), true), (p(620.0, 6.0), false)] {
            let mut h = Hand::default();
            h.down(0, p(600.0, 4.0), 0, true, true);
            h.at_edge(MS_SIDE_TOP);
            assert!(h.drags(0));
            let todo = h.moved(0, to, 10);
            assert_eq!(todo.contains(&Do::EdgeBegin(MS_SIDE_TOP)), edge);
            assert_eq!(todo[0], if edge { Do::Button(LEFT, false) } else { Do::Move(to) });
        }
        // Called off.
        let mut h = Hand::default();
        h.down(0, p(4.0, 400.0), 0, true, true);
        h.at_edge(MS_SIDE_LEFT);
        h.moved(0, p(40.0, 400.0), 10);
        assert_eq!(h.cancel(), [Do::EdgeEnd(true)]);
    }

    #[test]
    fn let_go_all_at_once() {
        let mut h = Hand::default();
        down(&mut h, 0, 50.0, 50.0, 0);
        h.grab(Grab::Any, 0);
        h.moved(0, p(90.0, 50.0), 10);
        assert_eq!(h.cancel(), [Do::Button(LEFT, false)]);
        assert!(h.empty());
        assert_eq!(h.up(0, 20), []);
    }
}
