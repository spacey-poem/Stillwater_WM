//! Input: key bindings, pointer focus and clicks, the overview's picking.

use stillwater_common::ipc::Event as IpcEvent;
use std::time::{Duration, Instant};

use smithay::backend::input::{
    AbsolutePositionEvent, Axis, AxisSource, ButtonState, Event, InputBackend, InputEvent, KeyState,
    KeyboardKeyEvent, PointerAxisEvent, PointerButtonEvent, PointerMotionEvent,
};
use smithay::desktop::{layer_map_for_output, WindowSurfaceType};
use smithay::input::keyboard::{keysyms, FilterResult, Keycode, Keysym, ModifiersState, XkbConfig};
use smithay::input::pointer::{AxisFrame, ButtonEvent, GrabStartData, MotionEvent, RelativeMotionEvent};
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::utils::{Logical, Point, Serial, SERIAL_COUNTER};
use smithay::wayland::shell::wlr_layer::KeyboardInteractivity;
use smithay::wayland::text_input::TextInputSeat;

use crate::grabs::Edges;
use crate::asks::AxisIn;
use crate::key_rules::KeyVerdict;
use crate::state::{Backend, State};
use crate::text_field::By;

const BTN_LEFT: u32 = 0x110;

/// Mouse and touchpad settings (the plugin's input_config; the shell's
/// Mouse & touchpad page). Speeds are libinput's -1..1; scroll and swipe
/// are multipliers the core applies itself.
#[derive(Debug, Clone, Copy)]
pub struct InputConfig {
    pub mouse_speed: f32,
    pub mouse_scroll: f32,
    pub touchpad_speed: f32,
    pub touchpad_scroll: f32,
    pub touchpad_swipe: f32,
    pub mouse_accel: bool,
    pub mouse_natural: bool,
    pub tap_to_click: bool,
    pub touchpad_natural: bool,
    pub sentence_gestures: bool,
    pub mouse_debounce_ms: u32,
    pub wheel_debounce_ms: u32,
    pub pen: crate::pen::PenConfig,
}

impl Default for InputConfig {
    fn default() -> Self {
        InputConfig {
            mouse_speed: 0.0,
            mouse_scroll: 1.0,
            touchpad_speed: 0.0,
            touchpad_scroll: 1.0,
            touchpad_swipe: 1.0,
            mouse_accel: true,
            mouse_natural: false,
            tap_to_click: true,
            touchpad_natural: true,
            sentence_gestures: false,
            mouse_debounce_ms: 0,
            wheel_debounce_ms: 0,
            pen: Default::default(),
        }
    }
}

/// The settings onto one libinput device (a touchpad is one that can tap).
pub fn configure_device(device: &mut smithay::reexports::input::Device, c: &InputConfig) {
    use smithay::reexports::input::{AccelProfile, DeviceCapability};
    if !device.has_capability(DeviceCapability::Pointer) {
        return;
    }
    let touchpad = device.config_tap_finger_count() > 0;
    if touchpad {
        let _ = device.config_tap_set_enabled(c.tap_to_click);
        let _ = device.config_accel_set_speed(c.touchpad_speed as f64);
        let _ = device.config_scroll_set_natural_scroll_enabled(c.touchpad_natural);
    } else {
        let _ = device.config_accel_set_speed(c.mouse_speed as f64);
        let _ = device.config_accel_set_profile(if c.mouse_accel { AccelProfile::Adaptive } else { AccelProfile::Flat });
        let _ = device.config_scroll_set_natural_scroll_enabled(c.mouse_natural);
    }
}
const BTN_RIGHT: u32 = 0x111;

/// What the key filter decided (see key_input).
enum KeyOutcome {
    Forward,
    Action(Action),
    /// The plugin holds the press back (key_hold).
    Hold,
    /// The interface layer was asked and hasn't answered (key_rules.rs): it settles the key.
    Later,
    /// The held press's release: deliver both.
    HeldRelease,
}

/// A press held back from the client (ms_host.key_hold).
#[derive(Debug, Clone, Copy)]
pub struct HeldKey {
    pub code: Keycode,
    pub time: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SentenceGestureKind {
    DeleteBack,
    MoveLeft,
    MoveRight,
}

/// Double-tap-and-hold Backspace (delete current sentence) and Left/Right
/// (move to previous/next sentence) via `zwp_text_input_v3` surrounding text.
#[derive(Default)]
pub struct SentenceGestureState {
    pub gen: u64,
    pub pending_tap: Option<(Keycode, SentenceGestureKind, Instant)>,
    pub held_code: Option<Keycode>,
    pub kind: Option<SentenceGestureKind>,
    pub triggered: bool,
    pub last_tap: Option<(SentenceGestureKind, Instant)>,
}

#[derive(Debug, Clone, PartialEq)]
pub enum Action {
    None,
    Quit,
    Terminal,
    Launcher,
    Close,
    ToggleMaximize,
    ToggleFullscreen,
    Minimize,
    RestoreLast,
    ToggleFloating,
    Workspace(usize),
    MoveToWorkspace(usize),
    WorkspaceRel(i32),
    Focus(i32, i32),
    Swap(i32, i32),
    ResizeTile(f32, bool),
    Overview,
    CycleFocus(bool),
    CycleStyle,
    ToggleBlur,
    ToggleShadows,
    ToggleBloom,
    ToggleRounding,
    ToggleAnimations,
    Vt(i32),
    CancelDrag,
}

impl Action {
    /// For the plugin's action(): the binding actions by name.
    pub fn from_name(name: &str, a: i32, b: i32) -> Option<Action> {
        Some(match name {
            "none" => Action::None,
            "quit" => Action::Quit,
            "terminal" => Action::Terminal,
            "launcher" => Action::Launcher,
            "close" => Action::Close,
            "maximize" => Action::ToggleMaximize,
            "fullscreen" => Action::ToggleFullscreen,
            "minimize" => Action::Minimize,
            "restore" => Action::RestoreLast,
            "float" => Action::ToggleFloating,
            "workspace" => Action::Workspace(a.max(0) as usize),
            "move_to_workspace" => Action::MoveToWorkspace(a.max(0) as usize),
            "workspace_rel" => Action::WorkspaceRel(a),
            "focus" => Action::Focus(a, b),
            "swap" => Action::Swap(a, b),
            // a: the split's change in thousandths; b: nonzero for horizontal.
            "resize" => Action::ResizeTile(a as f32 / 1000.0, b != 0),
            "overview" => Action::Overview,
            "cycle_focus" => Action::CycleFocus(a != 0),
            "cycle_style" => Action::CycleStyle,
            "toggle_blur" => Action::ToggleBlur,
            "toggle_shadows" => Action::ToggleShadows,
            "toggle_bloom" => Action::ToggleBloom,
            "toggle_rounding" => Action::ToggleRounding,
            "toggle_animations" => Action::ToggleAnimations,
            "vt" => Action::Vt(a),
            "cancel_drag" => Action::CancelDrag,
            _ => return None,
        })
    }
}

impl State {
    /// The main modifier: Super on a TTY, Alt when nested (the host keeps Super).
    pub(crate) fn main_mod(&self, m: &ModifiersState) -> bool {
        match self.config_modifier() {
            "alt" => m.alt,
            "super" => m.logo,
            _ => {
                if matches!(self.backend, Backend::Winit(_)) {
                    m.alt || m.logo
                } else {
                    m.logo
                }
            }
        }
    }

    fn config_modifier(&self) -> &str {
        match stillwater_common::ipc::env_var("MOD").as_deref() {
            Some("alt") => "alt",
            Some("super") => "super",
            _ => "auto",
        }
    }

    pub(crate) fn binding(&self, mods: &ModifiersState, sym: Keysym) -> Option<Action> {
        let raw = sym.raw();
        if mods.ctrl && mods.alt && (keysyms::KEY_F1..=keysyms::KEY_F12).contains(&raw) {
            return Some(Action::Vt((raw - keysyms::KEY_F1 + 1) as i32));
        }
        if (keysyms::KEY_XF86Switch_VT_1..=keysyms::KEY_XF86Switch_VT_12).contains(&raw) {
            return Some(Action::Vt((raw - keysyms::KEY_XF86Switch_VT_1 + 1) as i32));
        }
        if mods.ctrl && mods.alt && raw == keysyms::KEY_BackSpace {
            return Some(Action::Quit);
        }
        if raw == keysyms::KEY_F11 && !mods.ctrl && !mods.alt {
            return Some(Action::ToggleFullscreen);
        }
        if mods.alt && !mods.logo && raw == keysyms::KEY_Tab && self.config_modifier() != "alt" && !matches!(self.backend, Backend::Winit(_)) {
            return Some(Action::CycleFocus(mods.shift));
        }
        if self.wm.overview_on && !self.plugin_overview() {
            match raw {
                keysyms::KEY_Escape | keysyms::KEY_Return => return Some(Action::Overview),
                keysyms::KEY_Left | keysyms::KEY_Up => return Some(Action::WorkspaceRel(-1)),
                keysyms::KEY_Right | keysyms::KEY_Down => return Some(Action::WorkspaceRel(1)),
                _ => {}
            }
        }
        if !self.main_mod(mods) {
            return None;
        }
        let shift = mods.shift;
        let ctrl = mods.ctrl;
        let digit = match raw {
            keysyms::KEY_1..=keysyms::KEY_9 => Some((raw - keysyms::KEY_1) as usize),
            keysyms::KEY_0 => Some(9),
            _ => None,
        };
        if let Some(d) = digit {
            return Some(if shift { Action::MoveToWorkspace(d) } else { Action::Workspace(d) });
        }
        let dir = match raw {
            keysyms::KEY_Left | keysyms::KEY_h => Some((-1, 0)),
            keysyms::KEY_Right | keysyms::KEY_l => Some((1, 0)),
            keysyms::KEY_Up | keysyms::KEY_k => Some((0, -1)),
            keysyms::KEY_Down | keysyms::KEY_j => Some((0, 1)),
            _ => None,
        };
        if let Some((dx, dy)) = dir {
            if ctrl {
                return Some(Action::WorkspaceRel(if dy == 0 { dx } else { dy }));
            }
            if mods.alt && mods.logo {
                return Some(if dx != 0 { Action::ResizeTile(dx as f32 * 0.05, true) } else { Action::ResizeTile(dy as f32 * 0.05, false) });
            }
            return Some(if shift { Action::Swap(dx, dy) } else { Action::Focus(dx, dy) });
        }
        Some(match raw {
            keysyms::KEY_Return => Action::Terminal,
            keysyms::KEY_d | keysyms::KEY_space => Action::Launcher,
            keysyms::KEY_q => Action::Close,
            keysyms::KEY_f if shift => Action::ToggleFullscreen,
            keysyms::KEY_f => Action::ToggleMaximize,
            keysyms::KEY_m if shift => Action::RestoreLast,
            keysyms::KEY_m => Action::Minimize,
            keysyms::KEY_v => Action::ToggleFloating,
            keysyms::KEY_Tab => Action::Overview,
            keysyms::KEY_grave => Action::CycleFocus(shift),
            keysyms::KEY_Page_Up => Action::WorkspaceRel(-1),
            keysyms::KEY_Page_Down => Action::WorkspaceRel(1),
            keysyms::KEY_s => Action::CycleStyle,
            keysyms::KEY_b if shift => Action::ToggleBlur,
            keysyms::KEY_n if shift => Action::ToggleShadows,
            keysyms::KEY_g if shift => Action::ToggleBloom,
            keysyms::KEY_r if shift => Action::ToggleRounding,
            keysyms::KEY_a if shift => Action::ToggleAnimations,
            keysyms::KEY_e if shift => Action::Quit,
            _ => return None,
        })
    }

