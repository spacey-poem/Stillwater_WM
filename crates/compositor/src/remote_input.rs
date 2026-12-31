//! Input from a remote desktop session (ms_host.remote_input): what an app
//! that the person let control the computer (the RemoteDesktop portal,
//! tools/remote-desktop) sends. Who may is the plugin's: it asks on the
//! critical overlay and passes on only an allowed session's events.
//!
//! An event goes the way a mouse's or keyboard's does (bindings, plugin,
//! client), with these differences:
//!   - nothing gets in while the screen is locked, and locking, a switch of
//!     account or a plugin reload lets go of every key and button held here;
//!   - while one is handled `now` is set (ms_host.remote_input_now): the
//!     plugin keeps them off the overlay's cards, so a session can't answer
//!     the prompts that guard it;
//!   - keys skip the debounce, sticky modifiers and the Caps Lock key's role
//!     (those are about the person's own keyboard), and can't switch VTs or
//!     quit.
//!
//! Events are queued and run right after the current callback (an idle
//! source): the plugin asks from inside its own hooks, and handling one
//! calls the plugin again.
//!
//! `RemoteInput` below is a smithay "input backend" in name only: in C terms,
//! the event structs on_pointer_motion() and friends already take, filled
//! from ms_remote_input instead of libinput.

use std::collections::VecDeque;

use smithay::backend::input::{
    Axis, AxisRelativeDirection, AxisSource, ButtonState, Device, DeviceCapability, Event, InputBackend, KeyState, PointerAxisEvent,
    PointerButtonEvent, PointerMotionEvent, UnusedEvent,
};
use smithay::input::keyboard::{xkb, Keysym};
use smithay::utils::{Logical, Point};

use crate::input::Action;
use crate::plugin::abi::*;
use crate::state::State;

/// More than this waiting is a flood: the rest is dropped (releases never).
const QUEUE_MAX: usize = 4096;

/// evdev + 8: Left Shift, Right Alt (AltGr where the layout has one).
pub(crate) const SHIFT: u32 = 42 + 8;
pub(crate) const ALTGR: u32 = 100 + 8;
/// In `Remote::keys`, for a key of the on-screen keyboard (osk.rs).
const OWN: u32 = u32::MAX;

#[derive(Default)]
pub struct Remote {
    queue: VecDeque<MsRemoteInput>,
    scheduled: bool,
    /// An event is being handled now.
    pub now: bool,
    /// Held keys: the keysym asked for (0: a keycode) and the key's code.
    keys: Vec<(u32, u32)>,
    buttons: Vec<u32>,
}

#[derive(PartialEq, Eq, Hash)]
pub struct RemoteDevice;
impl Device for RemoteDevice {
    fn id(&self) -> String {
        "remote-desktop".into()
    }
    fn name(&self) -> String {
        "Remote desktop".into()
    }
    fn has_capability(&self, c: DeviceCapability) -> bool {
        matches!(c, DeviceCapability::Keyboard | DeviceCapability::Pointer)
    }
    fn usb_id(&self) -> Option<(u32, u32)> {
        None
    }
    fn syspath(&self) -> Option<std::path::PathBuf> {
        None
    }
}

pub struct RemoteInput;
pub struct Motion {
    time: u64,
    delta: Point<f64, Logical>,
}
pub struct Button {
    time: u64,
    code: u32,
    state: ButtonState,
}
pub struct Scroll {
    time: u64,
    /// Horizontal, vertical; None: this axis isn't in the event. 0 stops it.
    px: [Option<f64>; 2],
    v120: [Option<f64>; 2],
    source: AxisSource,
}

impl Button {
    pub fn new(time: u64, code: u32, state: ButtonState) -> Button {
        Button { time, code, state }
    }
}
impl Scroll {
    pub fn new(time: u64, px: [Option<f64>; 2], source: AxisSource) -> Scroll {
        Scroll { time, px, v120: [None; 2], source }
    }
}

macro_rules! event {
    ($($t:ty),*) => {$(
        impl Event<RemoteInput> for $t {
            fn time(&self) -> u64 {
                self.time
            }
            fn device(&self) -> RemoteDevice {
                RemoteDevice
            }
        }
    )*};
}
event!(Motion, Button, Scroll);

