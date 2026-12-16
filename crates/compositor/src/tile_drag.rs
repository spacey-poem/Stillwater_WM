//! Rearranging the tiling by dragging a tiled window by its titlebar (or
//! Mod+drag), as the original's TileDrag (tile_drag.hpp):
//!
//! Picked up, the window turns into its symbolic — its app icon on a
//! rounded glass card — by the reverse of a reveal: the box closes in
//! around the window's picture until only the card is left, under the
//! pointer. The window stays hidden until the drop; its tile stays in the
//! tree the whole time (held, shown by an outline), so nothing else moves.
//! What a drop would do is shown as outlines of every tile it would change,
//! each growing out of its window's tile into the one the drop gives it:
//!   - over another tiled window: the two trade tiles;
//!   - zoomed out (held at the top or bottom edge of the screen for a
//!     moment), over another workspace: outlines show that workspace as the
//!     drop would leave it, and the drop puts the window there;
//!   - over the dock: the drop minimizes it there and then;
//!   - anywhere else (and Escape) puts it back.
//!
//! Dropped, the card flies to the window's tile, and the moment it's inside
//! the tile the box grows out of the card into the window, which takes over.
//!
//! In the overview, a window pressed and moved is picked up the same way;
//! a press that doesn't travel is a click (go to it).

use stillwater_common::motion::{self, Curve, RectSpring, Spring};
use smithay::backend::renderer::gles::GlesTexture;
use smithay::input::pointer::{
    AxisFrame, ButtonEvent, Focus, GestureHoldBeginEvent, GestureHoldEndEvent, GesturePinchBeginEvent,
    GesturePinchEndEvent, GesturePinchUpdateEvent, GestureSwipeBeginEvent, GestureSwipeEndEvent,
    GestureSwipeUpdateEvent, GrabStartData, MotionEvent, PointerGrab, PointerInnerHandle, RelativeMotionEvent,
};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::utils::{Logical, Point, Serial};

use crate::layout::WinId;
use crate::state::State;
use crate::wm::{lerp_rect, rect_f, Wm};

