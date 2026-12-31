//! Pointer and key input for one window and nothing else (ABI `window_input`): what the web agent acts with
//! (plugin/stillwater/glue/web_agent_glue.cpp).
//!
//! Unlike a remote desktop session's (remote_input.rs) it isn't the seat's input: it never reaches the core's
//! bindings, the plugin, another window or a layer, and the window's own pop-ups only if asked (MS_WINDOW_INPUT_POPUPS). The pointer on the screen doesn't move; the window is
//! given pointer focus as if it were there (as window_probe.rs's scroll does). Keys go to the window only while it has
//! the keyboard anyway, unless it is asked for APART: then the person can be in another window (window_apart.rs). Refused: while the screen is locked, a card of the overlay has the input (secure_input.rs), a
//! button is held or a drag is on, the person holds a modifier, and for a window hidden from captures.

use smithay::backend::input::{ButtonState, KeyState};
use smithay::desktop::WindowSurfaceType;
use smithay::input::keyboard::{FilterResult, Keysym};
use smithay::input::pointer::{ButtonEvent, CursorIcon, CursorImageStatus, MotionEvent};
use smithay::utils::{Point, SERIAL_COUNTER};

use crate::plugin::abi::*;
use crate::remote_input::{find_keysym, normal_keysym, ALTGR, SHIFT};
use crate::state::{root_surface, State};

const BTN_LEFT: u32 = 0x110;
/// evdev + 8: Left Ctrl, Left Alt.
const CTRL: u32 = 29 + 8;
const ALT: u32 = 56 + 8;

impl State {
    /// Whether window `id` may be sent input made up for it now.
    fn window_input_ok(&self, id: u64) -> bool {
        !self.window_barred(id) && !self.pointer.is_grabbed()
    }

    pub(crate) fn window_barred(&self, id: u64) -> bool {
        self.wm.locked || self.secure.keys() || self.secure.pointer() || self.wm.capture_hidden.contains(&id) || self.wm.get(id).is_none()
    }

    /// ms_host.window_input. False: refused, nothing was sent.
    pub fn window_input(&mut self, id: u64, ev: MsWindowInput) -> bool {
        match ev.kind {
            // Always: it only takes something back.
            MS_WINDOW_INPUT_LEAVE => {
                self.apart_leave();
                self.window_pointer_back();
                true
            }
            MS_WINDOW_INPUT_POINT | MS_WINDOW_INPUT_CLICK => !self.window_barred(id) && self.window_point(id, ev),
            MS_WINDOW_INPUT_KEY if ev.flags & MS_WINDOW_INPUT_APART != 0 && !self.window_focused(id) => !self.window_barred(id) && self.apart_key(id, ev.code, ev.mods),
            MS_WINDOW_INPUT_KEY => self.window_input_ok(id) && self.window_key(id, ev.code, ev.mods),
            _ => false,
        }
    }

    /// What is really under the pointer has it again.
    fn window_pointer_back(&mut self) {
        if self.pointer.is_grabbed() {
            return;
        }
        let pointer = self.pointer.clone();
        let here = pointer.current_location();
        let under = self.surface_under(here);
        let time = self.clock.now().as_millis() as u32;
        pointer.motion(self, under, &MotionEvent { location: here, serial: SERIAL_COUNTER.next_serial(), time });
        pointer.frame(self);
        self.needs_redraw = true;
    }