impl PointerMotionEvent<RemoteInput> for Motion {
    fn delta_x(&self) -> f64 {
        self.delta.x
    }
    fn delta_y(&self) -> f64 {
        self.delta.y
    }
    fn delta_x_unaccel(&self) -> f64 {
        self.delta.x
    }
    fn delta_y_unaccel(&self) -> f64 {
        self.delta.y
    }
}
impl PointerButtonEvent<RemoteInput> for Button {
    fn button_code(&self) -> u32 {
        self.code
    }
    fn state(&self) -> ButtonState {
        self.state
    }
}
fn axis_index(a: Axis) -> usize {
    match a {
        Axis::Horizontal => 0,
        Axis::Vertical => 1,
    }
}
impl PointerAxisEvent<RemoteInput> for Scroll {
    fn amount(&self, axis: Axis) -> Option<f64> {
        self.px[axis_index(axis)]
    }
    fn amount_v120(&self, axis: Axis) -> Option<f64> {
        self.v120[axis_index(axis)]
    }
    fn source(&self) -> AxisSource {
        self.source
    }
    fn relative_direction(&self, _axis: Axis) -> AxisRelativeDirection {
        AxisRelativeDirection::Identical
    }
}

impl InputBackend for RemoteInput {
    type Device = RemoteDevice;
    type KeyboardKeyEvent = UnusedEvent;
    type PointerAxisEvent = Scroll;
    type PointerButtonEvent = Button;
    type PointerMotionEvent = Motion;
    type PointerMotionAbsoluteEvent = UnusedEvent;
    type GestureSwipeBeginEvent = UnusedEvent;
    type GestureSwipeUpdateEvent = UnusedEvent;
    type GestureSwipeEndEvent = UnusedEvent;
    type GesturePinchBeginEvent = UnusedEvent;
    type GesturePinchUpdateEvent = UnusedEvent;
    type GesturePinchEndEvent = UnusedEvent;
    type GestureHoldBeginEvent = UnusedEvent;
    type GestureHoldEndEvent = UnusedEvent;
    type TouchDownEvent = UnusedEvent;
    type TouchUpEvent = UnusedEvent;
    type TouchMotionEvent = UnusedEvent;
    type TouchCancelEvent = UnusedEvent;
    type TouchFrameEvent = UnusedEvent;
    type TabletToolAxisEvent = UnusedEvent;
    type TabletToolProximityEvent = UnusedEvent;
    type TabletToolTipEvent = UnusedEvent;
    type TabletToolButtonEvent = UnusedEvent;
    type SwitchToggleEvent = UnusedEvent;
    type SpecialEvent = UnusedEvent;
}

/// Where a keysym is on a keyboard: the key (evdev + 8) and its shift level
/// (0 plain, 1 Shift, 2 AltGr, 3 both). The lowest level wins, so "1" is the
/// digit row's and not a keypad key with Num Lock; keys past 255, which X11
/// apps never see, only when no other has it.
pub(crate) fn find_keysym(keymap: &xkb::Keymap, layout: u32, want: Keysym) -> Option<(u32, u32)> {
    let (min, max) = (keymap.min_keycode().raw(), keymap.max_keycode().raw());
    let within = |from: u32, to: u32| {
        (0..4).find_map(|level| {
            (from..=to)
                .find(|&c| level < keymap.num_levels_for_key(c.into(), layout) && keymap.key_get_syms_by_level(c.into(), layout, level) == [want])
                .map(|c| (c, level))
        })
    };
    within(min, max.min(255)).or_else(|| within(256, max))
}

/// A Unicode keysym (0x01000000 + code point) as the keymap names it.
pub(crate) fn normal_keysym(sym: u32) -> Keysym {
    match sym.checked_sub(0x0100_0000) {
        Some(cp) if cp <= 0x10ffff => match xkb::utf32_to_keysym(cp) {
            k if k.raw() != 0 => k,
            _ => Keysym::new(sym),
        },
        _ => Keysym::new(sym),
    }
}

impl State {
    /// ms_host.remote_input: queues one event. False if it was refused.
    pub fn remote_input(&mut self, ev: MsRemoteInput) -> bool {
        if ev.kind == MS_REMOTE_RELEASE_ALL {
            self.remote_release_all();
            return true;
        }
        let release = matches!(ev.kind, MS_REMOTE_KEY | MS_REMOTE_KEYSYM | MS_REMOTE_OWN_KEY | MS_REMOTE_BUTTON) && ev.pressed == 0;
        if self.wm.locked || !ev.x.is_finite() || !ev.y.is_finite() || (self.remote.queue.len() >= QUEUE_MAX && !release) {
            return false;
        }
        self.remote.queue.push_back(ev);
        self.remote_schedule();
        true
    }

