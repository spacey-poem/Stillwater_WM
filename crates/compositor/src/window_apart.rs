//! Input made up for a window (window_input.rs) while the person uses another one: MS_WINDOW_INPUT_APART, MS_SCROLL_APART.
//!
//! The seat isn't asked. A Wayland client knows only what it is told, so the window's own client is told that the pointer
//! came in, pressed and went, or that it got the keyboard, some keys, and lost it again. No other client hears of it, the seat's
//! focus stays where the person has it, and what they do meanwhile (type, drag, hold a menu open) goes on.
//!
//! A client has one pointer and one keyboard, so a window of the very client the person is in (two windows of one Chrome) is
//! another matter. Its keyboard is taken from their window and given back in one go, between two events: no key of
//! theirs can come in between. Its pointer goes by the seat, as if there were no APART.

use std::time::{Duration, Instant};

use smithay::backend::input::KeyState;
use smithay::input::keyboard::{xkb, Keysym};
use smithay::input::pointer::CursorImageStatus;
use smithay::reexports::wayland_server::backend::ClientId;
use smithay::reexports::wayland_server::protocol::wl_pointer::{Axis, AxisSource, ButtonState};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{Client, Resource};
use smithay::utils::{IsAlive, Logical, Point, Serial, SERIAL_COUNTER};

use crate::plugin::abi::*;
use crate::remote_input::{find_keysym, normal_keysym, ALTGR, SHIFT};
use crate::state::{root_surface, State};

const BTN_LEFT: u32 = 0x110;
/// evdev + 8: Left Ctrl, Left Alt.
const CTRL: u32 = 29 + 8;
const ALT: u32 = 56 + 8;
/// What a client opens this long after a click made up for it is the click's, not the person's.
const OPENS: Duration = Duration::from_secs(4);
/// Keys that wait for one turn, at most.
const MOST_KEYS: usize = 1024;

#[derive(Default)]
pub struct WindowApart {
    pointer: Option<Visit>,
    keys: Vec<(u64, u32, u32)>,
    clicked: Option<(ClientId, Instant)>,
    /// The client an agent clicked in last, wherever the person was.
    menus: Option<(ClientId, Instant)>,
}

/// The pointer as a window has it that isn't under the real one.
struct Visit {
    surface: WlSurface,
    serial: Serial,
    cursor: CursorImageStatus,
}

impl State {
    /// The client of `surface`, if the seat's pointer is in no window of it.
    fn pointer_apart(&self, surface: &WlSurface) -> Option<Client> {
        let client = surface.client()?;
        let theirs = self.pointer.current_focus().and_then(|s| s.client());
        let held = self.pointer.grab_start_data().and_then(|g| g.focus).and_then(|(s, _)| s.client());
        (theirs.as_ref() != Some(&client) && held.as_ref() != Some(&client)).then_some(client)
    }

    fn apart_enter(&mut self, surface: &WlSurface, at: Point<f64, Logical>, client: &Client) {
        let time = self.time_ms();
        let there = self.apart.pointer.as_ref().is_some_and(|v| v.surface == *surface);
        if !there {
            self.apart_leave();
        }
        let serial = SERIAL_COUNTER.next_serial();
        for p in self.pointer.client_pointers(client).collect::<Vec<_>>() {
            if !there {
                p.enter(serial.into(), surface, at.x, at.y);
            }
            p.motion(time, at.x, at.y);
            if p.version() >= 5 {
                p.frame();
            }
        }
        if !there {
            self.apart.pointer = Some(Visit { surface: surface.clone(), serial, cursor: CursorImageStatus::default_named() });
        }
    }

    /// The pointer to `at` on `surface`, and one click there. False: it is the person's client, nothing was sent.
    pub(crate) fn apart_point(&mut self, surface: &WlSurface, at: Point<f64, Logical>, click: bool) -> bool {
        let Some(client) = self.pointer_apart(surface) else { return false };
        self.apart_enter(surface, at, &client);
        if click {
            let time = self.time_ms();
            for p in self.pointer.client_pointers(&client).collect::<Vec<_>>() {
                for state in [ButtonState::Pressed, ButtonState::Released] {
                    p.button(SERIAL_COUNTER.next_serial().into(), time, BTN_LEFT, state);
                    if p.version() >= 5 {
                        p.frame();
                    }
                }
            }
        }
        true
    }

