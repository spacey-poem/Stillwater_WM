//! Touchpad gestures, as the original's Seat::onSwipe*(): three fingers are
//! the compositor's own (swallowed); any other count, and every pinch and
//! hold, goes to the client under the pointer (pointer-gestures).
//!
//! A three-finger swipe picks its axis once it has travelled 10 px, then
//! gets everything it travelled so far:
//!  - along the workspace strip (down the sidebar's column, across the top
//!    bar's row) the camera follows the fingers — 3.2 camera px per finger
//!    px at the default speed — and settles on the nearest workspace when
//!    they lift, cancelled or not (libinput reports plain lifts as
//!    cancelled often enough);
//!  - across it, toward the overview (right for the column, up for the
//!    row) scrubs the overview open, the zoom following the fingers, and
//!    lifted it runs on to whichever end it was heading for; away from it
//!    opens the launcher.

use std::time::Duration;

use smithay::backend::input::{
    Event, GestureBeginEvent, GestureEndEvent, GesturePinchUpdateEvent as _, GestureSwipeUpdateEvent as _, InputBackend,
};
use smithay::input::pointer::{
    GestureHoldBeginEvent, GestureHoldEndEvent, GesturePinchBeginEvent, GesturePinchEndEvent, GesturePinchUpdateEvent,
    GestureSwipeBeginEvent, GestureSwipeEndEvent, GestureSwipeUpdateEvent,
};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::utils::SERIAL_COUNTER;

use crate::state::State;

/// The swipe has to travel this far before it picks an axis.
const AXIS_LOCK_PX: f64 = 10.0;
/// Finger px of sideways travel from shut to open (tile_drag.cpp's
/// kOverviewSwipeTravel).
const OVERVIEW_SWIPE_TRAVEL: f64 = 400.0;
/// Away from the overview this far (finger px times speed) opens the launcher.
const LAUNCHER_SWIPE_PX: f64 = 60.0;

#[derive(Default)]
pub struct SwipeState {
    active: bool,
    forward: bool,
    acc: (f64, f64),
    locked: bool,
    along: bool,
    overview: bool,
    overview_start: f32,
    overview_travel: f64,
    overview_heading: f64,
    launcher: bool,
    launcher_travel: f64,
    start_ws: Option<i32>,
    dir_lock: i32,
}

impl State {
    fn swipe_sensitivity(&self) -> f64 {
        1.6 * 2.0 * self.config.touchpad_swipe
    }

    pub fn swipe_begin(&mut self, fingers: u32) {
        self.swipe = SwipeState { active: true, forward: !(fingers == 3 || fingers == 4), ..Default::default() };
        if self.swipe.forward {
            let pointer = self.pointer.clone();
            let serial = SERIAL_COUNTER.next_serial();
            pointer.gesture_swipe_begin(self, &GestureSwipeBeginEvent { serial, time: self.time_ms(), fingers });
        }
    }

    pub fn swipe_update(&mut self, dx: f64, dy: f64) {
        // The swipe distance setting.
        let k = self.input_cfg.touchpad_swipe as f64;
        let (dx, dy) = (dx * k, dy * k);
        if !self.swipe.active {
            return;
        }
        if self.swipe.forward {
            let pointer = self.pointer.clone();
            pointer.gesture_swipe_update(self, &GestureSwipeUpdateEvent { time: self.time_ms(), delta: (dx, dy).into() });
            return;
        }
        let sens = self.swipe_sensitivity();
        let horizontal = !self.wm.vertical;
        // Distance toward opening the overview (away from the launcher).
        let overviewward = |sx: f64, sy: f64| if horizontal { -sy } else { sx };
        let (mut dx, mut dy) = (dx, dy);
        self.swipe.acc.0 += dx;
        self.swipe.acc.1 += dy;
        if !self.swipe.locked {
            let (ax, ay) = self.swipe.acc;
            if ax.hypot(ay) < AXIS_LOCK_PX {
                return;
            }
            self.swipe.locked = true;
            let vertical_motion = ay.abs() >= ax.abs();
            self.swipe.along = if horizontal { !vertical_motion } else { vertical_motion };
            let toward = overviewward(ax, ay);
            let fullscreen = self.wm.wins.iter().any(|w| w.ws == self.wm.active_ws && w.fullscreen && w.visible());
            if !self.swipe.along && !fullscreen && (self.wm.overview_on || toward > 0.0) {
                self.swipe.overview = true;
                self.swipe.overview_start = self.wm.overview.target;
                self.swipe.overview_travel = toward * sens;
                self.swipe.overview_heading = toward;
                self.apply_overview_scrub();
                return;
            }
            if !self.swipe.along && !self.wm.overview_on {
                self.swipe.launcher = true;
                self.swipe.launcher_travel = toward * sens;
                return;
            }
            // A cross swipe nothing takes still scrolls by its part along.
            dx = ax;
            dy = ay;
        }
        if self.swipe.overview {
            let d = overviewward(dx, dy);
            self.swipe.overview_travel += d * sens;
            if d != 0.0 {
                self.swipe.overview_heading = d;
            }
            self.apply_overview_scrub();
            return;
        }
        if self.swipe.launcher {
            self.swipe.launcher_travel += overviewward(dx, dy) * sens;
            return;
        }
        // Along the strip: the content follows the fingers (locked unidirectionally to at most 1 workspace).
        if self.swipe.start_ws.is_none() {
            self.swipe.start_ws = Some(self.wm.active_ws as i32);
        }
        let start_ws = self.swipe.start_ws.unwrap_or(self.wm.active_ws as i32);
        let max_ws = (self.wm.workspace_count().max(1) - 1) as i32;
        let px = -(if horizontal { dx } else { dy }) * sens;
        let candidate = self.wm.camera.target + px as f32 / self.wm.pitch();
        let offset = candidate - start_ws as f32;
        const LOCK_THRESHOLD: f32 = 0.04;
        if self.swipe.dir_lock == 0 {
            if offset >= LOCK_THRESHOLD && start_ws + 1 <= max_ws {
                self.swipe.dir_lock = 1;
            } else if offset <= -LOCK_THRESHOLD && start_ws - 1 >= 0 {
                self.swipe.dir_lock = -1;
            }
        }
        let (floor, ceil) = match self.swipe.dir_lock {
            1 => (start_ws as f32, (start_ws + 1).min(max_ws) as f32),
            -1 => ((start_ws - 1).max(0) as f32, start_ws as f32),
            _ => ((start_ws - 1).max(0) as f32, (start_ws + 1).min(max_ws) as f32),
        };
        self.wm.free_scroll = true;
        self.wm.camera.target = candidate.clamp(floor, ceil);
        if !self.wm.effects.animations {
            self.wm.camera.reset(self.wm.camera.target);
        }
        self.needs_redraw = true;
    }