    pub fn do_action(&mut self, action: Action) {
        if self.remote_refuses(&action) {
            return;
        }
        let focused = self.wm.focus;
        match action {
            Action::None => {}
            Action::Quit => self.loop_signal.stop(),
            Action::Terminal => {
                let t = self.config.terminal_command();
                self.spawn(&t);
            }
            Action::Launcher => {
                if self.ipc.has_subscribers() {
                    self.ipc.broadcast(&IpcEvent::ToggleLauncher);
                } else {
                    for l in ["fuzzel", "wofi --show drun", "bemenu-run"] {
                        if crate::config::which(l.split(' ').next().unwrap()) {
                            self.spawn(l);
                            break;
                        }
                    }
                }
            }
            Action::Close => {
                if let Some(w) = focused.and_then(|id| self.wm.get(id)) {
                    w.toplevel().send_close();
                }
            }
            Action::ToggleMaximize => {
                if let Some(id) = focused {
                    self.wm.toggle_maximize(id);
                }
            }
            Action::ToggleFullscreen => {
                if let Some(id) = focused {
                    let on = !self.wm.get(id).unwrap().fullscreen;
                    self.wm.set_fullscreen(id, on);
                }
            }
            Action::Minimize => {
                if let Some(id) = focused {
                    self.wm.set_minimized(id, true);
                }
            }
            Action::RestoreLast => {
                let last = self.wm.wins.iter().rev().find(|w| w.minimized).map(|w| w.id);
                if let Some(id) = last {
                    self.wm.set_minimized(id, false);
                }
            }
            Action::ToggleFloating => {
                // Tiling is the interface layer's when one is loaded: a stray
                // Super+V (a clipboard key elsewhere) mustn't lift a window
                // out of its tile.
                if let Some(id) = focused.filter(|_| !self.plugin.is_loaded()) {
                    self.wm.toggle_floating(id);
                }
            }
            Action::Workspace(ws) => {
                self.wm.set_workspace(ws);
                self.wm.refocus_active_workspace();
            }
            Action::MoveToWorkspace(ws) => {
                if let Some(id) = focused {
                    self.wm.move_to_workspace(id, ws);
                }
            }
            Action::WorkspaceRel(d) => {
                let n = self.wm.workspace_count() as i32;
                let ws = (self.wm.active_ws as i32 + d).clamp(0, n - 1) as usize;
                self.wm.set_workspace(ws);
                if !self.wm.overview_on {
                    self.wm.refocus_active_workspace();
                }
            }
            Action::Focus(dx, dy) => self.wm.focus_direction(dx, dy),
            Action::Swap(dx, dy) => self.wm.swap_direction(dx, dy),
            Action::ResizeTile(d, h) => self.wm.resize_tile(d, h),
            // The plugin's own overview (MS_TAKE_OVERVIEW): its to toggle.
            Action::Overview if self.plugin_overview() => {
                self.plugin_command("overview toggle");
            }
            Action::Overview => {
                let on = !self.wm.overview_on;
                self.wm.set_overview(on);
                if !on {
                    self.wm.refocus_active_workspace();
                }
                self.ipc.broadcast(&IpcEvent::OverviewChanged { active: on });
            }
            Action::CycleFocus(back) => self.wm.cycle_focus(back),
            Action::CycleStyle => {
                self.wm.style = self.wm.style.next();
                tracing::info!("motion style: {}", self.wm.style.name());
                self.ipc.broadcast_config(&self.wm);
            }
            Action::ToggleBlur => self.toggle_effect(|e| &mut e.blur),
            Action::ToggleShadows => self.toggle_effect(|e| &mut e.shadows),
            Action::ToggleBloom => self.toggle_effect(|e| &mut e.bloom),
            Action::ToggleRounding => self.toggle_effect(|e| &mut e.rounding),
            Action::ToggleAnimations => self.toggle_effect(|e| &mut e.animations),
            Action::CancelDrag => {
                self.cancel_tile_drag();
            }
            Action::Vt(n) => {
                if let Backend::Udev(u) = &mut self.backend {
                    u.change_vt(n);
                }
            }
        }
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    fn toggle_effect(&mut self, f: impl FnOnce(&mut stillwater_common::ipc::Effects) -> &mut bool) {
        let mut e = self.wm.effects;
        let v = f(&mut e);
        *v = !*v;
        self.set_effects(e);
    }

    pub fn set_effects(&mut self, e: stillwater_common::ipc::Effects) {
        self.wm.effects = e;
        tracing::info!("effects: {e:?}");
        self.ipc.broadcast_config(&self.wm);
        self.fx.effects_changed();
        self.needs_redraw = true;
    }

    /// Any input is activity (ext-idle-notify), and the interface layer
    /// hears of it (its keyboard backlight tier), locked or not.
    fn note_activity(&mut self) {
        let seat = self.seat.clone();
        self.protocols.idle_notifier.notify_activity(&seat);
        self.plugin_activity();
    }

    /// Real input: activity, and a DPMS-off output wakes.
    pub fn input_activity(&mut self) {
        self.note_activity();
        self.wake_outputs_on_input();
    }

    /// DPMS-off outputs come back on the first real input (key, pointer,
    /// touch-pad gesture), whether or not anything sent wlopm --on: the
    /// idle daemon's resume hook can be lost (suspend/resume, a stuck
    /// hook) and the panel would stay dark with the machine running.
    fn wake_outputs_on_input(&mut self) {
        for output in self.outputs.clone() {
            if self.output_power.is_off(&output) {
                tracing::info!("output {}: input while off, waking", output.name());
                self.set_output_power(&output, true);
            }
        }
    }

    pub fn process_input_event<B: InputBackend>(&mut self, event: InputEvent<B>) {
        if let InputEvent::SwitchToggle { event } = &event {
            // Folded as a tablet, or back: locked too (State::posture).
            use smithay::backend::input::{Device, Switch, SwitchState, SwitchToggleEvent};
            if event.switch() == Some(Switch::TabletMode) {
                self.folds.insert(event.device().id(), event.state() == SwitchState::On);
            }
        }
        if self.secure_refuses(&event) {
            return;
        }
        self.note_activity();
        if matches!(event, InputEvent::PointerMotion { .. } | InputEvent::PointerMotionAbsolute { .. } | InputEvent::PointerButton { .. }) {
            self.touch_over();
        }
        match &event {
            InputEvent::PointerButton { event } if event.state() == ButtonState::Pressed => self.field_press(self.pointer.current_location(), By::Mouse),
            InputEvent::PointerButton { .. } => self.field_lifted(),
            InputEvent::Keyboard { event } if event.state() == KeyState::Pressed => self.field_key(),
            _ => {}
        }
        if matches!(event, InputEvent::TouchDown { .. }) {
            self.touch_wakes();
        }
        if !matches!(event, InputEvent::DeviceAdded { .. } | InputEvent::DeviceRemoved { .. } | InputEvent::Special(_)) {
            self.wake_outputs_on_input();
        }
        if self.wm.locked {
            // Behind the lock: keys and pointer reach the lock surface,
            // nothing else (no gestures, no bindings but VT switching).
            match event {
                e @ (InputEvent::TouchDown { .. } | InputEvent::TouchMotion { .. } | InputEvent::TouchUp { .. } | InputEvent::TouchFrame { .. } | InputEvent::TouchCancel { .. }) => self.on_touch(e),
                e @ (InputEvent::TabletToolProximity { .. } | InputEvent::TabletToolAxis { .. } | InputEvent::TabletToolTip { .. } | InputEvent::TabletToolButton { .. }) => self.on_pen(e),
                InputEvent::Keyboard { event } => self.on_key::<B>(event),
                InputEvent::PointerMotion { event } => self.on_pointer_motion::<B>(event),
                InputEvent::PointerMotionAbsolute { event } => self.on_pointer_motion_absolute::<B>(event),
                InputEvent::PointerButton { event } => {
                    if self.debounce_pointer_button::<B>(&event) {
                        return;
                    }
                    let pressed = event.state() == ButtonState::Pressed;
                    if pressed {
                        self.sticky_button(true);
                    }
                    self.on_locked_button::<B>(event);
                    if !pressed {
                        self.sticky_button(false);
                    }
                }
                InputEvent::PointerAxis { event } => self.on_pointer_axis::<B>(event),
                _ => {}
            }
            return;
        }
        match event {
            InputEvent::Keyboard { event } => self.on_key::<B>(event),
            InputEvent::PointerMotion { event } => self.on_pointer_motion::<B>(event),
            InputEvent::PointerMotionAbsolute { event } => self.on_pointer_motion_absolute::<B>(event),
            InputEvent::PointerButton { event } => {
                if self.debounce_pointer_button::<B>(&event) {
                    return;
                }
                let pressed = event.state() == ButtonState::Pressed;
                // Pressed: before the click (a held Super still moves the window).
                if pressed {
                    self.sticky_button(true);
                }
                self.on_pointer_button::<B>(event);
                if !pressed {
                    self.sticky_button(false);
                }
            }
            InputEvent::PointerAxis { event } => self.on_pointer_axis::<B>(event),
            e @ (InputEvent::GestureSwipeBegin { .. }
            | InputEvent::GestureSwipeUpdate { .. }
            | InputEvent::GestureSwipeEnd { .. }
            | InputEvent::GesturePinchBegin { .. }
            | InputEvent::GesturePinchUpdate { .. }
            | InputEvent::GesturePinchEnd { .. }
            | InputEvent::GestureHoldBegin { .. }
            | InputEvent::GestureHoldEnd { .. }) => self.on_gesture(e),
            e @ (InputEvent::TouchDown { .. } | InputEvent::TouchMotion { .. } | InputEvent::TouchUp { .. } | InputEvent::TouchFrame { .. } | InputEvent::TouchCancel { .. }) => self.on_touch(e),
            e @ (InputEvent::TabletToolProximity { .. } | InputEvent::TabletToolAxis { .. } | InputEvent::TabletToolTip { .. } | InputEvent::TabletToolButton { .. }) => self.on_pen(e),
            _ => {}
        }
    }

    fn on_key<B: InputBackend>(&mut self, event: B::KeyboardKeyEvent) {
        let time = Event::time_msec(&event);
        self.key_input(event.key_code(), event.state(), time);
    }

    /// A key from a keyboard (or, in test runs, a virtual keyboard). First
    /// what the Caps Lock key is (key_modes' caps_key), then sticky
    /// modifiers and double taps (sticky.rs), which may hold a modifier's
    /// release back or feed held ones around this key; each key then goes
    /// through key_deliver (the bindings and the plugin, then the client).
    pub fn key_input(&mut self, code: Keycode, key_state: KeyState, time: u32) {
        if self.debounce_key(code, key_state, time) {
            return;
        }
        let Some(code) = self.caps_key_as(code, key_state) else { return };
        // A window that holds the keyboard (keyboard-shortcuts-inhibit: a VM, a game) gets its
        // keys as they are: no holds, no double taps. A hold already waiting goes first.
        if self.sticky.modes.active() && self.shortcuts_inhibited() {
            let codes = self.sticky.release_all();
            self.sticky_release(codes);
            self.key_deliver(code, key_state, time);
            return;
        }
        if !self.sticky.modes.active() {
            self.key_deliver(code, key_state, time);
            return;
        }
        match key_state {
            KeyState::Pressed => {
                let kind = crate::sticky::mod_kind(self.key_base_sym(code));
                let plan = self.sticky.press(code.raw(), kind, time);
                for c in plan.before {
                    self.key_deliver(c.into(), KeyState::Released, time);
                }
                self.key_deliver(code, key_state, time);
                for c in plan.after {
                    self.key_deliver(c.into(), KeyState::Released, time);
                }
            }
            KeyState::Released => {
                let r = self.sticky.release(code.raw(), time);
                if r.hold {
                    self.sticky_wait();
                } else {
                    self.key_deliver(code, key_state, time);
                }
                let mut tapped = r.double_tap;
                if r.toggle_caps {
                    self.toggle_caps_lock();
                    if self.seat.get_keyboard().is_some_and(|k| k.modifier_state().caps_lock) {
                        tapped |= crate::sticky::MOD_CAPS;
                    }
                }
                if tapped != 0 && !self.wm.locked {
                    self.plugin_key_gesture(crate::plugin::abi::MS_KEY_DOUBLE_TAP, tapped);
                }
            }
        }
        self.sticky_tell();
    }

    /// The Caps Lock key as key_modes' caps_key makes it: another key's
    /// code, or None (taken: off, or the plugin's action). Its release goes
    /// the way its press went, whatever the setting is by then.
    fn caps_key_as(&mut self, code: Keycode, key_state: KeyState) -> Option<Keycode> {
        const CAPS: u32 = 58 + 8;
        if code.raw() != CAPS {
            return Some(code);
        }
        let mapped = match key_state {
            KeyState::Pressed => {
                // evdev + 8: Esc 1, Backspace 14, Left Ctrl 29, Left Meta 125.
                let m = match self.caps_key {
                    crate::plugin::abi::MS_CAPS_ACTION if self.shortcuts_inhibited() => Some(CAPS),
                    crate::plugin::abi::MS_CAPS_ACTION => {
                        if !self.wm.locked {
                            let mods = self.current_mod_bits();
                            self.plugin_key_gesture(crate::plugin::abi::MS_KEY_CAPS, mods);
                        }
                        None
                    }
                    crate::plugin::abi::MS_CAPS_ESCAPE => Some(1 + 8),
                    crate::plugin::abi::MS_CAPS_BACKSPACE => Some(14 + 8),
                    crate::plugin::abi::MS_CAPS_CTRL => Some(29 + 8),
                    crate::plugin::abi::MS_CAPS_SUPER => Some(125 + 8),
                    crate::plugin::abi::MS_CAPS_OFF => None,
                    _ => Some(CAPS),
                };
                self.caps_down = Some(m);
                m
            }
            KeyState::Released => self.caps_down.take().unwrap_or(Some(CAPS)),
        };
        mapped.map(Keycode::from)
    }

    /// The key's keysym with no modifiers, in the current layout (0: none).
    fn key_base_sym(&mut self, code: Keycode) -> u32 {
        let Some(kb) = self.seat.get_keyboard() else { return 0 };
        kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            let keymap = unsafe { xkb.keymap() };
            let layout = xkb.active_layout().0;
            keymap.key_get_syms_by_level(code, layout, 0).first().map_or(0, |s| s.raw())
        })
    }

