//! Interactive move and resize. A tiled window picked up by the pointer
//! floats, as it's carried.

use smithay::input::pointer::{
    AxisFrame, ButtonEvent, Focus, GestureHoldBeginEvent, GestureHoldEndEvent, GesturePinchBeginEvent,
    GesturePinchEndEvent, GesturePinchUpdateEvent, GestureSwipeBeginEvent, GestureSwipeEndEvent,
    GestureSwipeUpdateEvent, GrabStartData, MotionEvent, PointerGrab, PointerInnerHandle, RelativeMotionEvent,
};
use smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::utils::{Logical, Point, Rectangle, Serial, Size};

use crate::layout::WinId;
use crate::state::State;
use crate::wm::rect_f;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Edges {
    pub top: bool,
    pub bottom: bool,
    pub left: bool,
    pub right: bool,
}

impl From<xdg_toplevel::ResizeEdge> for Edges {
    fn from(e: xdg_toplevel::ResizeEdge) -> Self {
        use xdg_toplevel::ResizeEdge as R;
        Edges {
            top: matches!(e, R::Top | R::TopLeft | R::TopRight),
            bottom: matches!(e, R::Bottom | R::BottomLeft | R::BottomRight),
            left: matches!(e, R::Left | R::TopLeft | R::BottomLeft),
            right: matches!(e, R::Right | R::TopRight | R::BottomRight),
        }
    }
}

pub struct MoveGrab {
    pub start: GrabStartData<State>,
    pub id: WinId,
    pub initial: Point<i32, Logical>,
}

pub struct ResizeGrab {
    pub start: GrabStartData<State>,
    pub id: WinId,
    pub edges: Edges,
    pub initial: Rectangle<i32, Logical>,
    pub last: Size<i32, Logical>,
}

impl State {
    pub fn begin_move(&mut self, id: WinId, start: GrabStartData<State>, serial: Serial) {
        if self.wm.get(id).is_some_and(|w| w.fullscreen) {
            return;
        }
        // A tiled (or maximized) window keeps its slot: only the tile drag
        // moves it, never a client's move request that it declined.
        if self.wm.get(id).is_some_and(|w| !w.floating || w.maximized) {
            return;
        }
        let Some(w) = self.wm.get_mut(id) else { return };
        w.grabbed = true;
        let initial = w.float_geo.map(|g| g.loc).unwrap_or(w.target.loc);
        self.wm.focus_window(Some(id));
        self.focus_changed_by_wm();
        let grab = MoveGrab { start, id, initial };
        let pointer = self.pointer.clone();
        pointer.set_grab(self, grab, serial, Focus::Clear);
    }

    pub fn begin_resize(&mut self, id: WinId, start: GrabStartData<State>, serial: Serial, edges: Edges) {
        // A tiled window's size is its tile's: a grab on its edge (a CSD
        // app's border) doesn't lift it out of the layout.
        if self.wm.get(id).is_some_and(|w| w.fullscreen || w.maximized || !w.floating) {
            return;
        }
        let Some(w) = self.wm.get_mut(id) else { return };
        w.grabbed = true;
        let initial = w.float_geo.unwrap_or(w.target);
        let tl = w.toplevel().clone();
        tl.with_pending_state(|s| s.states.set(xdg_toplevel::State::Resizing));
        tl.send_pending_configure();
        let grab = ResizeGrab { start, id, edges, initial, last: initial.size };
        let pointer = self.pointer.clone();
        pointer.set_grab(self, grab, serial, Focus::Clear);
    }
}

macro_rules! forward_gestures {
    () => {
        fn relative_motion(
            &mut self,
            data: &mut State,
            handle: &mut PointerInnerHandle<'_, State>,
            focus: Option<(WlSurface, Point<f64, Logical>)>,
            event: &RelativeMotionEvent,
        ) {
            handle.relative_motion(data, focus, event);
        }
        fn axis(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, details: AxisFrame) {
            handle.axis(data, details)
        }
        fn frame(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>) {
            handle.frame(data);
        }
        fn gesture_swipe_begin(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GestureSwipeBeginEvent) {
            handle.gesture_swipe_begin(data, event)
        }
        fn gesture_swipe_update(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GestureSwipeUpdateEvent) {
            handle.gesture_swipe_update(data, event)
        }
        fn gesture_swipe_end(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GestureSwipeEndEvent) {
            handle.gesture_swipe_end(data, event)
        }
        fn gesture_pinch_begin(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GesturePinchBeginEvent) {
            handle.gesture_pinch_begin(data, event)
        }
        fn gesture_pinch_update(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GesturePinchUpdateEvent) {
            handle.gesture_pinch_update(data, event)
        }
        fn gesture_pinch_end(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GesturePinchEndEvent) {
            handle.gesture_pinch_end(data, event)
        }
        fn gesture_hold_begin(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GestureHoldBeginEvent) {
            handle.gesture_hold_begin(data, event)
        }
        fn gesture_hold_end(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &GestureHoldEndEvent) {
            handle.gesture_hold_end(data, event)
        }
        fn start_data(&self) -> &GrabStartData<State> {
            &self.start
        }
    };
}