    /// Every key and button held by remote input, let go; what waits is dropped.
    pub fn remote_release_all(&mut self) {
        self.remote.queue.clear();
        if !self.remote.keys.is_empty() || !self.remote.buttons.is_empty() || self.remote.now {
            self.remote.queue.push_back(MsRemoteInput { kind: MS_REMOTE_RELEASE_ALL, ..Default::default() });
            self.remote_schedule();
        }
    }

    fn remote_schedule(&mut self) {
        if !std::mem::replace(&mut self.remote.scheduled, true) {
            self.loop_handle.insert_idle(|state| state.remote_drain());
        }
    }

    fn remote_drain(&mut self) {
        self.remote.scheduled = false;
        while let Some(ev) = self.remote.queue.pop_front() {
            self.remote.now = ev.kind != MS_REMOTE_OWN_KEY;
            self.remote_handle(ev);
            self.remote.now = false;
        }
        self.needs_redraw = true;
    }

    fn remote_handle(&mut self, ev: MsRemoteInput) {
        let time = self.clock.now().as_micros();
        if ev.kind == MS_REMOTE_RELEASE_ALL {
            for code in std::mem::take(&mut self.remote.buttons) {
                self.remote_button(code, ButtonState::Released, time);
            }
            for (_, code) in std::mem::take(&mut self.remote.keys) {
                self.remote_key(code, KeyState::Released);
            }
            return;
        }
        // Locked since it was queued.
        if self.wm.locked {
            return;
        }
        self.input_activity();
        match ev.kind {
            MS_REMOTE_MOTION => self.on_pointer_motion::<RemoteInput>(Motion { time, delta: (ev.x, ev.y).into() }),
            MS_REMOTE_MOTION_ABS => {
                // As a motion there, so locked and confined pointers hold.
                let delta = Point::from((ev.x, ev.y)) - self.pointer.current_location();
                self.on_pointer_motion::<RemoteInput>(Motion { time, delta });
            }
            MS_REMOTE_BUTTON => {
                let held = self.remote.buttons.iter().position(|b| *b == ev.code);
                match (ev.pressed != 0, held) {
                    (true, None) => {
                        self.remote.buttons.push(ev.code);
                        self.remote_button(ev.code, ButtonState::Pressed, time);
                    }
                    (false, Some(i)) => {
                        self.remote.buttons.remove(i);
                        self.remote_button(ev.code, ButtonState::Released, time);
                    }
                    _ => {}
                }
            }
            MS_REMOTE_SCROLL => {
                // Both 0: the fingers lifted (pressed 0 is the end of the scroll).
                let stop = ev.pressed == 0;
                let px = |v: f64| if stop { Some(0.0) } else { Some(v).filter(|v| *v != 0.0) };
                if (ev.x != 0.0 || ev.y != 0.0) && stop {
                    let first = Scroll { time, px: [Some(ev.x).filter(|v| *v != 0.0), Some(ev.y).filter(|v| *v != 0.0)], v120: [None; 2], source: AxisSource::Finger };
                    self.on_pointer_axis::<RemoteInput>(first);
                }
                self.on_pointer_axis::<RemoteInput>(Scroll { time, px: [px(ev.x), px(ev.y)], v120: [None; 2], source: AxisSource::Finger });
            }
            MS_REMOTE_WHEEL => {
                let v = |d: f64| Some(d * 120.0).filter(|d| *d != 0.0);
                self.on_pointer_axis::<RemoteInput>(Scroll { time, px: [None; 2], v120: [v(ev.x), v(ev.y)], source: AxisSource::Wheel });
            }
            MS_REMOTE_OWN_KEY => {
                if (1..=0x2ff).contains(&ev.code) {
                    self.remote_key_change(OWN, ev.code + 8, ev.pressed != 0);
                }
            }
            MS_REMOTE_KEY => {
                // evdev codes (up to KEY_MAX); xkb's are 8 up.
                if (1..=0x2ff).contains(&ev.code) {
                    self.remote_key_change(0, ev.code + 8, ev.pressed != 0);
                }
            }
            MS_REMOTE_KEYSYM => self.remote_keysym(ev.code, ev.pressed != 0),
            _ => {}
        }
    }

    fn remote_button(&mut self, code: u32, state: ButtonState, time: u64) {
        let ev = Button { time, code, state };
        if self.wm.locked {
            self.on_locked_button::<RemoteInput>(ev);
        } else {
            self.on_pointer_button::<RemoteInput>(ev);
        }
    }