    fn apply_overview_scrub(&mut self) {
        let p = (self.swipe.overview_start as f64 + self.swipe.overview_travel / OVERVIEW_SWIPE_TRAVEL).clamp(0.0, 1.0);
        self.wm.overview_on = p > 0.0;
        self.wm.overview.target = p as f32;
        if !self.wm.effects.animations {
            self.wm.overview.reset(p as f32);
        }
        self.needs_redraw = true;
    }

    pub fn swipe_end(&mut self, cancelled: bool) {
        if !self.swipe.active {
            return;
        }
        let s = std::mem::take(&mut self.swipe);
        if s.forward {
            let pointer = self.pointer.clone();
            let serial = SERIAL_COUNTER.next_serial();
            pointer.gesture_swipe_end(self, &GestureSwipeEndEvent { serial, time: self.time_ms(), cancelled });
            return;
        }
        if s.overview {
            // Runs on to whichever end it was heading for.
            let open = s.overview_heading > 0.0;
            self.wm.set_overview(open);
            if !open {
                self.wm.refocus_active_workspace();
            }
            self.ipc.broadcast(&stillwater_common::ipc::Event::OverviewChanged { active: open });
        } else if s.launcher {
            if s.launcher_travel < -LAUNCHER_SWIPE_PX {
                self.do_action(crate::input::Action::Launcher);
            }
        } else if self.wm.free_scroll {
            self.wm.commit_scroll();
            if !self.wm.overview_on {
                self.wm.refocus_active_workspace();
            }
            self.focus_changed_by_wm();
        }
        self.needs_redraw = true;
    }