    fn window_point(&mut self, id: u64, ev: MsWindowInput) -> bool {
        let Some(w) = self.wm.get(id) else { return false };
        let geo = w.window.geometry();
        // Its pop-ups only for who has them in its picture (window_read_open); they may reach out of the window.
        let popups = ev.flags & MS_WINDOW_INPUT_POPUPS != 0;
        let inside = |v: f64, most: i32| v.is_finite() && (popups && v.abs() < 32768.0 || v >= 0.0 && v < most as f64);
        if !inside(ev.x, geo.size.w) || !inside(ev.y, geo.size.h) {
            return false;
        }
        let at = geo.loc.to_f64() + Point::from((ev.x, ev.y));
        let kinds = if popups { WindowSurfaceType::ALL } else { WindowSurfaceType::TOPLEVEL | WindowSurfaceType::SUBSURFACE };
        let Some((surface, sloc)) = w.window.surface_under(at, kinds) else { return false };
        let click = ev.kind == MS_WINDOW_INPUT_CLICK;
        if popups && click {
            // Beside an open menu: that goes, and the click is for what it was aimed at.
            let top = w.toplevel().wl_surface().clone();
            if root_surface(&surface) == top {
                crate::users::dismiss_popups(&top);
            }
            self.apart_menus(&top);
        }
        let apart = ev.flags & MS_WINDOW_INPUT_APART != 0;
        if apart && click && !self.window_focused(id) {
            self.apart_clicked(id);
        }
        if apart && self.apart_point(&surface, at - sloc.to_f64(), click) {
            return true;
        }
        if self.pointer.is_grabbed() {
            return false;
        }
        self.apart_meets(Some(&surface));
        let pointer = self.pointer.clone();
        let here = pointer.current_location();
        let origin = here - (at - sloc.to_f64());
        let time = self.clock.now().as_millis() as u32;
        pointer.motion(self, Some((surface, origin)), &MotionEvent { location: here, serial: SERIAL_COUNTER.next_serial(), time });
        pointer.frame(self);
        if click {
            for state in [ButtonState::Pressed, ButtonState::Released] {
                pointer.button(self, &ButtonEvent { button: BTN_LEFT, state, serial: SERIAL_COUNTER.next_serial(), time });
                pointer.frame(self);
            }
        }
        true
    }

    fn window_focused(&self, id: u64) -> bool {
        let focus = self.seat.get_keyboard().and_then(|k| k.current_focus());
        focus.is_some_and(|s| self.wm.get(id).is_some_and(|w| *w.toplevel().wl_surface() == root_surface(&s)))
    }

    /// One key pressed and let go, by what it types, with the modifiers it needs and those in `mods` around it. Straight to
    /// the window: no binding hears it.
    pub(crate) fn window_key(&mut self, id: u64, sym: u32, mods: u32) -> bool {
        let Some(kb) = self.seat.get_keyboard() else { return false };
        let focused = self.window_focused(id);
        let held = kb.modifier_state();
        if !focused || sym == 0 || held.ctrl || held.alt || held.logo || held.shift || held.iso_level3_shift || mods & !(MOD_CTRL | MOD_ALT | MOD_SHIFT) != 0 {
            return false;
        }
        let want: Keysym = normal_keysym(sym);
        let Some((code, level)) = kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            let keymap = unsafe { xkb.keymap() };
            let layout = xkb.active_layout().0;
            let (code, mut level) = find_keysym(keymap, layout, want)?;
            // Caps Lock swaps a letter's two levels.
            if held.caps_lock && level < 2 && want.key_char().is_some_and(|c| c.is_alphabetic()) {
                level ^= 1;
            }
            Some((code, level))
        }) else {
            return false;
        };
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
        let time = self.time_ms();
        let down = keys.iter().map(|c| (*c, KeyState::Pressed));
        let up = keys.iter().rev().map(|c| (*c, KeyState::Released));
        for (code, state) in down.chain(up) {
            kb.input::<(), _>(self, code.into(), state, SERIAL_COUNTER.next_serial(), time, |_, _, _| FilterResult::Forward);
        }
        true
    }

    /// ms_now.cursor: what the client under the pointer asked the cursor to be; one under a made-up pointer first.
    pub(crate) fn cursor_kind(&self) -> u32 {
        match self.apart_cursor_now().unwrap_or(&self.cursor_status) {
            CursorImageStatus::Named(CursorIcon::Default) => MS_CURSOR_DEFAULT,
            CursorImageStatus::Named(CursorIcon::Pointer) => MS_CURSOR_HAND,
            CursorImageStatus::Named(CursorIcon::Text | CursorIcon::VerticalText) => MS_CURSOR_TEXT,
            CursorImageStatus::Named(CursorIcon::Wait | CursorIcon::Progress) => MS_CURSOR_BUSY,
            _ => MS_CURSOR_OTHER,
        }
    }
}