    fn current_mod_bits(&self) -> u32 {
        let mods = self.seat.get_keyboard().map(|k| k.modifier_state()).unwrap_or_default();
        self.mod_bits(&mods)
    }

    /// The wait for the next key, (re)started: the held modifiers go at its end.
    fn sticky_wait(&mut self) {
        let gen = self.sticky.gen;
        let ms = self.sticky.modes.sticky_ms.max(200) as u64;
        let _ = self.loop_handle.insert_source(Timer::from_duration(Duration::from_millis(ms)), move |_, _, state: &mut State| {
            let codes = state.sticky.timeout(gen);
            state.sticky_release(codes);
            TimeoutAction::Drop
        });
    }

    /// Held modifiers' releases to the keyboard now.
    pub fn sticky_release(&mut self, codes: Vec<u32>) {
        if !codes.is_empty() {
            let time = self.time_ms();
            for c in codes {
                self.key_deliver(c.into(), KeyState::Released, time);
            }
            self.needs_redraw = true;
        }
        self.sticky_tell();
    }

    /// MS_KEY_LATCHED to the plugin when the held set changed.
    fn sticky_tell(&mut self) {
        let mask = self.sticky.latched_mask();
        if mask != self.sticky_told {
            self.sticky_told = mask;
            self.plugin_key_gesture(crate::plugin::abi::MS_KEY_LATCHED, mask);
        }
    }

    /// Drop a mechanical bounce press arriving within `key_debounce_ms` of the
    /// same key's last release, along with that bounced press's matching release.
    fn debounce_key(&mut self, code: Keycode, key_state: KeyState, time: u32) -> bool {
        debounce_press_release(
            self.key_debounce_ms,
            &mut self.key_last_release,
            &mut self.debounced_keys,
            code.raw(),
            key_state == KeyState::Pressed,
            time,
        )
    }

    fn debounce_pointer_button<B: InputBackend>(&mut self, event: &B::PointerButtonEvent) -> bool {
        debounce_press_release(
            self.input_cfg.mouse_debounce_ms,
            &mut self.button_last_release,
            &mut self.debounced_buttons,
            event.button_code(),
            event.state() == ButtonState::Pressed,
            Event::time_msec(event),
        )
    }

    /// key_modes(): the new settings; a hold in progress ends when sticky goes off.
    pub fn set_key_modes(&mut self, modes: crate::sticky::Modes, caps_key: u32, debounce_ms: u32) {
        self.caps_key = caps_key;
        self.key_debounce_ms = debounce_ms;
        if debounce_ms == 0 {
            self.key_last_release.clear();
        }
        if self.sticky.modes == modes {
            return;
        }
        let codes = if !modes.sticky { self.sticky.release_all() } else { Vec::new() };
        self.sticky.modes = modes;
        self.sticky_release(codes);
    }