    /// Fingers that scroll `surface` at `at`; `end`: and lift. False as apart_point.
    pub(crate) fn apart_scroll(&mut self, surface: &WlSurface, at: Point<f64, Logical>, dx: f64, dy: f64, end: bool) -> bool {
        let Some(client) = self.pointer_apart(surface) else { return false };
        self.apart_enter(surface, at, &client);
        let time = self.time_ms();
        for p in self.pointer.client_pointers(&client).collect::<Vec<_>>() {
            let new = p.version() >= 5;
            for (axis, d) in [(Axis::HorizontalScroll, dx), (Axis::VerticalScroll, dy)] {
                if d != 0.0 {
                    if new {
                        p.axis_source(AxisSource::Finger);
                    }
                    p.axis(time, axis, d);
                }
            }
            if new {
                p.frame();
                if end {
                    p.axis_source(AxisSource::Finger);
                    p.axis_stop(time, Axis::HorizontalScroll);
                    p.axis_stop(time, Axis::VerticalScroll);
                    p.frame();
                }
            }
        }
        true
    }

    pub(crate) fn apart_leave(&mut self) {
        let Some(v) = self.apart.pointer.take() else { return };
        let Some(client) = v.surface.client().filter(|_| v.surface.alive()) else { return };
        for p in self.pointer.client_pointers(&client).collect::<Vec<_>>() {
            p.leave(SERIAL_COUNTER.next_serial().into(), &v.surface);
            if p.version() >= 5 {
                p.frame();
            }
        }
    }

    /// Before the seat's pointer goes to `under`: a client has one pointer.
    pub(crate) fn apart_meets(&mut self, under: Option<&WlSurface>) {
        let Some(v) = &self.apart.pointer else { return };
        if !v.surface.alive() || under.is_some_and(|s| s.id().same_client_as(&v.surface.id())) {
            self.apart_leave();
        }
    }

    /// A client asked for a cursor without having the pointer: heard if it was told that it has.
    pub(crate) fn apart_cursor(&mut self, serial: Serial, image: CursorImageStatus) {
        if let Some(v) = self.apart.pointer.as_mut().filter(|v| v.serial == serial) {
            v.cursor = image;
        }
    }

    pub(crate) fn apart_cursor_now(&self) -> Option<&CursorImageStatus> {
        self.apart.pointer.as_ref().map(|v| &v.cursor)
    }

    /// `id`'s client was clicked in for an agent: what it opens now takes no focus.
    pub(crate) fn apart_clicked(&mut self, id: u64) {
        let client = self.wm.get(id).and_then(|w| w.toplevel().wl_surface().client());
        self.apart.clicked = client.map(|c| (c.id(), Instant::now()));
    }

    /// The menus `top`'s client opens now are an agent's, which goes on in them without a grab. Until the person clicks.
    pub(crate) fn apart_menus(&mut self, top: &WlSurface) {
        self.apart.menus = top.client().map(|c| (c.id(), Instant::now()));
    }

    pub(crate) fn apart_person_clicked(&mut self) {
        self.apart.menus = None;
    }

    /// Whether a window that maps, or asks for the focus, now does so for such a click, while the person is in another window.
    pub(crate) fn apart_opened(&self, id: u64) -> bool {
        let Some((client, at)) = &self.apart.clicked else { return false };
        at.elapsed() < OPENS && self.wm.focus.is_some() && self.wm.get(id).and_then(|w| w.toplevel().wl_surface().client()).is_some_and(|c| c.id() == *client)
    }

    /// Whether a pop-up of `surface`'s client may take the keyboard and pointer: not one that an agent's click opened.
    pub(crate) fn apart_popup(&self, surface: &WlSurface) -> bool {
        if let Some((client, at)) = &self.apart.menus {
            if at.elapsed() < OPENS && surface.client().is_some_and(|c| c.id() == *client) {
                return true;
            }
        }
        self.apart.pointer.as_ref().is_some_and(|v| v.surface.id().same_client_as(&surface.id()))
    }