/// The pointer has to travel this far before the window is picked up.
const BEGIN_THRESHOLD_PX: f64 = 6.0;
/// The top/bottom edge band that zooms out, and how long to hold there.
const EDGE_PX: f64 = 3.0;
const EDGE_DWELL_SEC: f32 = 0.45;
/// Window::kSplashCardPx: the card's size, and its icon's.
pub const CARD_PX: f32 = 128.0;
pub const CARD_ICON_PX: f32 = 64.0;
pub const CARD_RADIUS: f32 = 28.0;
/// The card follows the pointer on a stiff spring.
const FOLLOW_STIFFNESS: f32 = 700.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Phase {
    Armed,
    Dragging,
    Landing,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Target {
    None,
    Swap(WinId),
    Workspace(usize),
    Minimize,
}

/// A rounded outline at a tile the drop would give `key`: in workspace
/// `ws`'s own space, so it rides the camera and the zoom.
pub struct Phantom {
    pub key: WinId,
    pub ws: usize,
    pub rect: RectSpring,
    pub alpha: Spring,
    pub held: bool,
}

pub struct TileDrag {
    pub phase: Phase,
    pub win: WinId,
    pub ws: usize,
    pub app_id: String,
    press: (f64, f64),
    pub pointer: (f64, f64),
    pub picture: Option<(GlesTexture, u64)>,
    /// The picture's logical size.
    pub picture_size: (f32, f32),
    /// Where the window was drawn when picked up (screen, logical).
    pub from: [f32; 4],
    /// The card's own box (screen), following the pointer.
    pub card: RectSpring,
    /// 0 at the window's end of the box, 1 at the card's.
    pub morph: Spring,
    pub target: Target,
    pub phantoms: Vec<Phantom>,
    edge_dwell: f32,
    zoomed: bool,
    from_overview: bool,
    /// Landing: growing back into the window yet.
    pub expanding: bool,
    pub radius: f32,
}

impl TileDrag {
    /// The box drawn this frame (screen) and how far it is toward the card.
    pub fn box_rect(&self, wm: &Wm) -> ([f32; 4], f32) {
        let m = self.morph.value.clamp(0.0, 1.0);
        let end = match self.phase {
            Phase::Landing => self.landing_rect(wm),
            _ => self.from,
        };
        (lerp_rect(end, self.card.value(), m), m)
    }

    /// Where the window lands: its tile, as drawn now.
    pub fn landing_rect(&self, wm: &Wm) -> [f32; 4] {
        wm.get(self.win).map(|w| wm.to_screen(w.ws, rect_f(w.target))).unwrap_or(self.from)
    }

    /// Whether the window itself is hidden behind the card.
    pub fn hides(&self, id: WinId) -> bool {
        self.win == id && self.phase != Phase::Armed
    }

    fn card_at(&self, x: f64, y: f64) -> [f32; 4] {
        [x as f32 - CARD_PX / 2.0, y as f32 - CARD_PX / 2.0, CARD_PX, CARD_PX]
    }

    /// Steps the springs; true while anything moves.
    pub fn tick(&mut self, dt: f32, wm: &Wm) -> bool {
        let style = wm.style;
        let anim = wm.effects.animations;
        if self.phase == Phase::Landing && !self.expanding {
            let land = self.landing_rect(wm);
            let c = [land[0] + land[2] / 2.0, land[1] + land[3] / 2.0];
            self.card.set_target([c[0] - CARD_PX / 2.0, c[1] - CARD_PX / 2.0, CARD_PX, CARD_PX]);
            // Inside the tile: the reveal plays from right there.
            let v = self.card.value();
            let inside = v[0] >= land[0] - 1.0
                && v[1] >= land[1] - 1.0
                && v[0] + v[2] <= land[0] + land[2] + 1.0
                && v[1] + v[3] <= land[1] + land[3] + 1.0;
            if inside || land[2] < CARD_PX || land[3] < CARD_PX {
                self.expanding = true;
                self.morph.target = 0.0;
            }
        }
        for s in [&mut self.card.x, &mut self.card.y] {
            if anim {
                s.update_raw(dt, FOLLOW_STIFFNESS, 0.25, 1.0);
            } else {
                s.reset(s.target);
            }
        }
        self.card.w.reset(CARD_PX);
        self.card.h.reset(CARD_PX);
        if anim {
            self.morph.update(dt, motion::spec(Curve::Hero, style), 0.002);
        } else {
            self.morph.reset(self.morph.target);
        }
        for p in &mut self.phantoms {
            if anim {
                p.rect.update(dt, motion::spec(Curve::WindowResize, style));
                p.alpha.update(dt, motion::firm(Curve::Fade, style), 0.004);
            } else {
                p.rect.reset(p.rect.target());
                p.alpha.reset(p.alpha.target);
            }
        }
        self.phantoms.retain(|p| p.alpha.target > 0.0 || p.alpha.value > 0.004);
        true
    }

    /// The tiles workspace `ws` would have (ws-relative) if the drop went
    /// to `target`: as they stand, after a trade, with the window put in or
    /// taken out.
    fn local_tiles(&self, wm: &Wm, ws: usize, target: Target) -> Vec<(WinId, [f32; 4])> {
        let mut tiles = wm.tiles[ws].clone();
        match target {
            Target::Swap(o) if ws == self.ws => tiles.swap(self.win, o),
            Target::Workspace(t) if t == ws => tiles.insert(self.win, None),
            Target::Workspace(_) if ws == self.ws => tiles.remove(self.win),
            _ => {}
        }
        tiles.layout(wm.tile_area_pub(), wm.gaps).into_iter().map(|(id, r)| (id, rect_f(r))).collect()
    }

    /// Sets the outlines the target wants; new ones grow out of their
    /// window's tile as it stands.
    fn set_phantoms(&mut self, wm: &Wm) {
        let target = self.target;
        let mut want: Vec<(WinId, usize, [f32; 4], bool)> = Vec::new();
        let own_now = self.local_tiles(wm, self.ws, Target::None);
        match target {
            Target::Swap(_) => {
                for (id, r) in self.local_tiles(wm, self.ws, target) {
                    let before = own_now.iter().find(|(i, _)| *i == id).map(|(_, r)| *r);
                    if before != Some(r) || id == self.win {
                        want.push((id, self.ws, r, id == self.win));
                    }
                }
            }
            Target::Workspace(ws) => {
                for (id, r) in self.local_tiles(wm, ws, target) {
                    want.push((id, ws, r, id == self.win));
                }
                // And what the window leaves behind: its neighbours taking
                // up the room.
                for (id, r) in self.local_tiles(wm, self.ws, target) {
                    let before = own_now.iter().find(|(i, _)| *i == id).map(|(_, r)| *r);
                    if before != Some(r) {
                        want.push((id, self.ws, r, false));
                    }
                }
            }
            Target::None | Target::Minimize => {
                if let Some((_, r)) = own_now.iter().find(|(i, _)| *i == self.win) {
                    want.push((self.win, self.ws, *r, true));
                }
            }
        }
        for p in &mut self.phantoms {
            if !want.iter().any(|(id, ws, _, _)| *id == p.key && *ws == p.ws) {
                p.alpha.target = 0.0;
            }
        }
        for (id, ws, r, held) in want {
            if let Some(p) = self.phantoms.iter_mut().find(|p| p.key == id && p.ws == ws) {
                p.rect.set_target(r);
                p.alpha.target = 1.0;
                p.held = held;
            } else {
                let start = if ws == self.ws { own_now.iter().find(|(i, _)| *i == id).map(|(_, r)| *r) } else { None }
                    .or_else(|| wm.get(id).filter(|w| w.ws == ws).map(|w| rect_f(w.target)))
                    .unwrap_or(r);
                let mut rect = RectSpring::new(start);
                rect.set_target(r);
                let mut alpha = Spring::new(0.0);
                alpha.target = 1.0;
                self.phantoms.push(Phantom { key: id, ws, rect, alpha, held });
            }
        }
    }
}

impl Wm {
    pub fn tile_area_pub(&self) -> smithay::utils::Rectangle<i32, Logical> {
        let g = self.gaps;
        let u = self.usable;
        smithay::utils::Rectangle::new(
            (u.loc.x + g, u.loc.y + g).into(),
            ((u.size.w - 2 * g).max(1), (u.size.h - 2 * g).max(1)).into(),
        )
    }

    pub fn drag_hides(&self, id: WinId) -> bool {
        self.drag.as_ref().is_some_and(|d| d.hides(id))
    }
}

impl State {
    fn local_pointer(&self, pos: Point<f64, Logical>) -> (f64, f64) {
        let og = self.primary_output().map(|o| self.output_geometry(o)).unwrap_or_default();
        (pos.x - og.loc.x as f64, pos.y - og.loc.y as f64)
    }

    /// Whether a window can be rearranged by dragging: tiled, mapped, shown.
    pub fn drag_eligible(&self, id: WinId) -> bool {
        self.wm.get(id).is_some_and(|w| w.mapped && !w.floating && !w.fullscreen && !w.minimized && !w.maximized)
            && self.wm.drag.is_none()
    }

    /// A move from the titlebar (or Mod+drag, or a press in the overview)
    /// on a tiled window: picked up once the pointer travels.
    pub fn arm_tile_drag(&mut self, id: WinId, start: GrabStartData<State>, serial: Serial, from_overview: bool) {
        let Some(w) = self.wm.get(id) else { return };
        tracing::debug!("tile drag armed: window {id}");
        let press = self.local_pointer(start.location);
        let from = self.wm.window_screen_rect(w).map(|(r, _)| r).unwrap_or(rect_f(w.target));
        let card = RectSpring::new([press.0 as f32 - CARD_PX / 2.0, press.1 as f32 - CARD_PX / 2.0, CARD_PX, CARD_PX]);
        self.wm.drag = Some(TileDrag {
            phase: Phase::Armed,
            win: id,
            ws: w.ws,
            app_id: w.app_id.clone(),
            press,
            pointer: press,
            picture: None,
            picture_size: (from[2], from[3]),
            from,
            card,
            morph: Spring::new(0.0),
            target: Target::None,
            phantoms: Vec::new(),
            edge_dwell: 0.0,
            zoomed: false,
            from_overview,
            expanding: false,
            radius: self.wm.radius,
        });
        let pointer = self.pointer.clone();
        pointer.set_grab(self, TileDragGrab { start }, serial, Focus::Clear);
    }

    fn begin_tile_drag(&mut self) {
        let Some(id) = self.wm.drag.as_ref().map(|d| d.win) else { return };
        tracing::debug!("tile drag picked up: window {id}");
        let Some(w) = self.wm.get(id) else { return };
        let surface = w.toplevel().wl_surface().clone();
        let geo = w.window.geometry();
        let from = self.wm.window_screen_rect(w).map(|(r, _)| r).unwrap_or(rect_f(w.target));
        let scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        let picture = self.backend.renderer().and_then(|r| crate::render::snapshot(r, &surface, geo, scale));
        let serial = self.wm.next_snapshot_serial();
        self.wm.focus_window(Some(id));
        let Some(d) = self.wm.drag.as_mut() else { return };
        d.phase = Phase::Dragging;
        d.from = from;
        d.picture_size = (geo.size.w.max(1) as f32, geo.size.h.max(1) as f32);
        d.picture = picture.map(|t| (t, serial));
        d.morph.reset(0.0);
        d.morph.target = 1.0;
        let c = d.card_at(d.pointer.0, d.pointer.1);
        d.card.reset(c);
        let mut d = self.wm.drag.take().unwrap();
        d.set_phantoms(&self.wm);
        self.wm.drag = Some(d);
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    fn drag_motion(&mut self, pos: Point<f64, Logical>) {
        let p = self.local_pointer(pos);
        let phase = {
            let Some(d) = self.wm.drag.as_mut() else { return };
            d.pointer = p;
            if d.phase == Phase::Dragging {
                let c = d.card_at(p.0, p.1);
                d.card.set_target(c);
            }
            if d.phase == Phase::Armed && (p.0 - d.press.0).hypot(p.1 - d.press.1) < BEGIN_THRESHOLD_PX {
                return;
            }
            d.phase
        };
        match phase {
            Phase::Armed => self.begin_tile_drag(),
            Phase::Dragging => self.resolve_drag_target(),
            Phase::Landing => {}
        }
        self.needs_redraw = true;
    }

    /// What a drop under the pointer would do; the outlines follow.
    fn resolve_drag_target(&mut self) {
        let Some(d) = self.wm.drag.as_ref() else { return };
        let (px, py) = d.pointer;
        let inside = |r: [f32; 4]| px >= r[0] as f64 && py >= r[1] as f64 && px < (r[0] + r[2]) as f64 && py < (r[1] + r[3]) as f64;
        let wm = &self.wm;
        // The dock: the icons' bounds, padded.
        let dock = wm.dock_icons.values().fold(None::<[f32; 4]>, |acc, r| {
            let b = [r.x as f32, r.y as f32, r.w as f32, r.h as f32];
            Some(match acc {
                None => b,
                Some(a) => {
                    let x0 = a[0].min(b[0]);
                    let y0 = a[1].min(b[1]);
                    [x0, y0, (a[0] + a[2]).max(b[0] + b[2]) - x0, (a[1] + a[3]).max(b[1] + b[3]) - y0]
                }
            })
        });
        let over_window = |ws: usize| {
            wm.wins
                .iter()
                .filter(|w| w.ws == ws && w.id != d.win && w.mapped && !w.floating && !w.minimized && !w.fullscreen)
                .find(|w| wm.window_screen_rect(w).is_some_and(|(r, _)| inside(r)))
                .map(|w| w.id)
        };
        let target = if dock.is_some_and(|b| inside([b[0] - 8.0, b[1] - 8.0, b[2] + 16.0, b[3] + 16.0])) {
            Target::Minimize
        } else if wm.overview_progress() > 0.5 {
            let (w, h) = (wm.output.size.w as f32, wm.output.size.h as f32);
            match (0..wm.workspace_count()).find(|&ws| inside(wm.to_screen(ws, [0.0, 0.0, w, h]))) {
                Some(ws) if ws == d.ws => over_window(ws).map(Target::Swap).unwrap_or(Target::None),
                Some(ws) => Target::Workspace(ws),
                None => Target::None,
            }
        } else if wm.active_ws != d.ws {
            Target::Workspace(wm.active_ws)
        } else {
            over_window(d.ws).map(Target::Swap).unwrap_or(Target::None)
        };
        if target != d.target {
            let mut d = self.wm.drag.take().unwrap();
            d.target = target;
            d.set_phantoms(&self.wm);
            self.wm.drag = Some(d);
        }
    }

    /// The button came up: commits whatever the pointer is over.
    fn drag_release(&mut self) {
        let Some(d) = self.wm.drag.as_ref() else { return };
        if d.phase == Phase::Armed {
            // A press that never travelled: in the overview, a click like any
            // other (close onto the centred workspace); from a titlebar, nothing.
            let from_overview = d.from_overview;
            self.wm.drag = None;
            if from_overview {
                self.wm.close_overview_centered();
                self.ipc.broadcast(&stillwater_common::ipc::Event::OverviewChanged { active: false });
            }
            self.focus_changed_by_wm();
            return;
        }
        if d.phase != Phase::Dragging {
            return;
        }
        let (id, target, zoomed, from_overview) = (d.win, d.target, d.zoomed, d.from_overview);
        match target {
            Target::Swap(o) => {
                let ws = self.wm.get(id).map(|w| w.ws).unwrap_or(0);
                self.wm.tiles[ws].swap(id, o);
                self.wm.relayout();
            }
            Target::Workspace(ws) => {
                self.wm.move_to_workspace(id, ws);
                if zoomed && !from_overview {
                    self.wm.set_overview(false);
                }
                self.wm.set_workspace(ws);
                self.wm.focus_window(Some(id));
            }
            Target::Minimize => {
                // Into the dock there and then, without the minimize flight.
                self.wm.set_minimized(id, true);
                if let Some(w) = self.wm.get_mut(id) {
                    w.mini.reset(1.0);
                }
                self.wm.drag = None;
                self.focus_changed_by_wm();
                self.needs_redraw = true;
                return;
            }
            Target::None => {
                if zoomed && !from_overview {
                    self.wm.set_overview(false);
                }
            }
        }
        self.start_landing();
    }

    fn start_landing(&mut self) {
        let Some(d) = self.wm.drag.as_mut() else { return };
        d.phase = Phase::Landing;
        d.expanding = false;
        d.target = Target::None;
        for p in &mut d.phantoms {
            p.alpha.target = 0.0;
        }
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    /// Escape: back where it came from.
    pub fn cancel_tile_drag(&mut self) -> bool {
        let Some((phase, zoomed, from_overview)) = self.wm.drag.as_ref().map(|d| (d.phase, d.zoomed, d.from_overview)) else {
            return false;
        };
        match phase {
            Phase::Armed => self.wm.drag = None,
            Phase::Dragging => {
                if zoomed && !from_overview {
                    self.wm.set_overview(false);
                }
                self.start_landing();
            }
            Phase::Landing => {}
        }
        let pointer = self.pointer.clone();
        pointer.unset_grab(self, smithay::utils::SERIAL_COUNTER.next_serial(), self.time_ms());
        true
    }

    /// Once a frame: the springs, the edge dwell, the landing's end.
    pub fn tick_tile_drag(&mut self, dt: f32) -> bool {
        let Some(mut d) = self.wm.drag.take() else { return false };
        if d.phase == Phase::Dragging && !self.wm.overview_on {
            let h = self.wm.output.size.h as f64;
            if d.pointer.1 <= EDGE_PX || d.pointer.1 >= h - EDGE_PX {
                d.edge_dwell += dt;
                if d.edge_dwell >= EDGE_DWELL_SEC {
                    d.zoomed = true;
                    d.edge_dwell = 0.0;
                    self.wm.set_overview(true);
                }
            } else {
                d.edge_dwell = 0.0;
            }
        }
        d.tick(dt, &self.wm);
        let done = d.phase == Phase::Landing && d.expanding && d.morph.value <= 0.004;
        if done {
            if let Some(w) = self.wm.get_mut(d.win) {
                let t = rect_f(w.target);
                w.rect.reset(t);
            }
            self.needs_redraw = true;
            return true;
        }
        self.wm.drag = Some(d);
        if self.wm.drag.as_ref().is_some_and(|d| d.phase == Phase::Dragging) {
            self.resolve_drag_target();
        }
        self.needs_redraw = true;
        true
    }
}

pub struct TileDragGrab {
    start: GrabStartData<State>,
}

impl PointerGrab<State> for TileDragGrab {
    fn motion(
        &mut self,
        data: &mut State,
        handle: &mut PointerInnerHandle<'_, State>,
        _focus: Option<(WlSurface, Point<f64, Logical>)>,
        event: &MotionEvent,
    ) {
        handle.motion(data, None, event);
        data.drag_motion(event.location);
    }

    fn relative_motion(
        &mut self,
        data: &mut State,
        handle: &mut PointerInnerHandle<'_, State>,
        _focus: Option<(WlSurface, Point<f64, Logical>)>,
        event: &RelativeMotionEvent,
    ) {
        handle.relative_motion(data, None, event);
    }

    fn button(&mut self, data: &mut State, handle: &mut PointerInnerHandle<'_, State>, event: &ButtonEvent) {
        handle.button(data, event);
        if handle.current_pressed().is_empty() {
            data.drag_release();
            handle.unset_grab(self, data, event.serial, event.time, true);
        }
    }

    fn axis(&mut self, data: &mut State, _handle: &mut PointerInnerHandle<'_, State>, details: AxisFrame) {
        // Zoomed out, the wheel steps through the workspaces.
        if data.wm.overview_on {
            let v = details.axis.1;
            if v.abs() > 0.5 {
                data.do_action(crate::input::Action::WorkspaceRel(if v > 0.0 { 1 } else { -1 }));
            }
        }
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
    fn unset(&mut self, data: &mut State) {
        // A grab taken away mid-drag (another client's, a VT switch): back.
        match data.wm.drag.as_ref().map(|d| d.phase) {
            Some(Phase::Armed) => data.wm.drag = None,
            Some(Phase::Dragging) => data.start_landing(),
            _ => {}
        }
    }
}
