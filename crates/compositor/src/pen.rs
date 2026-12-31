//! Pens: a stylus on the screen (USI, Wacom, MPP: whatever the kernel and libinput know), a drawing tablet beside it.
//!
//! An app that knows pens (tablet-v2: GTK, Qt, Krita, Xwayland) gets the pen as it is, with its pressure and tilt. For
//! everybody else, and for what the interface draws, it is a mouse: it hovers, and its tip is the left button.
//! What its buttons and its eraser do is the person's (input.conf pen_button, pen_button2, pen_eraser; ms_pen_action):
//! a button may even be the eraser, for a pen whose own the system doesn't tell of. Held while the tip taps, or clicked
//! by itself, a button that is a right click clicks once.
//! On the lock its tip is a finger.
//! While a pen is near no finger counts: that is the hand it is held with.

use smithay::backend::input::{
    AbsolutePositionEvent, ButtonState, Event, InputBackend, InputEvent, ProximityState, TabletToolButtonEvent, TabletToolCapabilities, TabletToolDescriptor,
    TabletToolEvent, TabletToolProximityEvent, TabletToolTipEvent, TabletToolTipState, TabletToolType,
};
use smithay::input::pointer::{CursorImageStatus, GrabStartData};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::Resource;
use smithay::utils::{Logical, Point, Serial, SERIAL_COUNTER};
use smithay::wayland::tablet_manager::{TabletDescriptor, TabletHandle, TabletSeatTrait, TabletToolHandle};

use crate::state::State;
use crate::touch::{Do, Finger};

type At = Point<f64, Logical>;

const LEFT: u32 = 0x110;
const RIGHT: u32 = 0x111;
const MIDDLE: u32 = 0x112;
/// A pen's buttons (linux/input-event-codes.h). GTK and Qt take the first for the middle button, the second for the right.
const STYLUS: u32 = 0x14b;
const STYLUS2: u32 = 0x14c;

/// ms_pen_action.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Act {
    /// The app is told of the button as it is.
    App,
    Right,
    Middle,
    Eraser,
    /// As the tip.
    Tip,
    Nothing,
}