    /// Runtime keymap switch (`ms_host.set_keymap`): releases held sticky modifiers
    /// and compiles either an explicit XKB keymap string, an XkbConfig, or the
    /// startup KeyboardConfig default when all fields are empty.
    pub fn set_keymap(&mut self, layout: &str, variant: &str, options: &str, keymap_text: &str) -> bool {
        let Some(kb) = self.seat.get_keyboard() else { return false };
        let codes = self.sticky.release_all();
        self.sticky_release(codes);
        let res = if !keymap_text.is_empty() {
            kb.set_keymap_from_string(self, keymap_text.to_string())
        } else if !layout.is_empty() || !variant.is_empty() || !options.is_empty() {
            let xkb = XkbConfig {
                layout,
                variant,
                options: if options.is_empty() { None } else { Some(options.to_string()) },
                ..Default::default()
            };
            kb.set_xkb_config(self, xkb)
        } else {
            let (def_layout, def_variant) = self.config.keyboard.effective_layout();
            let def_opts = self.config.keyboard.options.clone();
            let xkb = XkbConfig {
                layout: &def_layout,
                variant: &def_variant,
                options: if def_opts.is_empty() { None } else { Some(def_opts) },
                ..Default::default()
            };
            kb.set_xkb_config(self, xkb)
        };
        if let Err(err) = res {
            tracing::warn!("set_keymap failed ({err:?}); keeping previous keymap");
            return false;
        }
        self.osk.keymaps += 1;
        true
    }

    /// A pointer button: a held modifier down makes it a chord; let go, it
    /// uses up the hold (Shift+click, Super+drag).
    pub(crate) fn sticky_button(&mut self, pressed: bool) {
        if !self.sticky.modes.active() {
            return;
        }
        if pressed {
            self.sticky.button_press();
        } else {
            let codes = self.sticky.button_release();
            self.sticky_release(codes);
        }
    }

    /// Caps Lock flipped without its key (a double-tapped Shift): the xkb
    /// state's locked Lock modifier, then the focused client and the LEDs.
    fn toggle_caps_lock(&mut self) {
        use smithay::input::keyboard::KeyboardTarget;
        let Some(kb) = self.seat.get_keyboard() else { return };
        let mut m = kb.modifier_state();
        m.caps_lock = !m.caps_lock;
        if kb.set_modifier_state(m) == 0 {
            return;
        }
        let seat = self.seat.clone();
        if let Some(focus) = kb.current_focus() {
            focus.modifiers(&seat, self, kb.modifier_state(), SERIAL_COUNTER.next_serial());
        }
        let leds = kb.led_state();
        smithay::input::SeatHandler::led_state_changed(self, &seat, leds);
        self.needs_redraw = true;
    }

    /// One key through the bindings and the plugin, then to the client.
    pub(crate) fn key_deliver(&mut self, code: Keycode, key_state: KeyState, time: u32) {
        if self.key_waits(code, key_state, time) {
            return;
        }
        let serial = SERIAL_COUNTER.next_serial();
        let Some(kb) = self.seat.get_keyboard() else { return };
        self.in_key_hook = true;
        let mut pressed: Option<(u32, ModifiersState)> = None;
        let (outcome, mods_changed) = kb.input_intercept::<KeyOutcome, _>(self, code, key_state, |state, mods, handle| {
            let sym = handle.raw_syms().first().copied().unwrap_or_else(|| handle.modified_sym());
            let raw = sym.raw();
            pressed = Some((raw, *mods));
            if key_state == KeyState::Pressed {
                // A card of the overlay has the keyboard (secure_input.rs): the plugin's,
                // and whatever it says of it, no client's. VT switching stays.
                if state.secure.keys() && !state.wm.locked {
                    state.suppressed_keys.push(code.raw());
                    if let Some(a @ Action::Vt(_)) = state.binding(mods, sym) {
                        return KeyOutcome::Action(a);
                    }
                    state.hook_char = handle.modified_sym().key_char().filter(|c| !c.is_control()).map_or(0, |c| c as u32);
                    state.plugin_key(sym.raw(), mods);
                    state.hold_requested = false;
                    return KeyOutcome::Action(Action::None);
                }
                // Locked, or the focused client inhibits shortcuts: every key
                // goes to it; only VT switching stays (it must, to get out).
                // Game mode: the plugin decides (it takes only its workspace keys), anything
                // else goes to the game, a shortcut-inhibiting one too; VT switching stays.
                if state.game_keys && !state.wm.locked {
                    if let Some(a @ Action::Vt(_)) = state.binding(mods, sym) {
                        state.suppressed_keys.push(code.raw());
                        return KeyOutcome::Action(a);
                    }
                    state.hook_char = handle.modified_sym().key_char().filter(|c| !c.is_control()).map_or(0, |c| c as u32);
                    return match state.key_verdict(code, time, sym, mods, false) {
                        KeyVerdict::Hold => KeyOutcome::Hold,
                        KeyVerdict::Later => KeyOutcome::Later,
                        KeyVerdict::Passed => KeyOutcome::Forward,
                        KeyVerdict::Taken => {
                            state.suppressed_keys.push(code.raw());
                            KeyOutcome::Action(Action::None)
                        }
                    };
                }
                if state.wm.locked || state.shortcuts_inhibited() {
                    if let Some(a @ Action::Vt(_)) = state.binding(mods, sym) {
                        state.suppressed_keys.push(code.raw());
                        return KeyOutcome::Action(a);
                    }
                    // The hardware keys are controls, not shortcuts: they
                    // still reach the interface layer over a
                    // shortcut-inhibiting window (a fullscreen game or a VM
                    // can't swallow them), and volume/brightness work on the
                    // lock screen too; there the power button only wakes the
                    // screen (its menu would be under the lock).
                    let raw = sym.raw();
                    let control = matches!(
                        raw,
                        keysyms::KEY_XF86AudioRaiseVolume
                            | keysyms::KEY_XF86AudioLowerVolume
                            | keysyms::KEY_XF86AudioMute
                            | keysyms::KEY_XF86MonBrightnessUp
                            | keysyms::KEY_XF86MonBrightnessDown
                            | keysyms::KEY_XF86KbdBrightnessUp
                            | keysyms::KEY_XF86KbdBrightnessDown
                    ) || (!state.wm.locked
                        && matches!(
                            raw,
                            keysyms::KEY_XF86AudioPlay
                                | keysyms::KEY_XF86AudioPause
                                | keysyms::KEY_XF86AudioStop
                                | keysyms::KEY_XF86AudioNext
                                | keysyms::KEY_XF86AudioPrev
                                | keysyms::KEY_XF86AudioMicMute
                                | keysyms::KEY_XF86PowerOff
                        ));
                    if control {
                        state.hook_char = 0;
                        match state.key_verdict(code, time, sym, mods, false) {
                            KeyVerdict::Later => return KeyOutcome::Later,
                            KeyVerdict::Passed => {}
                            _ => {
                                state.suppressed_keys.push(code.raw());
                                return KeyOutcome::Action(Action::None);
                            }
                        }
                    }
                    return KeyOutcome::Forward;
                }
                if sym.raw() == keysyms::KEY_Escape && state.wm.drag.is_some() {
                    state.suppressed_keys.push(code.raw());
                    return KeyOutcome::Action(Action::CancelDrag);
                }
                // The interface layer first: its bindings win. It gets the key without
                // its modifiers (for bindings) and, apart, what it types (key_char).
                state.hook_char = handle.modified_sym().key_char().filter(|c| !c.is_control()).map_or(0, |c| c as u32);
                match state.key_verdict(code, time, sym, mods, true) {
                    KeyVerdict::Hold => return KeyOutcome::Hold,
                    KeyVerdict::Later => return KeyOutcome::Later,
                    KeyVerdict::Passed => {}
                    KeyVerdict::Taken => {
                        state.suppressed_keys.push(code.raw());
                        return KeyOutcome::Action(Action::None);
                    }
                }
                if let Some(a) = state.binding(mods, sym) {
                    state.suppressed_keys.push(code.raw());
                    return KeyOutcome::Action(a);
                }
            } else if state.held_key.is_some_and(|h| h.code == code) {
                // Released while still held back: a tap, delivered whole.
                let sym = handle.raw_syms().first().copied().unwrap_or_else(|| handle.modified_sym());
                state.plugin_key_release(sym.raw(), mods);
                return KeyOutcome::HeldRelease;
            } else if let Some(pos) = state.suppressed_keys.iter().position(|k| *k == code.raw()) {
                state.suppressed_keys.remove(pos);
                // The plugin hears it let go (it repeats the keys it takes itself).
                if !state.wm.locked {
                    let sym = handle.raw_syms().first().copied().unwrap_or_else(|| handle.modified_sym());
                    state.plugin_key_up(sym.raw(), mods);
                }
                return KeyOutcome::Action(Action::None);
            } else if !state.wm.locked {
                // The release of a key that went through: the plugin hears
                // it (a modifier tapped alone), the client gets it anyway.
                let sym = handle.raw_syms().first().copied().unwrap_or_else(|| handle.modified_sym());
                state.plugin_key_release(sym.raw(), mods);
            }
            KeyOutcome::Forward
        });
        self.in_key_hook = false;
        self.hold_requested = false;
        // Settled from inside the hook: the held press goes first.
        if let Some(deliver) = self.hold_end_pending.take() {
            self.settle_held_key(deliver);
        }
        match outcome {
            KeyOutcome::Forward => {
                kb.input_forward(self, code, key_state, serial, time, mods_changed);
                if let Some((raw, mods)) = pressed {
                    self.key_went(code, key_state, raw, &mods);
                }
            }
            KeyOutcome::Later => {}
            KeyOutcome::Action(a) => {
                if key_state == KeyState::Pressed {
                    self.cancel_sentence_gesture(true);
                } else {
                    self.on_gesture_key_release(code);
                }
                self.do_action(a);
            }
            KeyOutcome::Hold => self.key_held(code, time),
            KeyOutcome::HeldRelease => {
                self.settle_held_key(true);
                kb.input_forward(self, code, key_state, serial, time, true);
            }
        }
    }

