//! What the interface layer decides and the core doesn't wait for (keys: key_rules.rs).
//!
//! Each question is a one-way call (ms_module.ask) and its answer another
//! (ms_host.answer) with the same number; in between the core keeps what it
//! needs to go on in a table. In C terms: a callback with its context, looked
//! up by a serial. Meanwhile:
//!   - a window to be moved or resized: the pointer is held as if the answer
//!     were yes, no client gets it; on a no the core's own move or resize begins;
//!   - decorations: the client draws its own until told otherwise;
//!   - an activation: the focus stays;
//!   - a window closing: its picture stands there; on a no it goes;
//!   - a scroll: only one the interface may want is asked about
//!     (ms_host.input_rules: over its own nodes, or all of them); on a no it
//!     goes on to the core's bindings and the client.
//! No answer for a second is a no. An interface in this process answers inside
//! the call and nothing is ever kept.
//!
//! Test runs: STILLWATER_ASK_LATE=MS holds the answers back that long;
//! STILLWATER_KEY_CHECK=1 asks about every scroll and logs one taken unasked for.

use std::collections::{HashMap, HashSet};
use std::time::Duration;

use smithay::backend::input::AxisSource;
use smithay::input::pointer::GrabStartData;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::utils::Serial;
use smithay::wayland::shell::xdg::ToplevelSurface;

use crate::grabs::Edges;
use crate::key_rules::test_env;
use crate::plugin::abi::*;
use crate::state::State;

const STOPGAP_Z: f32 = 1.2;
const NO_ANSWER: Duration = Duration::from_secs(1);

/// What goes on when the answer comes.
pub enum Ask {
    Move { id: u64, start: GrabStartData<State>, serial: Serial },
    Resize { id: u64, start: GrabStartData<State>, serial: Serial, edges: Edges },
    Decoration { toplevel: ToplevelSurface },
    Closing { node: Handle },
    Activation { id: u64 },
    Axis(AxisIn),
    /// The window goes to the monitor it asked for, or stays: nothing is left to do here.
    Monitor,
    /// Whether a finger on the interface's own drags at once (touch.rs); which finger.
    Touch(u64),
}

/// A scroll as it came, the wheel's bounces taken out.
#[derive(Clone, Copy)]
pub struct AxisIn {
    pub source: AxisSource,
    pub time: u32,
    pub h: f64,
    pub v: f64,
    pub v120_h: Option<f64>,
    pub v120_v: Option<f64>,
    /// The fingers lifted.
    pub stop_h: bool,
    pub stop_v: bool,
}

#[derive(Default)]
pub struct Asks {
    /// ms_host.input_rules (None: not given): the swipes that are the interface's (bit n: n fingers),
    /// and whether it may want every scroll.
    pub rules: Option<(u32, bool)>,
    /// ms_host.touch_edges: bits 1 << ms_side.
    pub edges: u32,
    /// Windows that asked for full screen on another output (its id, 0: the main one), to be asked
    /// about once the interface has heard of them.
    pub monitors: Vec<(u64, u32)>,
    /// ms_host.window_hold: how long a new window's first configure waits to be placed (None: not at
    /// all, the interface has placed it by then), and those waiting.
    pub hold: Option<Duration>,
    held: HashSet<u64>,
    /// Those that weren't placed in time, over the tiles until they are.
    stopgap: HashSet<u64>,
    serial: u64,
    open: HashMap<u64, Ask>,
    /// The question being put, and an answer given inside it.
    asking: Option<u64>,
    answer: Option<bool>,
}

impl State {
    /// Puts a question. Some: answered at once, `ask` untouched by this; None: kept, ask_done() goes on with it.
    pub fn ask(&mut self, ask: &mut Option<Ask>, ms: &MsAsk) -> Option<bool> {
        self.asks.serial += 1;
        let serial = self.asks.serial;
        let outer = (self.asks.asking.replace(serial), self.asks.answer.take());
        let taken = self.plugin_ask(serial, ms);
        let answer = self.asks.answer.take().or(taken);
        (self.asks.asking, self.asks.answer) = outer;
        let late = test_env("STILLWATER_ASK_LATE").filter(|_| self.test_input_allowed()).map(Duration::from_millis);
        let (wait, answer) = match (answer, late) {
            (Some(yes), None) => return Some(yes),
            (Some(yes), Some(d)) => (d, yes),
            (None, _) => (NO_ANSWER, false),
        };
        self.asks.open.insert(serial, ask.take()?);
        let uid = self.desk_uid();
        let _ = self.loop_handle.insert_source(Timer::from_duration(wait), move |_, _, state: &mut State| {
            state.on_desk(uid, |s| s.answer(serial, answer));
            TimeoutAction::Drop
        });
        None
    }

    pub fn ask_monitors(&mut self) {
        for (window, arg) in std::mem::take(&mut self.asks.monitors) {
            if self.wm.get(window).is_some_and(|w| w.fullscreen && self.wm.win_output(w) != arg) {
                self.ask(&mut Some(Ask::Monitor), &MsAsk { what: ASK_MONITOR, window, arg, ..MsAsk::default() });
            }
        }
    }

    /// ms_host.answer.
    pub fn answer(&mut self, serial: u64, yes: bool) {
        if self.asks.asking == Some(serial) {
            self.asks.answer = Some(yes);
        } else if let Some(ask) = self.asks.open.remove(&serial) {
            self.ask_done(ask, yes);
        }
    }