    fn remote_key(&mut self, code: u32, state: KeyState) {
        let time = self.time_ms();
        self.key_deliver(code.into(), state, time);
    }

    /// A key down or up, once: repeats of either are dropped.
    fn remote_key_change(&mut self, sym: u32, code: u32, pressed: bool) {
        let held = self.remote.keys.iter().position(|(s, c)| *s == sym && *c == code);
        match (pressed, held) {
            (true, None) => {
                let down = self.remote.keys.iter().any(|(_, c)| *c == code);
                self.remote.keys.push((sym, code));
                if !down {
                    self.remote_key(code, KeyState::Pressed);
                }
            }
            (false, Some(i)) => {
                self.remote.keys.remove(i);
                if !self.remote.keys.iter().any(|(_, c)| *c == code) {
                    self.remote_key(code, KeyState::Released);
                }
            }
            _ => {}
        }
    }

    /// A key by what it types: found in the current layout, with Shift and
    /// AltGr pressed around its press if it needs them and they aren't held.
    /// One the layout hasn't got types nothing.
    fn remote_keysym(&mut self, sym: u32, pressed: bool) {
        if !pressed {
            // The key its press went to, whatever the layout is by now.
            if let Some(code) = self.remote.keys.iter().find(|(s, _)| *s == sym).map(|(_, c)| *c) {
                self.remote_key_change(sym, code, false);
            }
            return;
        }
        if sym == 0 || self.remote.keys.iter().any(|(s, _)| *s == sym) {
            return;
        }
        let Some(kb) = self.seat.get_keyboard() else { return };
        let mods = kb.modifier_state();
        let want = normal_keysym(sym);
        let found = kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            let keymap = unsafe { xkb.keymap() };
            let layout = xkb.active_layout().0;
            let (code, mut level) = find_keysym(keymap, layout, want)?;
            // Caps Lock swaps a letter's two levels.
            if mods.caps_lock && level < 2 {
                let one = |l| keymap.key_get_syms_by_level(code.into(), layout, l).first().and_then(|s| s.key_char());
                if let (Some(a), Some(b)) = (one(0), one(1)) {
                    if a != b && a.to_uppercase().eq(b.to_uppercase()) {
                        level ^= 1;
                    }
                }
            }
            Some((code, level))
        });
        let Some((code, level)) = found else {
            tracing::debug!("remote input: no key types keysym {sym:#x} in this layout");
            return;
        };
        let mut around = Vec::new();
        if level & 1 != 0 && !mods.shift {
            around.push(SHIFT);
        }
        if level & 2 != 0 && !mods.iso_level3_shift {
            around.push(ALTGR);
        }
        for c in &around {
            self.remote_key(*c, KeyState::Pressed);
        }
        self.remote_key_change(sym, code, true);
        for c in around.iter().rev() {
            self.remote_key(*c, KeyState::Released);
        }
    }

    /// What remote input may not do even when allowed.
    pub(crate) fn remote_refuses(&self, action: &Action) -> bool {
        self.remote.now && matches!(action, Action::Vt(_) | Action::Quit)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn keymap(layout: &str) -> xkb::Keymap {
        let ctx = xkb::Context::new(xkb::CONTEXT_NO_FLAGS);
        xkb::Keymap::new_from_names(&ctx, "", "", layout, "", None, xkb::KEYMAP_COMPILE_NO_FLAGS).expect("keymap")
    }

    #[test]
    fn keysyms_are_found_at_their_lowest_level() {
        let us = keymap("us");
        let at = |k: &xkb::Keymap, sym: u32| find_keysym(k, 0, normal_keysym(sym));
        assert_eq!(at(&us, 0x61), Some((30 + 8, 0))); // a
        assert_eq!(at(&us, 0x41), Some((30 + 8, 1))); // A
        assert_eq!(at(&us, 0x31), Some((2 + 8, 0))); // 1: not the keypad's
        assert_eq!(at(&us, 0x21), Some((2 + 8, 1))); // !
        assert_eq!(at(&us, 0xff0d), Some((28 + 8, 0))); // Return
        assert_eq!(at(&us, 0x0100_20ac), Some((435 + 8, 0))); // us: only the KEY_EURO some keyboards have
        assert_eq!(at(&us, 0x0100_4e2d), None); // a Han character
        let de = keymap("de");
        assert_eq!(at(&de, 0x0100_20ac), Some((18 + 8, 2))); // AltGr+E, given as Unicode
        assert_eq!(at(&de, 0x40), Some((16 + 8, 2))); // @ is AltGr+Q
    }
}