    /// A key went to the client: the sentence gestures (Backspace, Left, Right) follow it.
    pub(crate) fn key_went(&mut self, code: Keycode, key_state: KeyState, raw: u32, mods: &ModifiersState) {
        if self.wm.locked || self.shortcuts_inhibited() || self.game_keys {
            return;
        }
        if key_state == KeyState::Released {
            return self.on_gesture_key_release(code);
        }
        let plain = !mods.ctrl && !mods.alt && !mods.logo && !mods.shift;
        let kind = match raw {
            keysyms::KEY_BackSpace if plain => Some(SentenceGestureKind::DeleteBack),
            keysyms::KEY_Left if plain => Some(SentenceGestureKind::MoveLeft),
            keysyms::KEY_Right if plain => Some(SentenceGestureKind::MoveRight),
            _ => None,
        };
        if let Some(kind) = kind {
            self.on_gesture_key_press(code, kind);
        } else if !matches!(raw, keysyms::KEY_Shift_L..=keysyms::KEY_Hyper_R) {
            self.cancel_sentence_gesture(true);
        }
    }

    /// A press the plugin holds back (key_hold).
    pub(crate) fn key_held(&mut self, code: Keycode, time: u32) {
        self.settle_held_key(true); // one at a time
        self.held_key = Some(HeldKey { code, time });
    }

    /// A press no client gets: nor its release.
    pub(crate) fn key_swallowed(&mut self, code: Keycode) {
        self.suppressed_keys.push(code.raw());
        self.cancel_sentence_gesture(true);
    }

    /// key_hold_end(): inside the key hook it waits for the hook to return.
    pub fn end_key_hold(&mut self, deliver: bool) {
        if self.in_key_hook {
            self.hold_end_pending = Some(deliver);
        } else {
            self.settle_held_key(deliver);
        }
    }

    /// The held press to the client now (with the modifiers it changed),
    /// or never: then its release is swallowed like a taken key's.
    fn settle_held_key(&mut self, deliver: bool) {
        let Some(h) = self.held_key.take() else { return };
        if deliver {
            let Some(kb) = self.seat.get_keyboard() else { return };
            kb.input_forward(self, h.code, KeyState::Pressed, SERIAL_COUNTER.next_serial(), h.time, true);
        } else {
            self.suppressed_keys.push(h.code.raw());
        }
    }

    /// key_tap(): `count` taps (press, release) of the key that types
    /// `keysym` to the focused client's wl_keyboards, written straight to
    /// them so no binding, plugin hook or grab sees them. Held modifiers are
    /// cleared around the taps (locks kept) and the real ones sent back, so
    /// the client's idea of the keyboard is unchanged after. In C terms: a
    /// few wl_keyboard_send_modifiers()/wl_keyboard_send_key() calls.
    pub fn plugin_key_tap(&mut self, keysym: u32, count: u32) -> bool {
        if self.desk_away {
            return false; // (the keyboard is another desk's)
        }
        use smithay::reexports::wayland_server::protocol::wl_keyboard::KeyState as WlKeyState;
        use smithay::reexports::wayland_server::Resource;
        let Some(kb) = self.seat.get_keyboard() else { return false };
        let Some(focus) = kb.current_focus() else { return false };
        let Some(client) = focus.client() else { return false };
        let want = Keysym::new(keysym);
        // The first key whose unshifted symbol, in the current layout, is it.
        let code = kb.with_xkb_state(self, |ctx| {
            let xkb = ctx.xkb().lock().unwrap();
            // SAFETY: borrowed only inside this closure, while `xkb` lives.
            let keymap = unsafe { xkb.keymap() };
            let layout = xkb.active_layout().0;
            let (min, max) = (keymap.min_keycode().raw(), keymap.max_keycode().raw());
            (min..=max).find(|&c| keymap.key_get_syms_by_level(c.into(), layout, 0).contains(&want))
        });
        let Some(code) = code else { return false };
        let real = kb.modifier_state().serialized;
        let time = self.time_ms();
        for k in kb.client_keyboards(&client) {
            k.modifiers(SERIAL_COUNTER.next_serial().into(), 0, 0, real.locked, real.layout_effective);
            for _ in 0..count {
                k.key(SERIAL_COUNTER.next_serial().into(), time, code - 8, WlKeyState::Pressed);
                k.key(SERIAL_COUNTER.next_serial().into(), time, code - 8, WlKeyState::Released);
            }
            k.modifiers(SERIAL_COUNTER.next_serial().into(), real.depressed, real.latched, real.locked, real.layout_effective);
        }
        true
    }

    /// A point kept on the outputs: on one as it is, else at the nearest
    /// point of the nearest one (the arrangement may leave gaps and
    /// corners outside every monitor).
    pub(crate) fn clamp_to_outputs(&self, p: Point<f64, Logical>) -> Point<f64, Logical> {
        let mut best: Option<(f64, Point<f64, Logical>)> = None;
        for o in &self.outputs {
            let g = self.output_geometry(o).to_f64();
            let q = Point::<f64, Logical>::from((p.x.clamp(g.loc.x, g.loc.x + g.size.w - 1.0), p.y.clamp(g.loc.y, g.loc.y + g.size.h - 1.0)));
            let d = (q.x - p.x).powi(2) + (q.y - p.y).powi(2);
            if best.is_none_or(|(bd, _)| d < bd) {
                best = Some((d, q));
            }
        }
        best.map_or(p, |(_, q)| q)
    }

    /// Whether the pointer currently has an active `Locked` constraint on its focused surface.
    pub fn pointer_is_locked(&self) -> bool {
        use smithay::wayland::pointer_constraints::{with_pointer_constraint, PointerConstraint};
        let pointer = self.pointer.clone();
        pointer.current_focus().is_some_and(|s| {
            with_pointer_constraint(&s, &pointer, |c| {
                c.is_some_and(|c| c.is_active() && matches!(&*c, PointerConstraint::Locked(_)))
            })
        })
    }

    /// Re-pick the pointer focus at the pointer's current spot, for when the
    /// scene moved under a still pointer (workspace switch, a window mapped,
    /// closed or moved). wl_pointer.enter/leave is the compositor's job on
    /// any change of what is under the pointer, not only on motion; without
    /// this a click after a switch went to the window that slid away.
    /// `always`: send the motion even when the surface is the same (its
    /// local position may have moved), as before a button press — never when
    /// the pointer is locked on that surface, or a click emits a synthetic
    /// wl_pointer.motion at the frozen lock coordinates.
    pub fn refresh_pointer_focus(&mut self, always: bool) {
        let pointer = self.pointer.clone();
        if pointer.is_grabbed() || self.hands_in_app() || self.touch.away && self.touch.finger && !always {
            return;  // (a finger that is gone points at nothing, one an app has is no pointer)
        }
        let pos = pointer.current_location();
        let under = self.surface_under(pos);
        let same = pointer.current_focus().as_ref() == under.as_ref().map(|(s, _)| s);
        if same && (!always || self.pointer_is_locked()) {
            return;
        }
        let serial = SERIAL_COUNTER.next_serial();
        let time = self.clock.now().as_millis() as u32;
        self.apart_meets(under.as_ref().map(|(s, _)| s));
        pointer.motion(self, under, &MotionEvent { location: pos, serial, time });
        pointer.frame(self);
    }

    fn point_in_confine(
        &self,
        pos: Point<f64, Logical>,
        under: &Option<(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface, Point<f64, Logical>)>,
        surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface,
        origin: Point<f64, Logical>,
        region: Option<&smithay::wayland::compositor::RegionAttributes>,
    ) -> bool {
        let inside_surface = under.as_ref().is_some_and(|(s, _)| s == surface);
        let local = pos - origin;
        let inside_region = region.is_none_or(|r| r.contains(local.to_i32_round()));
        inside_surface && inside_region
    }

    fn clamp_to_confine(
        &self,
        current: Point<f64, Logical>,
        pos: Point<f64, Logical>,
        surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface,
        origin: Point<f64, Logical>,
        region: Option<&smithay::wayland::compositor::RegionAttributes>,
    ) -> Option<(
        Point<f64, Logical>,
        Option<(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface, Point<f64, Logical>)>,
    )> {
        use smithay::wayland::compositor::RectangleKind;

        let clamp_rect = |p: Point<f64, Logical>, r: smithay::utils::Rectangle<i32, Logical>| -> Point<f64, Logical> {
            let max_x = (r.loc.x + r.size.w - 1).max(r.loc.x) as f64;
            let max_y = (r.loc.y + r.size.h - 1).max(r.loc.y) as f64;
            Point::from((p.x.clamp(r.loc.x as f64, max_x), p.y.clamp(r.loc.y as f64, max_y)))
        };

        let mut candidates: Vec<Point<f64, Logical>> = Vec::with_capacity(3);
        if let Some(r) = region {
            let cur_local = (current - origin).to_i32_round();
            if let Some((_, rect)) = r
                .rects
                .iter()
                .rev()
                .find(|(k, rect)| matches!(k, RectangleKind::Add) && rect.contains(cur_local))
            {
                candidates.push(origin + clamp_rect(pos - origin, *rect));
            }
        } else {
            let root = crate::state::root_surface(surface);
            if &root == surface {
                if let Some(geo) = self.surface_screen_geometry(&root).filter(|g| g.size.w > 0 && g.size.h > 0) {
                    candidates.push(clamp_rect(pos, geo));
                }
            }
        }
        if (pos.x - current.x).abs() > f64::EPSILON {
            candidates.push(Point::from((pos.x, current.y)));
        }
        if (pos.y - current.y).abs() > f64::EPSILON {
            candidates.push(Point::from((current.x, pos.y)));
        }

        for cand in candidates {
            let under = self.surface_under(cand);
            if self.point_in_confine(cand, &under, surface, origin, region) {
                return Some((cand, under));
            }
        }
        None
    }