    /// `msg swipe`: plays a swipe in real time (one update a frame), so it
    /// looks as the fingers would.
    pub fn play_swipe(&mut self, fingers: u32, dx: f64, dy: f64, steps: u32) {
        use crate::plugin::abi::*;
        let steps = steps.max(1);
        // Offered to the plugin first, as a real swipe (on_gesture).
        let taken = self.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_BEGIN, fingers, ..Default::default() });
        if !taken {
            self.swipe_begin(fingers);
        }
        let mut left = steps;
        let (sx, sy) = (dx / steps as f64, dy / steps as f64);
        let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_millis(16)), move |_, _, state: &mut State| {
            if taken {
                state.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_UPDATE, dx: sx, dy: sy, ..Default::default() });
            } else {
                state.swipe_update(sx, sy);
            }
            left -= 1;
            if left == 0 {
                if taken {
                    state.plugin_gesture(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_END, ..Default::default() });
                } else {
                    state.swipe_end(false);
                }
                TimeoutAction::Drop
            } else {
                TimeoutAction::ToDuration(Duration::from_millis(16))
            }
        });
    }

    pub fn time_ms(&self) -> u32 {
        self.start.elapsed().as_millis() as u32
    }

    pub fn on_gesture<B: InputBackend>(&mut self, event: smithay::backend::input::InputEvent<B>) {
        use crate::plugin::abi::*;
        use smithay::backend::input::InputEvent::*;
        // Offered to the plugin first: taking a begin takes the gesture.
        let offer = match &event {
            GestureSwipeBegin { event } => Some(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_BEGIN, fingers: event.fingers(), ..Default::default() }),
            GestureSwipeUpdate { event } => Some(MsGesture { kind: GESTURE_SWIPE, phase: GESTURE_UPDATE, dx: event.delta_x(), dy: event.delta_y(), ..Default::default() }),
            GestureSwipeEnd { event } => Some(MsGesture { kind: GESTURE_SWIPE, phase: if event.cancelled() { GESTURE_CANCEL } else { GESTURE_END }, ..Default::default() }),
            GesturePinchBegin { event } => Some(MsGesture { kind: GESTURE_PINCH, phase: GESTURE_BEGIN, fingers: event.fingers(), scale: 1.0, ..Default::default() }),
            GesturePinchUpdate { event } => Some(MsGesture {
                kind: GESTURE_PINCH,
                phase: GESTURE_UPDATE,
                dx: event.delta_x(),
                dy: event.delta_y(),
                scale: event.scale(),
                rotation: event.rotation(),
                ..Default::default()
            }),
            GesturePinchEnd { event } => Some(MsGesture { kind: GESTURE_PINCH, phase: if event.cancelled() { GESTURE_CANCEL } else { GESTURE_END }, ..Default::default() }),
            GestureHoldBegin { event } => Some(MsGesture { kind: GESTURE_HOLD, phase: GESTURE_BEGIN, fingers: event.fingers(), ..Default::default() }),
            GestureHoldEnd { event } => Some(MsGesture { kind: GESTURE_HOLD, phase: if event.cancelled() { GESTURE_CANCEL } else { GESTURE_END }, ..Default::default() }),
            _ => None,
        };
        if let Some(g) = offer {
            if let Some(active_kind) = self.plugin_gesture_kind {
                if g.kind == active_kind {
                    self.plugin_gesture(g);
                    if g.phase == GESTURE_END || g.phase == GESTURE_CANCEL {
                        self.plugin_gesture_kind = None;
                    }
                    return;
                }
                // An active plugin gesture is in progress (e.g. 3-finger swipe).
                // Ignore other gesture types (like hold or pinch) so they don't
                // clobber the active gesture or leak to client windows.
                return;
            } else if g.phase == GESTURE_BEGIN {
                // The swipes the plugin's rules name are its own; with rules, it is asked about none.
                let taken = match self.asks.rules {
                    Some((fingers, _)) => g.kind == GESTURE_SWIPE && g.fingers < 32 && fingers & (1 << g.fingers) != 0,
                    None => false,
                };
                if (taken || self.asks.rules.is_none()) && (self.plugin_gesture(g) || taken) {
                    self.plugin_gesture_kind = Some(g.kind);
                    return;
                }
            }
        }
        match event {
            GestureSwipeBegin { event } => self.swipe_begin(event.fingers()),
            GestureSwipeUpdate { event } => self.swipe_update(event.delta_x(), event.delta_y()),
            GestureSwipeEnd { event } => self.swipe_end(event.cancelled()),
            GesturePinchBegin { event } => {
                let pointer = self.pointer.clone();
                let serial = SERIAL_COUNTER.next_serial();
                pointer.gesture_pinch_begin(self, &GesturePinchBeginEvent { serial, time: event.time_msec(), fingers: event.fingers() });
            }
            GesturePinchUpdate { event } => {
                let pointer = self.pointer.clone();
                pointer.gesture_pinch_update(
                    self,
                    &GesturePinchUpdateEvent {
                        time: event.time_msec(),
                        delta: (event.delta_x(), event.delta_y()).into(),
                        scale: event.scale(),
                        rotation: event.rotation(),
                    },
                );
            }
            GesturePinchEnd { event } => {
                let pointer = self.pointer.clone();
                let serial = SERIAL_COUNTER.next_serial();
                pointer.gesture_pinch_end(self, &GesturePinchEndEvent { serial, time: event.time_msec(), cancelled: event.cancelled() });
            }
            GestureHoldBegin { event } => {
                if self.swipe.active && !self.swipe.forward {
                    return;
                }
                let pointer = self.pointer.clone();
                let serial = SERIAL_COUNTER.next_serial();
                pointer.gesture_hold_begin(self, &GestureHoldBeginEvent { serial, time: event.time_msec(), fingers: event.fingers() });
            }
            GestureHoldEnd { event } => {
                if self.swipe.active && !self.swipe.forward {
                    return;
                }
                let pointer = self.pointer.clone();
                let serial = SERIAL_COUNTER.next_serial();
                pointer.gesture_hold_end(self, &GestureHoldEndEvent { serial, time: event.time_msec(), cancelled: event.cancelled() });
            }
            _ => {}
        }
    }
}