impl Act {
    pub fn from(n: u32) -> Act {
        match n {
            1 => Act::Right,
            2 => Act::Middle,
            3 => Act::Eraser,
            4 => Act::Tip,
            5 => Act::Nothing,
            _ => Act::App,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct PenConfig {
    pub button: Act,
    pub button2: Act,
    pub eraser: Act,
    /// -1 (firm: press harder for the same) to 1 (soft).
    pub pressure: f32,
}

impl Default for PenConfig {
    fn default() -> Self {
        PenConfig { button: Act::Right, button2: Act::Middle, eraser: Act::Eraser, pressure: 0.0 }
    }
}

impl PenConfig {
    fn of(&self, button: u32) -> Act {
        match button {
            STYLUS => self.button,
            STYLUS2 => self.button2,
            _ => Act::App,
        }
    }

    /// What an app is told for how hard it is pressed (0 to 1).
    fn pressed(&self, p: f64) -> f64 {
        p.clamp(0.0, 1.0).powf(2f64.powf(-self.pressure as f64))
    }

    /// Whether the pen is an eraser now: `turned`: its other end is on the screen.
    fn erases(&self, turned: bool, held: Option<Act>) -> bool {
        held == Some(Act::Eraser) || turned && self.eraser == Act::Eraser
    }

    /// The mouse button its tip is; None: it does nothing.
    fn tip(&self, turned: bool, held: Option<Act>) -> Option<u32> {
        match held.filter(|h| *h != Act::App && *h != Act::Nothing).unwrap_or(if turned { self.eraser } else { Act::Tip }) {
            Act::Right => Some(RIGHT),
            Act::Middle => Some(MIDDLE),
            Act::Nothing => None,
            _ => Some(LEFT),
        }
    }
}

/// The button an app that knows pens is told of.
fn told(code: u32, act: Act) -> Option<u32> {
    match act {
        Act::App => Some(code),
        Act::Right => Some(STYLUS2),
        Act::Middle => Some(STYLUS),
        _ => None,
    }
}

#[derive(Clone, Copy, Default, PartialEq, Debug)]
pub struct Axes {
    pub pressure: Option<f64>,
    pub distance: Option<f64>,
    pub tilt: Option<(f64, f64)>,
    pub rotation: Option<f64>,
    pub slider: Option<f64>,
    pub wheel: Option<(f64, i32)>,
}

impl Axes {
    /// `new` over what it was.
    fn with(self, new: Axes) -> Axes {
        Axes {
            pressure: new.pressure.or(self.pressure),
            distance: new.distance.or(self.distance),
            tilt: new.tilt.or(self.tilt),
            rotation: new.rotation.or(self.rotation),
            slider: new.slider.or(self.slider),
            wheel: None,
        }
    }
}

struct Near {
    axes: Axes,
    /// The surface that has it.
    on: Option<WlSurface>,
    real: TabletToolDescriptor,
    tablet: TabletHandle,
    at: At,
    tool: TabletToolHandle,
    erases: bool,
    /// The app under it knows pens and has it.
    app: bool,
    tip: bool,
    /// While something of it is down, the surface it went down on.
    grab: Option<(WlSurface, At)>,
    held: Option<(u32, Act)>,
    /// The tip came down while the button was held: the click was that.
    used: bool,
    /// The mouse button the tip holds down.
    press: Option<u32>,
    /// A button told to the app for the tip (an eraser that is a right click).
    stood: Option<u32>,
    /// The tip is a finger (the lock).
    finger: bool,
    serial: Option<Serial>,
}

#[derive(Default)]
pub struct Pen {
    near: Option<Near>,
}

impl Pen {
    pub fn is_near(&self) -> bool {
        self.near.is_some()
    }
    pub fn has_app(&self) -> bool {
        self.near.as_ref().is_some_and(|n| n.app)
    }
}

impl State {
    pub fn on_pen<B: InputBackend>(&mut self, event: InputEvent<B>) {
        fn axes<B: InputBackend>(e: &impl TabletToolEvent<B>, all: bool) -> Axes {
            Axes {
                pressure: (all || e.pressure_has_changed()).then(|| e.pressure()),
                distance: (all || e.distance_has_changed()).then(|| e.distance()),
                tilt: (all || e.tilt_has_changed()).then(|| e.tilt()),
                rotation: (all || e.rotation_has_changed()).then(|| e.rotation()),
                slider: (all || e.slider_has_changed()).then(|| e.slider_position()),
                wheel: e.wheel_has_changed().then(|| (e.wheel_delta(), e.wheel_delta_discrete())),
            }
        }
        fn at<B: InputBackend>(s: &mut State, e: &(impl TabletToolEvent<B> + AbsolutePositionEvent<B> + Event<B>), all: bool) -> bool {
            let Some(p) = s.touch_at::<B>(e) else { return false };
            let tablet = TabletDescriptor::from(&e.device());
            s.pen_moved(e.tool(), &tablet, p, axes::<B>(e, all));
            true
        }
        match event {
            InputEvent::TabletToolProximity { event } => match event.state() {
                ProximityState::In => {
                    self.pen_gone();
                    at::<B>(self, &event, true);
                }
                ProximityState::Out => self.pen_gone(),
            },
            InputEvent::TabletToolAxis { event } => {
                at::<B>(self, &event, false);
            }
            InputEvent::TabletToolTip { event } => {
                if at::<B>(self, &event, false) {
                    self.pen_tip(event.tip_state() == TabletToolTipState::Down);
                }
            }
            InputEvent::TabletToolButton { event } => {
                if at::<B>(self, &event, false) {
                    self.pen_button(event.button(), event.button_state() == ButtonState::Pressed);
                }
            }
            _ => {}
        }
    }

    /// The tool the apps see: this pen, or the eraser it is now.
    fn pen_tool(&mut self, real: &TabletToolDescriptor, erases: bool) -> TabletToolHandle {
        let mut desc = real.clone();
        if erases {
            desc.tool_type = TabletToolType::Eraser;
        } else if desc.tool_type == TabletToolType::Eraser {
            desc.tool_type = TabletToolType::Pen;
        }
        let dh = self.display_handle.clone();
        self.seat.tablet_seat().add_tool::<State>(self, &dh, &desc)
    }

    pub fn pen_moved(&mut self, real: TabletToolDescriptor, tablet: &TabletDescriptor, at: At, axes: Axes) {
        let turned = real.tool_type == TabletToolType::Eraser;
        if self.pen.near.is_none() {
            // The hand comes with it.
            self.touch_cancel();
            self.touch_shows(true);
            let dh = self.display_handle.clone();
            let tablet = self.seat.tablet_seat().add_tablet::<State>(&dh, tablet);
            let erases = self.input_cfg.pen.erases(turned, None);
            let tool = self.pen_tool(&real, erases);
            self.pen.near = Some(Near {
                axes: Axes::default(),
                on: None,
                real,
                tablet,
                at,
                tool,
                erases,
                app: false,
                tip: false,
                grab: None,
                held: None,
                used: false,
                press: None,
                stood: None,
                finger: false,
                serial: None,
            });
        }
        let Some(n) = self.pen.near.as_mut() else { return };
        n.at = at;
        n.axes = n.axes.with(axes);
        if n.finger {
            self.touch_as_pen(Finger::Moved(at));
            return;
        }
        if n.press.is_some() {
            self.touch_motion(at, true);  // a mouse with its button down
            return;
        }
        // Another tool now?
        let erases = self.input_cfg.pen.erases(turned, n.held.map(|h| h.1));
        if erases != n.erases && !n.tip {
            let real = n.real.clone();
            let time = self.time_ms();
            let tool = self.pen_tool(&real, erases);
            let Some(n) = self.pen.near.as_mut() else { return };
            std::mem::replace(&mut n.tool, tool).proximity_out(time);
            n.erases = erases;
            n.on = None;
        }
        let Some(n) = self.pen.near.as_ref() else { return };
        let (tool, tablet, grab, had) = (n.tool.clone(), n.tablet.clone(), n.grab.clone(), n.app);
        let under = grab.or_else(|| self.surface_under(at));
        let knows = !self.wm.locked && under.as_ref().and_then(|(s, _)| s.client()).is_some_and(|c| tool.known_to(&c));
        if had != knows {
            // Its own look comes from the app next; till then an arrow.
            self.cursor_status = CursorImageStatus::default_named();
            self.cursor_moved = true;
        }
        let (serial, time) = (SERIAL_COUNTER.next_serial(), self.time_ms());
        let mut axes = axes;
        if let Some(n) = self.pen.near.as_mut() {
            n.app = knows;
            let on = under.as_ref().map(|u| u.0.clone()).filter(|_| knows);
            if on != n.on {
                // One it comes to is told all, not only what changed.
                axes = n.axes;
                n.on = on;
                if knows {
                    tool.motion(at, under.clone(), &tablet, serial, time);
                }
            }
        }
        if !knows {
            if had {
                tool.proximity_out(time);
            }
            self.touch_motion(at, true);
            return;
        }
        self.touch_motion(at, false);  // (the arrow, the bar's edges and the interface go along; no app has a pointer)
        let feel = self.input_cfg.pen;
        // (Said with the motion, all in one frame.)
        if let Some(p) = axes.pressure {
            tool.pressure(feel.pressed(p));
        }
        if let Some(d) = axes.distance {
            tool.distance(d);
        }
        if let Some(t) = axes.tilt {
            tool.tilt(t);
        }
        if let Some(r) = axes.rotation {
            tool.rotation(r);
        }
        if let Some(s) = axes.slider {
            tool.slider_position(s);
        }
        if let Some((deg, clicks)) = axes.wheel {
            tool.wheel(deg, clicks);
        }
        tool.motion(at, under, &tablet, serial, time);
    }

    pub fn pen_tip(&mut self, down: bool) {
        let feel = self.input_cfg.pen;
        let (serial, time) = (SERIAL_COUNTER.next_serial(), self.time_ms());
        let Some(n) = self.pen.near.as_mut() else { return };
        if n.tip == down {
            return;
        }
        n.tip = down;
        let (tool, at, app, real) = (n.tool.clone(), n.at, n.app, n.real.clone());
        let turned = n.real.tool_type == TabletToolType::Eraser;
        if down {
            n.used = true;
            self.field_press(at, crate::text_field::By::Finger);
            let Some(n) = self.pen.near.as_mut() else { return };
            if !app && self.touch_as_pen(Finger::Down(at)) {
                if let Some(n) = self.pen.near.as_mut() {
                    n.finger = true;
                }
                return;
            }
            let Some(n) = self.pen.near.as_mut() else { return };
            if !app {
                if let Some(code) = feel.tip(turned, n.held.map(|h| h.1)) {
                    n.press = Some(code);
                    self.touch_do(vec![Do::Button(code, true)]);
                }
                return;
            }
            let under = self.surface_under(at);
            self.touch_press(at, under.as_ref().map(|u| &u.0));
            let Some(n) = self.pen.near.as_mut() else { return };
            n.grab = under;
            n.serial = Some(serial);
            // The other end as a mouse button: that button, held for as long.
            let stands = if turned { told(0, feel.eraser).filter(|c| *c != 0) } else { None };
            n.stood = stands;
            match stands {
                Some(code) => tool.button(code, ButtonState::Pressed, serial, time),
                None if turned && feel.eraser == Act::Nothing => {}
                None => tool.tip_down(serial, time),
            }
            return;
        }
        if std::mem::take(&mut n.finger) {
            self.touch_as_pen(Finger::Up);
            self.field_lifted();
            return;
        }
        let (press, stood) = (n.press.take(), n.stood.take());
        n.grab = None;
        self.field_lifted();
        if let Some(code) = press {
            self.touch_do(vec![Do::Button(code, false)]);
        }
        if app {
            match stood {
                Some(code) => tool.button(code, ButtonState::Released, serial, time),
                None => tool.tip_up(time),
            }
            self.pen_again(real, at);  // over another window by now, perhaps
        }
    }

    pub fn pen_button(&mut self, code: u32, down: bool) {
        let act = self.input_cfg.pen.of(code);
        let (serial, time) = (SERIAL_COUNTER.next_serial(), self.time_ms());
        let Some(n) = self.pen.near.as_mut() else { return };
        let (real, at) = (n.real.clone(), n.at);
        if down {
            (n.held, n.used) = (Some((code, act)), n.tip);
            if n.app {
                n.serial = Some(serial);
                if let Some(c) = told(code, act) {
                    n.tool.button(c, ButtonState::Pressed, serial, time);
                }
            }
        } else {
            let Some((_, act)) = n.held.take_if(|h| h.0 == code) else { return };
            if n.app {
                if let Some(c) = told(code, act) {
                    n.tool.button(c, ButtonState::Released, serial, time);
                }
            } else if !n.used {
                let click = match act {
                    Act::Right => Some(RIGHT),
                    Act::Middle => Some(MIDDLE),
                    Act::App => Some(if code == STYLUS { RIGHT } else { MIDDLE }),
                    _ => None,
                };
                if let Some(b) = click {
                    self.touch_do(vec![Do::Button(b, true), Do::Button(b, false)]);
                }
            }
        }
        if act == Act::Eraser {
            self.pen_again(real, at);
        }
    }

    /// Where it is, once more: it has become another tool.
    fn pen_again(&mut self, real: TabletToolDescriptor, at: At) {
        let none = TabletDescriptor { name: String::new(), usb_id: None, syspath: None };  // (it is near: not looked at)
        self.pen_moved(real, &none, at, Axes::default());
    }

    /// Out of reach; also when nothing may stay held (the lock, another desk).
    pub fn pen_gone(&mut self) {
        if self.pen.near.is_none() {
            return;
        }
        self.pen_tip(false);
        let Some(n) = self.pen.near.take() else { return };
        if n.finger {
            self.touch_as_pen(Finger::Up);
        }
        let time = self.time_ms();
        if let (true, Some(c)) = (n.app, n.held.and_then(|h| told(h.0, h.1))) {
            n.tool.button(c, ButtonState::Released, SERIAL_COUNTER.next_serial(), time);
        }
        n.tool.proximity_out(time);
        self.cursor_status = CursorImageStatus::default_named();
        self.touch_shows(false);
        self.touch_leave();
    }

    /// `msg pen`.
    pub fn test_pen(&mut self, what: &str, at: At, pressure: f64, eraser: bool, code: u32) {
        self.input_activity();
        if what == "gone" {
            return self.pen_gone();
        }
        let real = TabletToolDescriptor {
            tool_type: if eraser { TabletToolType::Eraser } else { TabletToolType::Pen },
            hardware_serial: 7,
            hardware_id_wacom: 0,
            capabilities: TabletToolCapabilities::PRESSURE | TabletToolCapabilities::TILT,
        };
        if self.pen.near.as_ref().is_some_and(|n| n.real != real) {
            self.pen_gone();
        }
        let tablet = TabletDescriptor { name: "a pen for tests".into(), usb_id: None, syspath: None };
        self.pen_moved(real, &tablet, at, Axes { pressure: Some(pressure), tilt: Some((20.0, -10.0)), ..Default::default() });
        match what {
            "down" | "up" => self.pen_tip(what == "down"),
            "press" | "release" => self.pen_button(code, what == "press"),
            _ => {}
        }
    }

    /// xdg_toplevel.move and the like by a pen: as touch_takes.
    pub fn pen_takes(&mut self, serial: Serial) -> Option<GrabStartData<State>> {
        let n = self.pen.near.as_mut().filter(|n| n.app && n.tip && n.serial == Some(serial))?;
        n.app = false;
        n.grab = None;
        n.press = Some(LEFT);
        let (tool, location) = (n.tool.clone(), n.at);
        tool.proximity_out(self.time_ms());
        self.touch_motion(location, false);
        self.plugin_button(LEFT, true);
        Some(GrabStartData { focus: None, button: LEFT, location })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn buttons_and_the_eraser_do_what_was_chosen() {
        let c = PenConfig::default();
        assert_eq!((c.of(STYLUS), c.of(STYLUS2), c.of(0x149)), (Act::Right, Act::Middle, Act::App));
        assert_eq!(c.tip(false, None), Some(LEFT));
        assert_eq!(c.tip(false, Some(Act::Right)), Some(RIGHT), "held and tapped");
        assert_eq!(c.tip(false, Some(Act::App)), Some(LEFT));
        assert!(c.erases(true, None) && !c.erases(false, None));
        assert!(c.erases(false, Some(Act::Eraser)), "a button that is the eraser");
        assert_eq!(c.tip(true, None), Some(LEFT), "who knows no erasers gets a click");
        let c = PenConfig { eraser: Act::Right, ..c };
        assert_eq!((c.erases(true, None), c.tip(true, None)), (false, Some(RIGHT)));
        assert_eq!(PenConfig { eraser: Act::Nothing, ..c }.tip(true, None), None);
        assert_eq!((told(STYLUS, Act::Right), told(STYLUS2, Act::App), told(STYLUS, Act::Eraser)), (Some(STYLUS2), Some(STYLUS2), None));
    }

    #[test]
    fn soft_and_firm() {
        let feel = |pressure| PenConfig { pressure, ..Default::default() };
        assert_eq!(feel(0.0).pressed(0.3), 0.3);
        assert!(feel(1.0).pressed(0.3) > 0.5 && feel(-1.0).pressed(0.3) < 0.1);
        for f in [-1.0, 0.0, 1.0] {
            assert_eq!((feel(f).pressed(0.0), feel(f).pressed(1.0)), (0.0, 1.0));
        }
    }
}