    pub(crate) fn on_pointer_motion<B: InputBackend>(&mut self, event: B::PointerMotionEvent) {
        use smithay::wayland::pointer_constraints::{with_pointer_constraint, PointerConstraint};
        let serial = SERIAL_COUNTER.next_serial();
        let delta = event.delta();
        let pointer = self.pointer.clone();
        let current = pointer.current_location();
        let mut pos = self.clamp_to_outputs(current + delta);

        // Pointer constraints of the surface under the pointer now: locked
        // = the pointer stays put (only relative motion goes out);
        // confined = it may not leave the surface's region.
        let here = self.surface_under(current);
        let mut locked = false;
        let mut confine: Option<(smithay::reexports::wayland_server::protocol::wl_surface::WlSurface, Point<f64, Logical>, Option<smithay::wayland::compositor::RegionAttributes>)> = None;
        if let Some((surface, origin)) = &here {
            with_pointer_constraint(surface, &pointer, |c| {
                let Some(c) = c.filter(|c| c.is_active()) else { return };
                match &*c {
                    PointerConstraint::Locked(_) => locked = true,
                    PointerConstraint::Confined(cp) => confine = Some((surface.clone(), *origin, cp.region().cloned())),
                }
            });
        }
        let rel = RelativeMotionEvent { delta, delta_unaccel: event.delta_unaccel(), utime: event.time() };
        if locked {
            pointer.relative_motion(self, here, &rel);
            pointer.frame(self);
            return;
        }
        let mut under = self.surface_under(pos);
        if let Some((surface, origin, region)) = &confine {
            if !self.point_in_confine(pos, &under, surface, *origin, region.as_ref()) {
                if let Some((clamped_pos, clamped_under)) =
                    self.clamp_to_confine(current, pos, surface, *origin, region.as_ref())
                {
                    pos = clamped_pos;
                    under = clamped_under;
                } else {
                    pointer.relative_motion(self, here, &rel);
                    pointer.frame(self);
                    return;
                }
            }
        }
        self.apart_meets(under.as_ref().map(|(s, _)| s));
        pointer.motion(self, under.clone(), &MotionEvent { location: pos, serial, time: event.time_msec() });
        pointer.relative_motion(self, under.clone(), &rel);
        pointer.frame(self);
        self.pointer_to_plugin(pos);
        // Entering a surface with a constraint (inside its region) turns it on.
        if let Some((surface, origin)) = &under {
            let local = pos - *origin;
            with_pointer_constraint(surface, &pointer, |c| {
                if let Some(c) = c {
                    if !c.is_active() && c.region().is_none_or(|r| r.contains(local.to_i32_round())) {
                        c.activate();
                    }
                }
            });
        }
        self.cursor_moved = true;
    }

    /// A button behind the lock: straight to the lock surface.
    pub(crate) fn on_locked_button<B: InputBackend>(&mut self, event: B::PointerButtonEvent) {
        let serial = SERIAL_COUNTER.next_serial();
        let pointer = self.pointer.clone();
        pointer.button(self, &ButtonEvent { button: event.button_code(), state: event.state(), serial, time: event.time_msec() });
        pointer.frame(self);
    }

    fn on_pointer_motion_absolute<B: InputBackend>(&mut self, event: B::PointerMotionAbsoluteEvent) {
        let serial = SERIAL_COUNTER.next_serial();
        let Some(out) = self.primary_output().cloned() else { return };
        let og = self.output_geometry(&out);
        let pos = event.position_transformed(og.size) + og.loc.to_f64();
        let under = self.surface_under(pos);
        let pointer = self.pointer.clone();
        self.apart_meets(under.as_ref().map(|(s, _)| s));
        pointer.motion(self, under, &MotionEvent { location: pos, serial, time: event.time_msec() });
        pointer.frame(self);
        self.pointer_to_plugin(pos);
        self.cursor_moved = true;
    }

    /// The pointer's new spot to the plugin (primary-output-local), never
    /// while locked.
    /// For testing headless (no virtual pointer): the pointer to (x, y) on
    /// the primary output, then optionally the left button, routed like
    /// real input (clients, grabs, the plugin).
    pub fn test_key(&mut self, code: u32, pressed: bool) {
        let Some(kb) = self.seat.get_keyboard() else { return };
        self.input_activity();
        let serial = SERIAL_COUNTER.next_serial();
        let time = self.clock.now().as_millis() as u32;
        let state = if pressed { KeyState::Pressed } else { KeyState::Released };
        kb.input::<(), _>(self, (code + 8).into(), state, serial, time, |_, _, _| FilterResult::Forward);
        self.needs_redraw = true;
    }

    /// Main modifier + a button on a window: moved with the left one, resized with the right one, by whoever places it.
    fn mod_drag(&mut self, id: u64, button: u32, pos: Point<f64, Logical>, serial: Serial) -> bool {
        let mods = self.seat.get_keyboard().map(|k| k.modifier_state()).unwrap_or_default();
        if !self.main_mod(&mods) || (button != BTN_LEFT && button != BTN_RIGHT) {
            return false;
        }
        let start = GrabStartData { focus: None, button, location: pos };
        if button == BTN_LEFT {
            if self.ask_move(id, start.clone(), serial) != Some(false) {
                // The plugin's, or its answer is awaited.
            } else if !self.plugin.is_loaded() && self.drag_eligible(id) {
                // As move_request: the core's tile drag is the
                // no-plugin fallback only (the plugin's tiles
                // would put the window straight back).
                self.arm_tile_drag(id, start, serial, false);
            } else {
                self.begin_move(id, start, serial);
            }
        } else {
            let r = self.wm.get(id).map(|w| w.target).unwrap_or_default();
            // Its own output's px (an extra output's window).
            let og = self.wm.get(id).and_then(|w| self.win_screen_output(w)).map(|o| self.output_geometry(&o)).unwrap_or_default();
            let local = pos - og.loc.to_f64();
            let edges = Edges {
                left: local.x < (r.loc.x + r.size.w / 2) as f64,
                right: local.x >= (r.loc.x + r.size.w / 2) as f64,
                top: local.y < (r.loc.y + r.size.h / 2) as f64,
                bottom: local.y >= (r.loc.y + r.size.h / 2) as f64,
            };
            let bits = edges.top as u32 | (edges.bottom as u32) << 1 | (edges.left as u32) << 2 | (edges.right as u32) << 3;
            if !self.ask_resize(id, start.clone(), serial, edges, bits) {
                self.begin_resize(id, start, serial, edges);
            }
        }
        true
    }

    pub fn test_pointer(&mut self, x: f64, y: f64, button: Option<bool>, right: bool) {
        self.touch_over();
        self.input_activity();
        let which = if right { BTN_RIGHT } else { BTN_LEFT };
        let og = self.primary_output().map(|o| self.output_geometry(o)).unwrap_or_default();
        let pos = Point::<f64, Logical>::from((og.loc.x as f64 + x, og.loc.y as f64 + y));
        let pointer = self.pointer.clone();
        let time = self.clock.now().as_millis() as u32;
        let under = self.surface_under(pos);
        self.apart_meets(under.as_ref().map(|(s, _)| s));
        pointer.motion(self, under.clone(), &MotionEvent { location: pos, serial: SERIAL_COUNTER.next_serial(), time });
        pointer.frame(self);
        self.pointer_to_plugin(pos);
        // As real motion (on_pointer_motion): entering a surface with a constraint turns it on.
        if let Some((surface, origin)) = &under {
            use smithay::wayland::pointer_constraints::with_pointer_constraint;
            let local = pos - *origin;
            with_pointer_constraint(surface, &pointer, |c| {
                if let Some(c) = c {
                    if !c.is_active() && c.region().is_none_or(|r| r.contains(local.to_i32_round())) {
                        c.activate();
                    }
                }
            });
        }
        if let Some(pressed) = button {
            if pressed {
                self.field_press(pos, By::Mouse);
                self.sticky_button(true);
            } else {
                self.field_lifted();
            }
            // Behind the lock only the lock surface gets it, as with a real button.
            let secure = self.secure_button(which, pressed);
            if !self.wm.locked {
                self.plugin_button(which, pressed);
            }
            if secure {
                if !pressed {
                    self.sticky_button(false);
                }
                self.needs_redraw = true;
                return;
            }
            // Click to focus, as a real press (on_pointer_button) does.
            if pressed && !self.wm.locked && !pointer.is_grabbed() && self.wm.overview_progress() <= 0.01 {
                match self.window_at(pos) {
                    Some(id) if self.wm.keyless(id) => {}
                    Some(id) => {
                        self.wm.focus_window(Some(id));
                        self.focus_changed_by_wm();
                        if self.mod_drag(id, which, pos, SERIAL_COUNTER.next_serial()) {
                            self.needs_redraw = true;
                            return;
                        }
                    }
                    None => self.focus_layer_under(pos),
                }
            }
            let state = if pressed { ButtonState::Pressed } else { ButtonState::Released };
            self.apart_person_clicked();
            pointer.button(self, &ButtonEvent { serial: SERIAL_COUNTER.next_serial(), time, button: which, state });
            pointer.frame(self);
            if !pressed {
                self.sticky_button(false);
            }
            self.needs_redraw = true;
        }
        // A move alone redraws only the cursor (unless what it touched asks for more).
        self.cursor_moved = true;
    }

    pub(crate) fn pointer_to_plugin(&mut self, pos: Point<f64, Logical>) {
        if self.wm.locked {
            return;
        }
        let og = self.main_area();
        self.plugin_pointer(pos.x - og.loc.x as f64, pos.y - og.loc.y as f64);
    }

    /// Whether a button is kept from clients: pressed while a modal card has
    /// the pointer, or the release of such a press (the card may be gone by
    /// then). Asked before the plugin gets it: its answer may close the card.
    fn secure_button(&mut self, button: u32, pressed: bool) -> bool {
        if pressed {
            let secure = self.secure.pointer() && !self.wm.locked;
            if secure && !self.secure.buttons.contains(&button) {
                self.secure.buttons.push(button);
            }
            return secure;
        }
        let at = self.secure.buttons.iter().position(|b| *b == button);
        at.map(|i| self.secure.buttons.remove(i)).is_some()
    }