    /// A key for window `id`, which hasn't the keyboard: sent with the others of this turn, once nothing else is being done.
    pub(crate) fn apart_key(&mut self, id: u64, sym: u32, mods: u32) -> bool {
        if sym == 0 || mods & !(MOD_CTRL | MOD_ALT | MOD_SHIFT) != 0 || self.apart.keys.len() >= MOST_KEYS {
            return false;
        }
        if self.apart.keys.is_empty() {
            self.loop_handle.insert_idle(|state| state.apart_type());
        }
        self.apart.keys.push((id, sym, mods));
        true
    }

    fn apart_type(&mut self) {
        let keys = std::mem::take(&mut self.apart.keys);
        for run in keys.chunk_by(|a, b| a.0 == b.0) {
            let id = run[0].0;
            if self.window_barred(id) {
                continue;
            }
            self.apart_type_in(id, run);
        }
    }

    fn apart_type_in(&mut self, id: u64, run: &[(u64, u32, u32)]) {
        let Some(kb) = self.seat.get_keyboard() else { return };
        let Some(surface) = self.wm.get(id).map(|w| w.toplevel().wl_surface().clone()) else { return };
        let Some(client) = surface.client() else { return };
        let theirs = kb.current_focus();
        if theirs.as_ref().is_some_and(|s| root_surface(s) == surface) {
            // It got the keyboard meanwhile.
            for &(id, sym, mods) in run {
                self.window_key(id, sym, mods);
            }
            return;
        }
        let shared = theirs.filter(|s| s.id().same_client_as(&surface.id()));
        // A keyboard of its own: no Caps Lock, nothing the person holds.
        let plan = kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            let keymap = unsafe { xkb.keymap() };
            let layout = xkb.active_layout().0;
            let mut st = xkb::State::new(keymap);
            st.update_mask(0, 0, 0, 0, 0, layout);
            let mut plan: Vec<(u32, KeyState, u32)> = Vec::new();
            for &(_, sym, mods) in run {
                let want: Keysym = normal_keysym(sym);
                let Some((code, level)) = find_keysym(keymap, layout, want) else { continue };
                let mut keys = Vec::new();
                if mods & MOD_CTRL != 0 {
                    keys.push(CTRL);
                }
                if mods & MOD_ALT != 0 {
                    keys.push(ALT);
                }
                if level & 1 != 0 || mods & MOD_SHIFT != 0 {
                    keys.push(SHIFT);
                }
                if level & 2 != 0 {
                    keys.push(ALTGR);
                }
                keys.push(code);
                let down = keys.iter().map(|c| (*c, KeyState::Pressed));
                let up = keys.iter().rev().map(|c| (*c, KeyState::Released));
                for (code, state) in down.chain(up) {
                    let dir = if state == KeyState::Pressed { xkb::KeyDirection::Down } else { xkb::KeyDirection::Up };
                    st.update_key(code.into(), dir);
                    plan.push((code, state, st.serialize_mods(xkb::STATE_MODS_DEPRESSED)));
                }
            }
            (plan, layout)
        });
        let (plan, layout) = plan;
        if plan.is_empty() {
            return;
        }
        let time = self.time_ms();
        let boards: Vec<_> = kb.client_keyboards(&client).collect();
        let next = || -> u32 { SERIAL_COUNTER.next_serial().into() };
        for k in &boards {
            if let Some(s) = &shared {
                k.leave(next(), s);
            }
            k.enter(next(), &surface, Vec::new());
            k.modifiers(next(), 0, 0, 0, layout);
            let mut told = 0;
            for &(code, state, mods) in &plan {
                k.key(next(), time, code - 8, state.into());
                if mods != told {
                    k.modifiers(next(), mods, 0, 0, layout);
                    told = mods;
                }
            }
            k.leave(next(), &surface);
            if let Some(s) = &shared {
                let back = kb.last_enter().map_or_else(next, Into::into);
                let m = kb.modifier_state().serialized;
                k.enter(back, s, kb.pressed_keys().iter().flat_map(|c| (c.raw() - 8).to_ne_bytes()).collect());
                k.modifiers(back, m.depressed, m.latched, m.locked, m.layout_effective);
            }
        }
    }
}