impl PointerGrab<State> for MoveGrab {
    fn motion(
        &mut self,
        data: &mut State,
        handle: &mut PointerInnerHandle<'_, State>,
        _focus: Option<(WlSurface, Point<f64, Logical>)>,
        event: &MotionEvent,
    ) {
        handle.motion(data, None, event);
        let delta = event.location - self.start.location;
        let loc = (self.initial.to_f64() + delta).to_i32_round();
        if let Some(w) = data.wm.get_mut(self.id) {
            if let Some(g) = w.float_geo.as_mut() {
                g.loc = loc;
                w.target.loc = loc;
                w.rect.reset(rect_f(w.target));
            }
        }
        data.needs_redraw = true;
    }

    fn button(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &ButtonEvent) {
        handle.button(data, event);
        if handle.current_pressed().is_empty() {
            handle.unset_grab(self, data, event.serial, event.time, true);
        }
    }

    forward_gestures!();

    fn unset(&mut self, data: &mut State) {
        if let Some(w) = data.wm.get_mut(self.id) {
            w.grabbed = false;
        }
    }
}

/// The interface layer carrying something with the pointer (a window's
/// card in a tile drag): clients get no pointer events meanwhile, the
/// plugin sees the motion (pointer()) and buttons (button()), and hears
/// the end (grab_end()).
pub struct PluginGrab {
    pub start: GrabStartData<State>,
    released: bool,
}

impl PluginGrab {
    pub fn new(start: GrabStartData<State>) -> PluginGrab {
        PluginGrab { start, released: false }
    }
}

impl PointerGrab<State> for PluginGrab {
    fn motion(
        &mut self,
        data: &mut State,
        handle: &mut PointerInnerHandle<'_, State>,
        _focus: Option<(WlSurface, Point<f64, Logical>)>,
        event: &MotionEvent,
    ) {
        handle.motion(data, None, event);
    }

    fn button(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &ButtonEvent) {
        handle.button(data, event);
        if handle.current_pressed().is_empty() {
            self.released = true;
            handle.unset_grab(self, data, event.serial, event.time, true);
        }
    }

    forward_gestures!();

    fn unset(&mut self, data: &mut State) {
        data.plugin_grab_end(!self.released);
    }
}

impl State {
    /// The plugin took a window's move: its grab replaces the core's.
    pub fn begin_plugin_grab(&mut self, start: GrabStartData<State>, serial: Serial) {
        let pointer = self.pointer.clone();
        pointer.set_grab(self, PluginGrab::new(start), serial, Focus::Clear);
        self.plugin.grabbed = true;  // (after: the one before it has ended)
    }

    pub fn end_plugin_grab(&mut self) {
        let pointer = self.pointer.clone();
        if pointer.is_grabbed() {
            let serial = smithay::utils::SERIAL_COUNTER.next_serial();
            let time = self.clock.now().as_millis() as u32;
            pointer.unset_grab(self, serial, time);
        }
    }
}

impl PointerGrab<State> for ResizeGrab {
    fn motion(
        &mut self,
        data: &mut State,
        handle: &mut PointerInnerHandle<'_, State>,
        _focus: Option<(WlSurface, Point<f64, Logical>)>,
        event: &MotionEvent,
    ) {
        handle.motion(data, None, event);
        let d = event.location - self.start.location;
        let (mut w, mut h) = (self.initial.size.w as f64, self.initial.size.h as f64);
        let (mut x, mut y) = (self.initial.loc.x as f64, self.initial.loc.y as f64);
        if self.edges.left {
            w -= d.x;
        }
        if self.edges.right {
            w += d.x;
        }
        if self.edges.top {
            h -= d.y;
        }
        if self.edges.bottom {
            h += d.y;
        }
        let (min_w, min_h) = (120.0, 80.0);
        w = w.max(min_w);
        h = h.max(min_h);
        if self.edges.left {
            x = self.initial.loc.x as f64 + self.initial.size.w as f64 - w;
        }
        if self.edges.top {
            y = self.initial.loc.y as f64 + self.initial.size.h as f64 - h;
        }
        let size = Size::from((w.round() as i32, h.round() as i32));
        self.last = size;
        if let Some(win) = data.wm.get_mut(self.id) {
            if let Some(g) = win.float_geo.as_mut() {
                // Position follows the edge being dragged; the size arrives
                // with the client's commit.
                g.loc = Point::from((x.round() as i32, y.round() as i32));
                win.target.loc = g.loc;
                win.rect.reset(rect_f(win.target));
            }
            let tl = win.toplevel().clone();
            tl.with_pending_state(|s| s.size = Some(size));
            tl.send_pending_configure();
        }
        data.needs_redraw = true;
    }

    fn button(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &ButtonEvent) {
        handle.button(data, event);
        if handle.current_pressed().is_empty() {
            handle.unset_grab(self, data, event.serial, event.time, true);
        }
    }

    forward_gestures!();

    fn unset(&mut self, data: &mut State) {
        if let Some(w) = data.wm.get_mut(self.id) {
            w.grabbed = false;
            let tl = w.toplevel().clone();
            tl.with_pending_state(|s| s.states.unset(xdg_toplevel::State::Resizing));
            tl.send_pending_configure();
        }
    }
}