    pub(crate) fn on_pointer_button<B: InputBackend>(&mut self, event: B::PointerButtonEvent) {
        let serial = SERIAL_COUNTER.next_serial();
        let button = event.button_code();
        let state = event.state();
        if state == ButtonState::Pressed && !self.wm.locked {
            self.refresh_pointer_focus(true);
        }
        let pos = self.pointer.current_location();
        let pointer = self.pointer.clone();
        let secure = self.secure_button(button, state == ButtonState::Pressed);
        if !self.wm.locked {
            self.plugin_button(button, state == ButtonState::Pressed);
        }
        if secure {
            self.needs_redraw = true;
            return;
        }

        if state == ButtonState::Pressed && !pointer.is_grabbed() {
            let zoomed = self.wm.overview_progress() > 0.01 && self.wm.overview_on;
            if zoomed && !self.plugin_overview() {
                // A press on a window arms it (picked up once it travels,
                // a click otherwise); anywhere else is a click.
                if button == BTN_LEFT {
                    if let Some(id) = self.window_at(pos).filter(|id| self.drag_eligible(*id)) {
                        let start = GrabStartData { focus: None, button, location: pos };
                        self.arm_tile_drag(id, start, serial, true);
                        return;
                    }
                }
                self.overview_click(pos);
                return;
            }
            if zoomed {
                // The plugin's overview: windows take no press; the
                // shell's surfaces over the view do.
                self.focus_layer_under(pos);
            } else if let Some(id) = self.window_at(pos) {
                if self.wm.get(id).is_some_and(|w| w.minimized) {
                    return;
                }
                if !self.wm.keyless(id) {
                    self.wm.focus_window(Some(id));
                    self.focus_changed_by_wm();
                }
                if self.mod_drag(id, button, pos, serial) {
                    return;
                }
            } else {
                self.focus_layer_under(pos);
            }
        }
        self.apart_person_clicked();
        pointer.button(self, &ButtonEvent { button, state, serial, time: event.time_msec() });
        pointer.frame(self);
        self.needs_redraw = true;
    }

    /// A click on an on-demand keyboard layer surface gives it the keyboard.
    pub(crate) fn focus_layer_under(&mut self, pos: Point<f64, Logical>) {
        let Some((surface, _)) = self.surface_under(pos) else { return };
        let root = crate::state::root_surface(&surface);
        let is_kb_layer = self.outputs.iter().any(|o| {
            let map = layer_map_for_output(o);
            let hit = map
                .layer_for_surface(&root, WindowSurfaceType::TOPLEVEL)
                .is_some_and(|l| l.cached_state().keyboard_interactivity != KeyboardInteractivity::None);
            hit
        });
        if is_kb_layer {
            if let Some(kb) = self.seat.get_keyboard() {
                kb.set_focus(self, Some(root), SERIAL_COUNTER.next_serial());
            }
        }
    }