    fn ask_done(&mut self, ask: Ask, yes: bool) {
        // What was asked about the pointer went with the screen.
        if self.desk_away && matches!(ask, Ask::Move { .. } | Ask::Resize { .. } | Ask::Axis(_)) {
            return;
        }
        match ask {
            // The pointer was held meanwhile (hold_or): let go since, there is nothing left to do.
            Ask::Move { id, start, serial } if !yes && self.pointer.has_grab(serial) => self.begin_move(id, start, serial),
            Ask::Resize { id, start, serial, edges } if !yes && self.pointer.has_grab(serial) => self.begin_resize(id, start, serial, edges),
            Ask::Move { .. } | Ask::Resize { .. } => {}
            Ask::Decoration { toplevel } => self.decorate(toplevel, yes),
            Ask::Monitor => {}
            Ask::Touch(q) => self.touch_grabs(q, if yes { crate::touch::Grab::Any } else { crate::touch::Grab::No }),
            Ask::Closing { node } => {
                if !yes {
                    self.wm.nodes.remove(&node);
                }
            }
            Ask::Activation { id } => {
                if yes && !self.wm.locked {
                    self.activation_grant(id);
                }
            }
            Ask::Axis(a) => {
                if !yes {
                    self.axis_pass(a);
                }
            }
        }
        self.needs_redraw = true;
    }

    /// A window asks to be moved (its title bar, Mod+drag). The caller's own way on a no is `ask_done`'s.
    pub fn ask_move(&mut self, id: u64, start: GrabStartData<State>, serial: Serial) -> Option<bool> {
        let mut ask = Some(Ask::Move { id, start: start.clone(), serial });
        let said = self.ask(&mut ask, &MsAsk { what: ASK_MOVE, window: id, ..MsAsk::default() });
        self.hold_or(said, start, serial)
    }

    pub fn ask_resize(&mut self, id: u64, start: GrabStartData<State>, serial: Serial, edges: Edges, bits: u32) -> bool {
        let mut ask = Some(Ask::Resize { id, start: start.clone(), serial, edges });
        let said = self.ask(&mut ask, &MsAsk { what: ASK_RESIZE, window: id, arg: bits, ..MsAsk::default() });
        self.hold_or(said, start, serial) != Some(false)
    }

    /// Taken, or not known yet: the pointer is the interface's.
    fn hold_or(&mut self, said: Option<bool>, start: GrabStartData<State>, serial: Serial) -> Option<bool> {
        if said != Some(false) {
            self.begin_plugin_grab(start, serial);
        }
        said
    }

    /// A new window's first commit, the interface told: true if its configure waits.
    pub fn window_hold(&mut self, id: u64) -> bool {
        let Some(wait) = self.asks.hold else { return false };
        if self.asks.held.insert(id) {
            let uid = self.desk_uid();
            let _ = self.loop_handle.insert_source(Timer::from_duration(wait), move |_, _, state: &mut State| {
                state.on_desk(uid, |s| s.window_release(id, true));
                TimeoutAction::Drop
            });
        }
        true
    }

    /// Its first configure, now: where the interface put it, or (`late`) over the tiles, in the
    /// middle, until it says.
    pub fn window_release(&mut self, id: u64, late: bool) {
        if !late && self.asks.stopgap.remove(&id) {
            // Its place now: with the height it was given meanwhile, if it says none.
            if let Some(p) = self.wm.get(id).map(|w| w.surface_id()).and_then(|s| self.wm.items.get_mut(&s)).filter(|p| p.z.as_ref().is_some_and(|z| z.target == STOPGAP_Z)) {
                p.z = None;
                self.needs_redraw = true;
            }
        }
        if !self.asks.held.remove(&id) {
            return;
        }
        let Some(w) = self.wm.get(id) else { return };
        let (tl, floating) = (w.toplevel().clone(), w.floating);
        if late && !floating && self.wm.items.get(&w.surface_id()).is_none_or(|p| p.rect.is_none()) {
            use smithay::reexports::wayland_server::Resource;
            tracing::warn!("window {id}: not placed in time");
            let u = self.wm.usable;
            let (ww, hh) = (u.size.w * 3 / 5, u.size.h * 3 / 5);
            let rect = MsRect { x: u.loc.x + (u.size.w - ww) / 2, y: u.loc.y + (u.size.h - hh) / 2, w: ww, h: hh };
            let surface = self.plugin.handles.object(&tl.wl_surface().id());
            self.plugin_item_set(surface, &MsItem { set: ITEM_RECT | ITEM_Z, rect, z: STOPGAP_Z, ..Default::default() }, None);
            self.asks.stopgap.insert(id);
        }
        self.wm.relayout();
        if !tl.is_initial_configure_sent() {
            tl.send_configure();
        }
        self.needs_redraw = true;
    }

    /// A scroll before any client. True: the interface's, or its answer is awaited.
    pub fn ask_axis(&mut self, a: AxisIn, dx: f64, dy: f64, v120_x: i32, v120_y: i32, source: u32) -> bool {
        if !self.plugin_has_ask() {
            return self.plugin_axis(dx, dy, v120_x, v120_y, source);
        }
        let named = match self.asks.rules {
            Some((_, every)) => every || self.node_under(self.pointer.current_location()) != 0,
            None => true,
        };
        if !named && !(self.test_input_allowed() && test_env("STILLWATER_KEY_CHECK").is_some()) {
            return false;
        }
        self.plugin_now_pointer();
        let said = self.ask(&mut Some(Ask::Axis(a)), &MsAsk { what: ASK_AXIS, dx, dy, v120_x, v120_y, source, ..MsAsk::default() });
        if said == Some(true) && !named {
            tracing::error!("input rules: a scroll taken that they don't name");
        }
        said != Some(false)
    }
}