    /// A click anywhere in the overview closes it onto the centred workspace.
    fn overview_click(&mut self, _pos: Point<f64, Logical>) {
        self.wm.close_overview_centered();
        self.ipc.broadcast(&IpcEvent::OverviewChanged { active: self.wm.overview_on });
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    pub(crate) fn on_pointer_axis<B: InputBackend>(&mut self, event: B::PointerAxisEvent) {
        let source = event.source();
        let time = Event::time_msec(&event);
        let mut h = event.amount(Axis::Horizontal).unwrap_or_else(|| event.amount_v120(Axis::Horizontal).unwrap_or(0.0) * 15.0 / 120.0);
        let mut v = event.amount(Axis::Vertical).unwrap_or_else(|| event.amount_v120(Axis::Vertical).unwrap_or(0.0) * 15.0 / 120.0);
        let mut v120_h = event.amount_v120(Axis::Horizontal);
        let mut v120_v = event.amount_v120(Axis::Vertical);
        if matches!(source, AxisSource::Wheel | AxisSource::WheelTilt) {
            let ms = self.input_cfg.wheel_debounce_ms;
            if debounce_wheel_axis(ms, &mut self.wheel_last[0], v, time) {
                v = 0.0;
                v120_v = None;
            }
            if debounce_wheel_axis(ms, &mut self.wheel_last[1], h, time) {
                h = 0.0;
                v120_h = None;
            }
            if h == 0.0 && v == 0.0 {
                return;
            }
        }
        let lifted = |a| source == AxisSource::Finger && event.amount(a) == Some(0.0);
        let axis = AxisIn { source, time, h, v, v120_h, v120_v, stop_h: lifted(Axis::Horizontal), stop_v: lifted(Axis::Vertical) };
        // The plugin's first (its overview steps or scrolls the strip).
        if !self.wm.locked {
            let k = if source == AxisSource::Finger { self.input_cfg.touchpad_scroll } else { self.input_cfg.mouse_scroll } as f64;
            let src = match source {
                AxisSource::Finger => 1,
                AxisSource::Continuous => 2,
                AxisSource::WheelTilt => 3,
                _ => 0,
            };
            let notches = |d: Option<f64>| d.map(|n| (n * k).round() as i32).unwrap_or(0);
            if self.ask_axis(axis, h * k, v * k, notches(v120_h), notches(v120_v), src) {
                return;
            }
        }
        self.axis_pass(axis);
    }

    /// A scroll the plugin didn't take: the core's bindings, then the client.
    pub(crate) fn axis_pass(&mut self, a: AxisIn) {
        let AxisIn { source, time, h, v, v120_h, v120_v, stop_h, stop_v } = a;
        let mods = self.seat.get_keyboard().map(|k| k.modifier_state()).unwrap_or_default();
        if self.secure.pointer() && !self.wm.locked {
            return;
        }
        if (self.wm.overview_on && !self.plugin_overview()) || self.main_mod(&mods) {
            if let Some(steps) = v120_v.filter(|s| *s != 0.0) {
                self.do_action(Action::WorkspaceRel(if steps > 0.0 { 1 } else { -1 }));
            } else if v.abs() > 8.0 {
                self.do_action(Action::WorkspaceRel(if v > 0.0 { 1 } else { -1 }));
            }
            return;
        }
        // The scroll speed setting: touchpad (finger) or mouse (wheel).
        let k = if source == AxisSource::Finger { self.input_cfg.touchpad_scroll } else { self.input_cfg.mouse_scroll } as f64;
        let (h, v) = (h * k, v * k);
        let mut frame = AxisFrame::new(time).source(source);
        if h != 0.0 {
            frame = frame.value(Axis::Horizontal, h);
            if let Some(d) = v120_h {
                frame = frame.v120(Axis::Horizontal, (d * k).round() as i32);
            }
        }
        if v != 0.0 {
            frame = frame.value(Axis::Vertical, v);
            if let Some(d) = v120_v {
                frame = frame.v120(Axis::Vertical, (d * k).round() as i32);
            }
        }
        if stop_h {
            frame = frame.stop(Axis::Horizontal);
        }
        if stop_v {
            frame = frame.stop(Axis::Vertical);
        }
        self.refresh_pointer_focus(false);  // (an agent's window may have it: window_input.rs)
        let pointer = self.pointer.clone();
        pointer.axis(self, frame);
        pointer.frame(self);
    }

    fn schedule_gesture_timer(&mut self, delay: Duration) {
        self.gesture.gen = self.gesture.gen.wrapping_add(1);
        let expected_gen = self.gesture.gen;
        let _ = self.loop_handle.insert_source(
            Timer::from_duration(delay),
            move |_, _, state: &mut State| {
                state.on_gesture_hold_timer(expected_gen);
                TimeoutAction::Drop
            },
        );
    }

    fn on_gesture_key_press(&mut self, code: Keycode, kind: SentenceGestureKind) {
        const HOLD_MS: u64 = 450;
        const DOUBLE_TAP_MS: u64 = 300;
        if !self.input_cfg.sentence_gestures {
            self.cancel_sentence_gesture(true);
            return;
        }
        let now = Instant::now();
        let is_double_tap = self
            .gesture
            .last_tap
            .is_some_and(|(prev_kind, t)| prev_kind == kind && now.duration_since(t) <= Duration::from_millis(DOUBLE_TAP_MS));
        self.gesture.last_tap = None;
        self.gesture.pending_tap = None;
        if is_double_tap {
            self.gesture.held_code = Some(code);
            self.gesture.kind = Some(kind);
            self.gesture.triggered = false;
            self.schedule_gesture_timer(Duration::from_millis(HOLD_MS));
        } else {
            self.gesture.gen = self.gesture.gen.wrapping_add(1);
            self.gesture.held_code = None;
            self.gesture.kind = None;
            self.gesture.triggered = false;
            self.gesture.pending_tap = Some((code, kind, now));
        }
    }

    fn on_gesture_key_release(&mut self, code: Keycode) {
        const DOUBLE_TAP_MS: u64 = 300;
        if let Some((pending_code, kind, pressed_at)) = self.gesture.pending_tap {
            if pending_code == code {
                self.gesture.pending_tap = None;
                self.gesture.last_tap = if pressed_at.elapsed() <= Duration::from_millis(DOUBLE_TAP_MS) {
                    Some((kind, Instant::now()))
                } else {
                    None
                };
                return;
            }
        }
        if self.gesture.held_code == Some(code) {
            self.gesture.gen = self.gesture.gen.wrapping_add(1);
            self.gesture.held_code = None;
            self.gesture.kind = None;
            self.gesture.triggered = false;
            self.gesture.last_tap = None;
        }
    }

    fn cancel_sentence_gesture(&mut self, clear_tap: bool) {
        self.gesture.gen = self.gesture.gen.wrapping_add(1);
        self.gesture.pending_tap = None;
        self.gesture.held_code = None;
        self.gesture.kind = None;
        self.gesture.triggered = false;
        if clear_tap {
            self.gesture.last_tap = None;
        }
    }

    fn on_gesture_hold_timer(&mut self, expected_gen: u64) {
        if self.gesture.gen != expected_gen {
            return;
        }
        let Some(code) = self.gesture.held_code else { return };
        let Some(kind) = self.gesture.kind else { return };
        self.gesture.last_tap = None;
        if !self.input_cfg.sentence_gestures || self.wm.locked || self.shortcuts_inhibited() || self.game_keys {
            self.cancel_sentence_gesture(true);
            return;
        }
        self.execute_sentence_gesture(code, kind);
    }

    fn execute_sentence_gesture(&mut self, code: Keycode, kind: SentenceGestureKind) {
        const SENTENCE_REPEAT_MS: u64 = 350;

        let mut acted = false;
        let surrounding = self.seat.text_input().surrounding_text();
        if let Some((text, cursor, anchor)) = surrounding {
            if cursor == anchor {
                let c = cursor as usize;
                match kind {
                    SentenceGestureKind::DeleteBack => {
                        let bytes = sentence_delete_bytes(&text, c);
                        if bytes > 0 {
                            let ti = self.seat.text_input();
                            ti.with_active_text_input(|obj, _| {
                                obj.delete_surrounding_text(bytes, 0);
                            });
                            ti.done(false);
                            acted = true;
                        }
                    }
                    SentenceGestureKind::MoveLeft => {
                        let bytes = sentence_delete_bytes(&text, c) as usize;
                        if bytes > 0 && c >= bytes && text.is_char_boundary(c - bytes) && text.is_char_boundary(c) {
                            let chars = text[c - bytes..c].chars().count() as u32;
                            if chars > 0 {
                                self.plugin_key_tap(keysyms::KEY_Left, chars.min(4096));
                                acted = true;
                            }
                        }
                    }
                    SentenceGestureKind::MoveRight => {
                        let bytes = sentence_next_bytes(&text, c) as usize;
                        if bytes > 0 && c + bytes <= text.len() && text.is_char_boundary(c) && text.is_char_boundary(c + bytes) {
                            let chars = text[c..c + bytes].chars().count() as u32;
                            if chars > 0 {
                                self.plugin_key_tap(keysyms::KEY_Right, chars.min(4096));
                                acted = true;
                            }
                        }
                    }
                }
            }
        }

        // End the press on the client side before its repeat_delay (600ms)
        // starts repeating single characters, and swallow the physical release.
        if !self.gesture.triggered {
            self.gesture.triggered = true;
            if let Some(kb) = self.seat.get_keyboard() {
                let time = self.time_ms();
                kb.input_forward(self, code, KeyState::Released, SERIAL_COUNTER.next_serial(), time, false);
                self.suppressed_keys.push(code.raw());
            }
        }

        if acted {
            self.schedule_gesture_timer(Duration::from_millis(SENTENCE_REPEAT_MS));
        } else {
            self.gesture.held_code = None;
            self.gesture.kind = None;
        }
    }
}

fn sentence_delete_bytes(text: &str, cursor: usize) -> u32 {
    let cursor = cursor.min(text.len());
    if cursor == 0 || !text.is_char_boundary(cursor) {
        return 0;
    }
    let before = &text[..cursor];
    let trimmed = before.trim_end_matches(|c| c == ' ' || c == '\t');
    if trimmed.is_empty() {
        return cursor as u32;
    }
    if trimmed.ends_with('\n') {
        return if trimmed.len() < before.len() {
            (before.len() - trimmed.len()) as u32
        } else {
            1
        };
    }
    let scan_end = trimmed.trim_end_matches(|c| c == '.' || c == '!' || c == '?').len();
    if scan_end == 0 {
        return cursor as u32;
    }
    let mut last_boundary = 0usize;
    for (idx, ch) in before[..scan_end].char_indices() {
        if ch == '\n' {
            last_boundary = idx + 1;
        } else if matches!(ch, '.' | '!' | '?') {
            let after = &before[idx + ch.len_utf8()..scan_end];
            if after.starts_with(' ') || after.starts_with('\t') {
                let ws_len = after.len() - after.trim_start_matches(|c| c == ' ' || c == '\t').len();
                last_boundary = idx + ch.len_utf8() + ws_len;
            }
        }
    }
    (cursor - last_boundary) as u32
}

fn sentence_next_bytes(text: &str, cursor: usize) -> u32 {
    let cursor = cursor.min(text.len());
    if cursor >= text.len() || !text.is_char_boundary(cursor) {
        return 0;
    }
    let after = &text[cursor..];
    for (idx, ch) in after.char_indices() {
        if ch == '\n' {
            return (idx + 1) as u32;
        } else if matches!(ch, '.' | '!' | '?') {
            let rest = &after[idx + ch.len_utf8()..];
            if rest.starts_with(' ') || rest.starts_with('\t') {
                let ws_len = rest.len() - rest.trim_start_matches(|c| c == ' ' || c == '\t').len();
                return (idx + ch.len_utf8() + ws_len) as u32;
            }
        }
    }
    after.len() as u32
}

fn debounce_press_release(
    debounce_ms: u32,
    last_release: &mut std::collections::HashMap<u32, u32>,
    debounced: &mut Vec<u32>,
    code: u32,
    pressed: bool,
    time: u32,
) -> bool {
    if pressed {
        if debounce_ms > 0
            && last_release
                .get(&code)
                .is_some_and(|&t| time.wrapping_sub(t) < debounce_ms)
        {
            if !debounced.contains(&code) {
                debounced.push(code);
            }
            return true;
        }
        false
    } else {
        if let Some(pos) = debounced.iter().position(|&k| k == code) {
            debounced.remove(pos);
            if debounce_ms > 0 {
                last_release.insert(code, time);
            }
            return true;
        }
        if debounce_ms > 0 {
            last_release.insert(code, time);
        }
        false
    }
}

/// Suppresses a scroll-wheel quadrature bounce in the opposite direction within
/// `debounce_ms` of the last accepted tick on that axis.
fn debounce_wheel_axis(debounce_ms: u32, last: &mut (i8, u32), val: f64, time: u32) -> bool {
    if val == 0.0 {
        return false;
    }
    let dir: i8 = if val > 0.0 { 1 } else { -1 };
    if debounce_ms > 0 && last.0 != 0 && dir != last.0 && time.wrapping_sub(last.1) < debounce_ms {
        return true;
    }
    *last = (dir, time);
    false
}

#[cfg(test)]
mod tests {
    use super::{debounce_press_release, debounce_wheel_axis, sentence_delete_bytes, sentence_next_bytes};
    use std::collections::HashMap;

    #[test]
    fn key_debounce_drops_bounce_and_its_release() {
        let mut last_release = HashMap::new();
        let mut debounced = Vec::new();
        let key = 30;
        assert!(!debounce_press_release(15, &mut last_release, &mut debounced, key, true, 1000));
        assert!(!debounce_press_release(15, &mut last_release, &mut debounced, key, false, 1050));
        // Bounce 5 ms after release: both press and its matching release are dropped.
        assert!(debounce_press_release(15, &mut last_release, &mut debounced, key, true, 1055));
        assert!(debounce_press_release(15, &mut last_release, &mut debounced, key, false, 1060));
        // Different key within 15 ms is unaffected.
        assert!(!debounce_press_release(15, &mut last_release, &mut debounced, 31, true, 1062));
        // Same key after >= 15 ms from last release passes through.
        assert!(!debounce_press_release(15, &mut last_release, &mut debounced, key, true, 1075));
    }

    #[test]
    fn wheel_debounce_drops_quick_opposite_bounce() {
        let mut last = (0, 0);
        // Scrolling down (+15)
        assert!(!debounce_wheel_axis(40, &mut last, 15.0, 1000));
        // Same direction passes immediately
        assert!(!debounce_wheel_axis(40, &mut last, 15.0, 1010));
        // Quadrature bounce in opposite direction (-15) 12 ms later is dropped
        assert!(debounce_wheel_axis(40, &mut last, -15.0, 1022));
        // Intentional reversal after >= 40 ms passes
        assert!(!debounce_wheel_axis(40, &mut last, -15.0, 1050));
    }

    #[test]
    fn sentence_delete_boundaries() {
        assert_eq!(sentence_delete_bytes("", 0), 0);
        assert_eq!(sentence_delete_bytes("Only one sentence", 17), 17);
        assert_eq!(sentence_delete_bytes("First. Second sentence", 22), 15);
        assert_eq!(sentence_delete_bytes("First. Second sentence.", 23), 16);
        assert_eq!(sentence_delete_bytes("Line one\nSecond", 15), 6);
        assert_eq!(sentence_delete_bytes("Version 2.0 is out", 18), 18);
        assert_eq!(sentence_delete_bytes("Wait! Really? Yes", 17), 3);
    }

    #[test]
    fn sentence_next_boundaries() {
        assert_eq!(sentence_next_bytes("", 0), 0);
        assert_eq!(sentence_next_bytes("Only one sentence", 17), 0);
        assert_eq!(sentence_next_bytes("Only one sentence", 0), 17);
        assert_eq!(sentence_next_bytes("First. Second sentence", 0), 7);
        assert_eq!(sentence_next_bytes("First. Second sentence", 7), 15);
        assert_eq!(sentence_next_bytes("Line one\nSecond", 0), 9);
        assert_eq!(sentence_next_bytes("Line one\nSecond", 8), 1);
        assert_eq!(sentence_next_bytes("Version 2.0 is out", 0), 18);
        assert_eq!(sentence_next_bytes("Wait! Really? Yes", 0), 6);
    }
}
