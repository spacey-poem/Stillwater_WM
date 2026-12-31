//! The standard protocols the shell and ordinary desktop clients expect
//! beyond the basics in handlers.rs (the original advertises all of them,
//! server.cpp): session lock, input method + text input + virtual keyboard
//! (the autocorrect IME), keyboard shortcuts inhibit, pointer constraints and
//! relative pointer, xdg-foreign, idle notify + inhibit, wlr and ext data
//! control (clipboard managers), and the foreign toplevel list.
//!
//! They are mechanism, not policy: the core enforces what each protocol
//! means (a locked session shows and hears only its lock surfaces; an
//! inhibitor keeps the core's bindings out of the focused client's way) and
//! nothing more.

use std::collections::HashMap;

use smithay::desktop::layer_map_for_output;
use smithay::input::pointer::PointerHandle;
use smithay::output::Output;
use smithay::reexports::wayland_server::protocol::wl_output::WlOutput;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{DisplayHandle, Resource};
use smithay::utils::{Logical, Point, Rectangle, SERIAL_COUNTER};
use smithay::wayland::foreign_toplevel_list::{ForeignToplevelHandle, ForeignToplevelListHandler, ForeignToplevelListState};
use smithay::wayland::idle_inhibit::{IdleInhibitHandler, IdleInhibitManagerState};
use smithay::wayland::idle_notify::{IdleNotifierHandler, IdleNotifierState};
use smithay::wayland::input_method::{InputMethodHandler, InputMethodManagerState, InputMethodSeat, ParkedInputMethod, PopupSurface};
use smithay::wayland::keyboard_shortcuts_inhibit::{
    KeyboardShortcutsInhibitHandler, KeyboardShortcutsInhibitState, KeyboardShortcutsInhibitor,
};
use smithay::wayland::pointer_constraints::{with_pointer_constraint, PointerConstraintsHandler, PointerConstraintsState};
use smithay::wayland::relative_pointer::RelativePointerManagerState;
use smithay::wayland::selection::ext_data_control::{
    DataControlHandler as ExtDataControlHandler, DataControlState as ExtDataControlState,
};
use smithay::wayland::selection::primary_selection::PrimarySelectionState;
use smithay::wayland::selection::wlr_data_control::{DataControlHandler, DataControlState};
use smithay::wayland::session_lock::{LockSurface, SessionLockHandler, SessionLockManagerState, SessionLocker};
use smithay::wayland::text_input::{TextInputManagerState, TextInputSeat};
use smithay::wayland::virtual_keyboard::VirtualKeyboardManagerState;
use smithay::wayland::xdg_foreign::{XdgForeignHandler, XdgForeignState};
use smithay::reexports::calloop::LoopHandle;
use smithay::backend::input::KeyState;
use smithay::reexports::wayland_protocols_misc::zwp_input_method_v2::server::{
    zwp_input_method_keyboard_grab_v2::{self, ZwpInputMethodKeyboardGrabV2},
    zwp_input_method_manager_v2::{self, ZwpInputMethodManagerV2},
    zwp_input_method_v2::{self, ZwpInputMethodV2},
    zwp_input_popup_surface_v2::{self, ZwpInputPopupSurfaceV2},
};
use smithay::reexports::wayland_protocols_misc::zwp_virtual_keyboard_v1::server::{
    zwp_virtual_keyboard_manager_v1::ZwpVirtualKeyboardManagerV1,
    zwp_virtual_keyboard_v1::{self, ZwpVirtualKeyboardV1},
};
use smithay::reexports::wayland_server::backend::ClientId;
use smithay::reexports::wayland_server::{Client, DataInit, Dispatch};
use smithay::wayland::input_method::InputMethodUserData;
use smithay::wayland::virtual_keyboard::VirtualKeyboardUserData;

use crate::state::State;

/// A desk's lock (each has its own: desks.rs), and whether its interface keeps the screen on.
#[derive(Default)]
pub struct LockHeld {
    /// A lock request waiting for the first frame that shows nothing but
    /// the lock (ext-session-lock: `locked` only once the screen is safe).
    pub pending: Option<SessionLocker>,
    /// The lock object of the client that holds the lock (alive until it
    /// unlocks or dies): a second lock while it lives is refused.
    pub owner: Option<smithay::reexports::wayland_protocols::ext::session_lock::v1::server::ext_session_lock_v1::ExtSessionLockV1>,
    /// When the lock was asked for: the lock client's reveal (its hole over
    /// the desktop) has LOCK_COVER_LIMIT to make every surface opaque.
    pub requested: Option<std::time::Instant>,
    /// An unlock's surfaces stay drawn until they go or this time passes.
    pub leaving_until: Option<std::time::Instant>,
    /// The plugin's inhibit (host idle_inhibit): survives reloads.
    pub idle_inhibit: bool,
}

#[allow(dead_code)] // held for their globals
pub struct Protocols {
    pub session_lock: SessionLockManagerState,
    pub held: LockHeld,
    pub input_method: InputMethodManagerState,
    /// The input methods of those who aren't on screen, by account (see the slot below).
    pub input_methods_away: HashMap<u32, ParkedInputMethod>,
    pub text_input: TextInputManagerState,
    pub virtual_keyboard: VirtualKeyboardManagerState,
    pub shortcuts_inhibit: KeyboardShortcutsInhibitState,
    pub pointer_constraints: PointerConstraintsState,
    pub relative_pointer: RelativePointerManagerState,
    pub xdg_foreign: XdgForeignState,
    pub idle_notifier: IdleNotifierState<State>,
    pub idle_inhibit: IdleInhibitManagerState,
    /// Surfaces holding an idle inhibitor.
    pub idle_inhibitors: Vec<WlSurface>,
    pub wlr_data_control: DataControlState,
    pub ext_data_control: ExtDataControlState,
    pub foreign_toplevels: ForeignToplevelListState,
    /// Window id → its foreign-toplevel handle.
    pub toplevel_handles: HashMap<u64, ForeignToplevelHandle>,
}

impl Protocols {
    pub fn new(dh: &DisplayHandle, loop_handle: &LoopHandle<'static, State>, primary: &PrimarySelectionState) -> Protocols {
        Protocols {
            session_lock: SessionLockManagerState::new::<State, _>(dh, crate::users::trusted),
            held: LockHeld::default(),
            input_method: InputMethodManagerState::new::<State, _>(dh, crate::users::input_tool),
            input_methods_away: HashMap::new(),
            text_input: TextInputManagerState::new::<State>(dh),
            virtual_keyboard: VirtualKeyboardManagerState::new::<State, _>(dh, crate::users::input_tool),
            shortcuts_inhibit: KeyboardShortcutsInhibitState::new::<State>(dh),
            pointer_constraints: PointerConstraintsState::new::<State>(dh),
            relative_pointer: RelativePointerManagerState::new::<State>(dh),
            xdg_foreign: XdgForeignState::new::<State>(dh),
            idle_notifier: IdleNotifierState::new(dh, loop_handle.clone()),
            idle_inhibit: IdleInhibitManagerState::new::<State>(dh),
            idle_inhibitors: Vec::new(),
            wlr_data_control: DataControlState::new::<State, _>(dh, Some(primary), crate::users::trusted),
            ext_data_control: ExtDataControlState::new::<State, _>(dh, Some(primary), crate::users::trusted),
            foreign_toplevels: ForeignToplevelListState::new_with_filter::<State>(dh, crate::users::unsandboxed),
            toplevel_handles: HashMap::new(),
        }
    }
}

// ── Session lock ────────────────────────────────────────────────────────

/// How long a lock client may draw over the desktop before the lock covers
/// the screen anyway (its opening reveal; myshell-lock's takes ~0.5 s).
const LOCK_COVER_LIMIT: std::time::Duration = std::time::Duration::from_millis(1500);
/// How long an unlocked lock's surfaces may stay over the desktop (the
/// client's closing reveal) if it doesn't destroy them.
pub const LOCK_LEAVE_LIMIT: std::time::Duration = std::time::Duration::from_millis(2000);

impl SessionLockHandler for State {
    fn lock_state(&mut self) -> &mut SessionLockManagerState {
        &mut self.protocols.session_lock
    }

    fn lock(&mut self, confirmation: SessionLocker) {
        let uid = confirmation.ext_session_lock().client().map_or(self.wm.owner, |c| crate::users::client_uid(&c));
        self.on_desk(uid, |s| s.lock_desk(confirmation));
    }

    fn unlock(&mut self) {
        self.unlock_desk();
    }

    fn unlock_by(&mut self, client: &Client) {
        self.on_desk(crate::users::client_uid(client), |s| s.unlock_desk());
    }

    fn new_surface(&mut self, surface: LockSurface, output: WlOutput) {
        let uid = self.surface_uid(surface.wl_surface());
        self.on_desk(uid, |s| s.lock_surface(surface, output));
    }
}

impl State {
    fn lock_desk(&mut self, confirmation: SessionLocker) {
        let pid = self.lock_client_pid(confirmation.ext_session_lock().client());
        // ext-session-lock: a lock while locked is refused (`finished`, by
        // dropping the confirmation), else the newcomer would take the screen
        // and keyboard from the lock in use (swayidle's before-sleep starts
        // one per suspend). A lock whose client died is taken over: without
        // that a crashed locker leaves the screen locked for good.
        if self.wm.locked {
            if let Some(owner) = self.protocols.held.owner.as_ref().filter(|o| o.is_alive()) {
                let held = self.lock_client_pid(owner.client());
                tracing::warn!("lock request (pid {pid:?}) refused: already locked by pid {held:?}");
                return;
            }
            tracing::warn!("lock taken over by pid {pid:?}: the previous lock client is gone");
        } else {
            self.hands_off();
            tracing::info!("session locked (pid {pid:?})");
        }
        self.protocols.held.owner = Some(confirmation.ext_session_lock().clone());
        self.wm.locked = true;
        self.wm.lock_covered = false;
        self.wm.lock_surfaces.clear();
        self.wm.lock_leaving.clear();
        self.protocols.held.pending = Some(confirmation);
        self.protocols.held.requested = Some(std::time::Instant::now());
        self.needs_redraw = true;
        if self.desk_away {
            // Nothing of this desk is on screen: covered as it is.
            self.wm.lock_covered = true;
            if let Some(locker) = self.protocols.held.pending.take() {
                locker.lock();
            }
            return;
        }
        self.remote_release_all();
        // Nothing may keep the keyboard or pointer behind the lock.
        // An input method's grab (or a popup's) would go on getting every key,
        // the password too: it goes first. The input method grabs again when a
        // text field is entered after the unlock.
        if let Some(kb) = self.seat.get_keyboard() {
            kb.unset_grab(self);
            kb.set_focus(self, None, SERIAL_COUNTER.next_serial());
        }
        self.needs_redraw = true;
    }

    fn unlock_desk(&mut self) {
        tracing::info!("session unlocked");
        self.wm.locked = false;
        self.protocols.held.owner = None;
        self.wm.lock_covered = false;
        // Its surfaces stay over the desktop while the client opens its
        // reveal; they go when it destroys them (or LOCK_LEAVE_LIMIT).
        self.wm.lock_leaving = std::mem::take(&mut self.wm.lock_surfaces);
        self.protocols.held.leaving_until = Some(std::time::Instant::now() + LOCK_LEAVE_LIMIT);
        self.protocols.held.pending = None;
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    fn lock_surface(&mut self, surface: LockSurface, output: WlOutput) {
        // Only the lock holder's surfaces (a refused locker may still ask).
        let owner = self.protocols.held.owner.as_ref().and_then(|o| o.client()).map(|c| c.id());
        if !self.wm.locked || owner.is_none() || surface.wl_surface().client().map(|c| c.id()) != owner {
            tracing::warn!("lock surface from a client not holding the lock: ignored");
            return;
        }
        let Some(out) = Output::from_resource(&output) else { return };
        let size = self.output_geometry(&out).size;
        surface.with_pending_state(|s| s.size = Some((size.w.max(1) as u32, size.h.max(1) as u32).into()));
        surface.send_configure();
        let wl = surface.wl_surface().clone();
        let first = self.wm.lock_surfaces.is_empty();
        self.wm.lock_surfaces.push((surface, out));
        if first && !self.desk_away {
            if let Some(kb) = self.seat.get_keyboard() {
                kb.set_focus(self, Some(wl), SERIAL_COUNTER.next_serial());
            }
        }
        self.needs_redraw = true;
    }
}

impl State {
    /// The outputs changed: every lock surface is told its size, if it is another now (a monitor that was turned), those of
    /// who is signed in and away too.
    pub fn lock_resize(&mut self) {
        let away: Vec<u32> = self.desks.keys().copied().collect();
        self.lock_resize_here();
        for uid in away {
            self.on_desk(uid, |s| s.lock_resize_here());
        }
    }

    fn lock_resize_here(&mut self) {
        for (l, out) in self.wm.lock_surfaces.iter().filter(|(l, o)| l.alive() && self.outputs.contains(o)) {
            let size = self.output_geometry(out).size;
            l.with_pending_state(|s| s.size = Some((size.w.max(1) as u32, size.h.max(1) as u32).into()));
            l.send_configure();
        }
    }

    /// A client's pid, for the log.
    fn lock_client_pid(&self, client: Option<Client>) -> Option<i32> {
        client.and_then(|c| c.get_credentials(&self.display_handle).ok()).map(|c| c.pid)
    }

    /// A frame went out: if it was the first with the lock covering the
    /// screen, the screen shows only the lock, so the locker may be told.
    pub fn lock_frame_done(&mut self) {
        if self.wm.lock_hides_desktop() {
            if let Some(locker) = self.protocols.held.pending.take() {
                locker.lock();
            }
        }
    }

    /// Every output has a lock surface whose committed opaque region is all
    /// of it: the lock client's opening reveal has closed.
    fn lock_surfaces_opaque(&self) -> bool {
        use smithay::wayland::compositor::{with_states, RectangleKind, SurfaceAttributes};
        !self.outputs.is_empty()
            && self.outputs.iter().all(|out| {
                let Some((l, _)) = self.wm.lock_surfaces.iter().find(|(_, o)| o == out) else { return false };
                let size = self.output_geometry(out).size;
                with_states(l.wl_surface(), |st| {
                    let mut attrs = st.cached_state.get::<SurfaceAttributes>();
                    let Some(region) = attrs.current().opaque_region.as_ref() else { return false };
                    let mut covered = false;
                    for (kind, r) in &region.rects {
                        match kind {
                            RectangleKind::Subtract => return false,
                            RectangleKind::Add => {
                                covered |= r.loc.x <= 0 && r.loc.y <= 0 && r.loc.x + r.size.w >= size.w && r.loc.y + r.size.h >= size.h
                            }
                        }
                    }
                    covered
                })
            })
    }

    /// Each animation step: the lock's opening (covered once its surfaces
    /// are opaque, or after LOCK_COVER_LIMIT for a client that never says)
    /// and an unlock's leaving surfaces (dropped when gone or late). True
    /// while either still needs frames.
    pub fn lock_tick(&mut self, now: std::time::Instant) -> bool {
        let mut busy = false;
        if self.wm.locked && !self.wm.lock_covered {
            let late = self.protocols.held.requested.is_none_or(|t| now.duration_since(t) >= LOCK_COVER_LIMIT);
            let opaque = self.lock_surfaces_opaque();
            if late || opaque {
                tracing::info!("lock covers the screen ({})", if opaque { "its surfaces are opaque" } else { "timed out" });
                self.wm.lock_covered = true;
                self.needs_redraw = true;
            } else {
                busy = true;
            }
        }
        if !self.wm.lock_leaving.is_empty() {
            let before = self.wm.lock_leaving.len();
            if self.protocols.held.leaving_until.is_none_or(|t| now >= t) {
                self.wm.lock_leaving.clear();
            } else {
                self.wm.lock_leaving.retain(|(l, _)| l.alive());
            }
            if self.wm.lock_leaving.len() != before {
                self.needs_redraw = true;
            }
            busy |= !self.wm.lock_leaving.is_empty();
        }
        busy
    }

    /// The lock surface on this output, if the session is locked.
    pub fn lock_surface_for(&self, output: &Output) -> Option<WlSurface> {
        self.wm.lock_surfaces.iter().find(|(_, o)| o == output).map(|(s, _)| s.wl_surface().clone())
    }
}

// ── Input method, text input, virtual keyboard ──────────────────────────

impl InputMethodHandler for State {
    fn new_popup(&mut self, surface: PopupSurface) {
        self.wm.im_popups.push(surface);
        self.needs_redraw = true;
    }

    fn dismiss_popup(&mut self, surface: PopupSurface) {
        self.wm.im_popups.retain(|p| p != &surface);
        self.needs_redraw = true;
    }

    fn popup_repositioned(&mut self, _surface: PopupSurface) {
        self.needs_redraw = true;
    }

    fn parent_geometry(&self, parent: &WlSurface) -> Rectangle<i32, Logical> {
        self.surface_screen_geometry(parent).unwrap_or_default()
    }
}

impl State {
    /// Where a toplevel or layer surface is on screen (global logical):
    /// its geometry's corner and size.
    pub fn surface_screen_geometry(&self, surface: &WlSurface) -> Option<Rectangle<i32, Logical>> {
        let og = self.primary_output().map(|o| self.output_geometry(o)).unwrap_or_default();
        if let Some(w) = self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == surface) {
            let (r, _) = self.wm.window_screen_rect(w)?;
            return Some(Rectangle::new(
                (og.loc.x + r[0].round() as i32, og.loc.y + r[1].round() as i32).into(),
                (r[2].round() as i32, r[3].round() as i32).into(),
            ));
        }
        for o in &self.outputs {
            let map = layer_map_for_output(o);
            if let Some(l) = map.layer_for_surface(surface, smithay::desktop::WindowSurfaceType::TOPLEVEL) {
                let g = map.layer_geometry(l)?;
                let base = self.output_geometry(o).loc;
                return Some(Rectangle::new(base + g.loc, g.size));
            }
        }
        None
    }
}

// ── Keyboard shortcuts inhibit ──────────────────────────────────────────

impl KeyboardShortcutsInhibitHandler for State {
    fn keyboard_shortcuts_inhibit_state(&mut self) -> &mut KeyboardShortcutsInhibitState {
        &mut self.protocols.shortcuts_inhibit
    }

    fn new_inhibitor(&mut self, inhibitor: KeyboardShortcutsInhibitor) {
        // Granted: it takes effect while its surface has the keyboard
        // (remote desktops, VMs, games ask for this).
        inhibitor.activate();
    }
}

impl State {
    /// The focused client asked to get every key, bindings included.
    pub fn shortcuts_inhibited(&self) -> bool {
        use smithay::wayland::keyboard_shortcuts_inhibit::KeyboardShortcutsInhibitorSeat;
        self.seat.keyboard_shortcuts_inhibited()
    }
}

// ── Pointer constraints ─────────────────────────────────────────────────

impl PointerConstraintsHandler for State {
    fn new_constraint(&mut self, surface: &WlSurface, pointer: &PointerHandle<Self>) {
        // Active at once if the pointer is already over that surface (and inside its region).
        if pointer.current_focus().as_ref() == Some(surface) {
            let cur = pointer.current_location();
            let local = self
                .surface_under(cur)
                .filter(|(s, _)| s == surface)
                .map(|(_, origin)| (cur - origin).to_i32_round());
            let mut activated = false;
            with_pointer_constraint(surface, pointer, |c| {
                if let Some(c) = c {
                    if c.region().is_none_or(|r| local.is_some_and(|p| r.contains(p))) {
                        c.activate();
                        activated = true;
                    }
                }
            });
            if activated {
                self.pointer_hint = None;
            }
        }
    }

    fn cursor_position_hint(&mut self, surface: &WlSurface, pointer: &PointerHandle<Self>, location: Point<f64, Logical>) {
        // Where a locked pointer should reappear when the lock ends
        // (surface-local; placed when the lock ends, where the window is then).
        let active = with_pointer_constraint(surface, pointer, |c| c.is_some_and(|c| c.is_active()));
        if active {
            self.pointer_hint = Some(location);
        }
    }
}

impl State {
    /// Follows pointer locks: while one is on, the cursor isn't drawn;
    /// when it ends, warp only if the client provided a cursor position hint
    /// (leaving it in place otherwise so unlock/re-lock cycles don't jump).
    pub fn check_pointer_lock(&mut self) {
        use smithay::wayland::pointer_constraints::PointerConstraint;
        let pointer = self.pointer.clone();
        let now = pointer.current_focus().filter(|s| {
            with_pointer_constraint(s, &pointer, |c| c.is_some_and(|c| c.is_active() && matches!(&*c, PointerConstraint::Locked(_))))
        });
        match (&self.pointer_lock, now) {
            (None, Some(s)) => {
                let root = crate::state::root_surface(&s);
                let geo = self.surface_screen_geometry(&root).unwrap_or_default();
                self.pointer_lock = Some((s, geo));
                self.pointer_hint = None;
                self.needs_redraw = true;
                self.cursor_moved = true;
            }
            (Some((s, _)), Some(n)) if *s == n => {
                // Still locked: keep the window's box current (it may move).
                let root = crate::state::root_surface(&n);
                if let (Some(g), Some(l)) = (self.surface_screen_geometry(&root), self.pointer_lock.as_mut()) {
                    l.1 = g;
                }
            }
            (Some(_), now) => {
                let (surface, _geo) = self.pointer_lock.take().unwrap();
                let hint = self.pointer_hint.take();
                if let Some(h) = hint.filter(|_| surface.is_alive()) {
                    if let Some((_, origin)) = self.surface_under(pointer.current_location()).filter(|(s, _)| *s == surface) {
                        let back = self.clamp_to_outputs(origin + h);
                        self.warp_pointer(back);
                    }
                }
                if let Some(n) = now {
                    let root = crate::state::root_surface(&n);
                    let g = self.surface_screen_geometry(&root).unwrap_or_default();
                    self.pointer_lock = Some((n, g));
                }
                self.needs_redraw = true;
                self.cursor_moved = true;
            }
            (None, None) => {}
        }
    }

    /// Moves the pointer to `pos` (global logical), as if it had moved there.
    pub fn warp_pointer(&mut self, pos: Point<f64, Logical>) {
        let pointer = self.pointer.clone();
        let under = self.surface_under(pos);
        let serial = SERIAL_COUNTER.next_serial();
        let time = self.clock.now().as_millis();
        pointer.motion(self, under, &smithay::input::pointer::MotionEvent { location: pos, serial, time });
        pointer.frame(self);
        self.pointer_to_plugin(pos);
        self.cursor_moved = true;
    }
}

// ── xdg-foreign ─────────────────────────────────────────────────────────

impl XdgForeignHandler for State {
    fn xdg_foreign_state(&mut self) -> &mut XdgForeignState {
        &mut self.protocols.xdg_foreign
    }
}

// ── Idle ────────────────────────────────────────────────────────────────

impl IdleNotifierHandler for State {
    fn idle_notifier_state(&mut self) -> &mut IdleNotifierState<Self> {
        &mut self.protocols.idle_notifier
    }
}

impl IdleInhibitHandler for State {
    fn inhibit(&mut self, surface: WlSurface) {
        self.protocols.idle_inhibitors.push(surface);
        self.update_idle_inhibit();
    }

    fn uninhibit(&mut self, surface: WlSurface) {
        // One entry per inhibitor: a surface may hold two, and dropping one
        // leaves the other in force.
        if let Some(i) = self.protocols.idle_inhibitors.iter().position(|s| s == &surface) {
            self.protocols.idle_inhibitors.swap_remove(i);
        }
        self.update_idle_inhibit();
    }
}

impl State {
    /// By a program of the one on screen, or their interface.
    pub fn idle_inhibited(&self) -> bool {
        self.protocols.held.idle_inhibit || self.protocols.idle_inhibitors.iter().any(|s| !crate::users::display() || self.surface_uid(s) == self.desk_uid())
    }

    /// Idle is inhibited while any client inhibitor lives or the plugin
    /// holds one (`idle_inhibit`).
    pub fn update_idle_inhibit(&mut self) {
        if self.desk_away {
            return;  // (worked out again as it comes on screen)
        }
        let any = self.idle_inhibited();
        self.protocols.idle_notifier.set_is_inhibited(any);
    }
}

// ── Data control (clipboard managers) ───────────────────────────────────

impl DataControlHandler for State {
    fn data_control_state(&self) -> &DataControlState {
        &self.protocols.wlr_data_control
    }
}

impl ExtDataControlHandler for State {
    fn data_control_state(&self) -> &ExtDataControlState {
        &self.protocols.ext_data_control
    }
}

// ── Foreign toplevel list ───────────────────────────────────────────────

impl ForeignToplevelListHandler for State {
    fn foreign_toplevel_list_state(&mut self) -> &mut ForeignToplevelListState {
        &mut self.protocols.foreign_toplevels
    }

    fn toplevels_visible(client: &Client) -> bool {
        crate::users::sees_screen(client)
    }
}

impl State {
    /// Keeps the foreign toplevel list in step with the mapped windows.
    pub fn sync_foreign_toplevels(&mut self) {
        let live: Vec<(u64, String, String)> =
            self.wm.wins.iter().filter(|w| w.mapped).map(|w| (w.id, w.title.clone(), w.app_id.clone())).collect();
        let p = &mut self.protocols;
        let gone: Vec<u64> = p.toplevel_handles.keys().filter(|id| !live.iter().any(|(l, _, _)| l == *id)).copied().collect();
        for id in gone {
            if let Some(h) = p.toplevel_handles.remove(&id) {
                p.foreign_toplevels.remove_toplevel(&h);
            }
            self.screencopy.ext.window_gone(id);
        }
        for (id, title, app_id) in live {
            match p.toplevel_handles.get(&id) {
                Some(h) => {
                    let mut changed = false;
                    if h.title() != title {
                        h.send_title(&title);
                        changed = true;
                    }
                    if h.app_id() != app_id {
                        h.send_app_id(&app_id);
                        changed = true;
                    }
                    if changed {
                        h.send_done();
                    }
                }
                None => {
                    let h = p.foreign_toplevels.new_toplevel::<State>(title, app_id);
                    p.toplevel_handles.insert(id, h);
                }
            }
        }
    }
}

smithay::delegate_session_lock!(State);
smithay::delegate_text_input_manager!(State);

// ── The input-method slot, one for each person ──────────────────────────
//
// An input method reads what is typed and writes into it, so it serves its
// own person only. With several signed in (desks.rs) each has a slot; the
// seat's is the one of whoever is on screen, the others wait in
// `input_methods_away`. In C terms: a struct in the seat, traded with one in
// a table when another desk comes on screen. A request of one that is away
// runs with its own slot in the seat and no text field in reach
// (`on_input_method`), so that it starts up, makes its popup and ends as
// ever but touches nothing on screen. Without a display manager there is
// one slot.
//
// smithay 0.7 got a second get_input_method wrong: it sent `unavailable`
// to the input method already holding the slot (not the new one) and kept
// neither, and destroying any input method object emptied the slot. So
// one stray bind (ibus, a probe, a second autocorrect) silently left the
// seat with no IME at all. vendor/smithay fixes that at the source, but a
// turned-away object there still has smithay's user data (its keyboard
// grab would work), so the manager's requests stay ours: the first input
// method goes to smithay; while it lives, any other gets an inert object
// of our own and `unavailable`, as the protocol says.
// Everything else is smithay's (delegate_input_method_manager! minus the
// manager and input-method dispatch, which wrap smithay's).

/// The user data of an input method turned away (and its grabs/popups).
pub struct RejectedInputMethod;

impl State {
    /// Whether this account's input method isn't the one on screen.
    fn input_method_away(&self, uid: u32) -> bool {
        crate::users::display() && uid != self.wm.owner
    }

    /// Runs `f` with `uid`'s input method in the seat; away, with no text field in reach.
    fn on_input_method(&mut self, uid: u32, f: impl FnOnce(&mut State)) {
        if !self.input_method_away(uid) {
            return f(self);
        }
        let (slot, fields) = (self.seat.input_method().clone(), self.seat.text_input().clone());
        let mut theirs = self.protocols.input_methods_away.remove(&uid).unwrap_or_default();
        slot.trade(&mut theirs);
        let aside = fields.set_aside();
        f(self);
        fields.put_back(aside);
        slot.trade(&mut theirs);
        if !theirs.is_empty() {
            self.protocols.input_methods_away.insert(uid, theirs);
        }
    }

    /// `uid` comes on screen, `leaving` goes: the keyboard leaves the field it was in, so that the one's
    /// input method hears of its end, and the other's takes the seat before a field is entered again.
    pub fn input_methods_trade(&mut self, leaving: u32, uid: u32) {
        if let Some(kb) = self.seat.get_keyboard() {
            kb.set_focus(self, None, SERIAL_COUNTER.next_serial());
        }
        let mut slot = self.protocols.input_methods_away.remove(&uid).unwrap_or_default();
        self.seat.input_method().trade(&mut slot);
        if !slot.is_empty() {
            self.protocols.input_methods_away.insert(leaving, slot);
        }
    }
}

impl Dispatch<ZwpInputMethodManagerV2, ()> for State {
    fn request(
        state: &mut State,
        client: &Client,
        manager: &ZwpInputMethodManagerV2,
        request: zwp_input_method_manager_v2::Request,
        data: &(),
        dh: &DisplayHandle,
        data_init: &mut DataInit<'_, State>,
    ) {
        if let zwp_input_method_manager_v2::Request::GetInputMethod { seat, input_method } = request {
            state.on_input_method(crate::users::client_uid(client), |state| {
                if state.seat.input_method().has_instance() {
                    tracing::info!("input method refused: another one holds the seat");
                    data_init.init(input_method, RejectedInputMethod).unavailable();
                    return;
                }
                <InputMethodManagerState as Dispatch<ZwpInputMethodManagerV2, (), State>>::request(
                    state,
                    client,
                    manager,
                    zwp_input_method_manager_v2::Request::GetInputMethod { seat, input_method },
                    data,
                    dh,
                    data_init,
                );
            });
            return;
        }
        <InputMethodManagerState as Dispatch<ZwpInputMethodManagerV2, (), State>>::request(state, client, manager, request, data, dh, data_init);
    }
}

impl Dispatch<ZwpInputMethodV2, InputMethodUserData<State>> for State {
    fn request(
        state: &mut State,
        client: &Client,
        resource: &ZwpInputMethodV2,
        request: zwp_input_method_v2::Request,
        data: &InputMethodUserData<State>,
        dh: &DisplayHandle,
        data_init: &mut DataInit<'_, State>,
    ) {
        // No keyboard grab over the lock: it would read the password. Nor for somebody who is away: it
        // would read another's typing. An inert one instead.
        let uid = crate::users::client_uid(client);
        let request = match request {
            zwp_input_method_v2::Request::GrabKeyboard { keyboard } if state.wm.locked || state.input_method_away(uid) => {
                tracing::info!("input method: keyboard grab refused while locked or away");
                data_init.init(keyboard, RejectedInputMethod);
                return;
            }
            r => r,
        };
        state.on_input_method(uid, |state| {
            <InputMethodManagerState as Dispatch<ZwpInputMethodV2, InputMethodUserData<State>, State>>::request(
                state, client, resource, request, data, dh, data_init,
            )
        });
    }

    fn destroyed(state: &mut State, client: ClientId, resource: &ZwpInputMethodV2, data: &InputMethodUserData<State>) {
        // (Its client may be gone, so whose it was is asked of the slots.)
        let away = state.protocols.input_methods_away.iter().find(|(_, p)| p.holds(resource)).map(|(uid, _)| *uid);
        state.on_input_method(away.unwrap_or(state.wm.owner), |state| {
            <InputMethodManagerState as Dispatch<ZwpInputMethodV2, InputMethodUserData<State>, State>>::destroyed(
                state, client, resource, data,
            )
        });
    }
}

impl Dispatch<ZwpInputMethodV2, RejectedInputMethod> for State {
    fn request(
        _: &mut State,
        _: &Client,
        _: &ZwpInputMethodV2,
        request: zwp_input_method_v2::Request,
        _: &RejectedInputMethod,
        _: &DisplayHandle,
        data_init: &mut DataInit<'_, State>,
    ) {
        // Inert; new objects are inert too.
        match request {
            zwp_input_method_v2::Request::GetInputPopupSurface { id, .. } => {
                data_init.init(id, RejectedInputMethod);
            }
            zwp_input_method_v2::Request::GrabKeyboard { keyboard } => {
                data_init.init(keyboard, RejectedInputMethod);
            }
            _ => {}
        }
    }
}

impl Dispatch<ZwpInputPopupSurfaceV2, RejectedInputMethod> for State {
    fn request(_: &mut State, _: &Client, _: &ZwpInputPopupSurfaceV2, _: zwp_input_popup_surface_v2::Request, _: &RejectedInputMethod, _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}

impl Dispatch<ZwpInputMethodKeyboardGrabV2, RejectedInputMethod> for State {
    fn request(_: &mut State, _: &Client, _: &ZwpInputMethodKeyboardGrabV2, _: zwp_input_method_keyboard_grab_v2::Request, _: &RejectedInputMethod, _: &DisplayHandle, _: &mut DataInit<'_, State>) {}
}

smithay::reexports::wayland_server::delegate_global_dispatch!(State: [
    ZwpInputMethodManagerV2: smithay::wayland::input_method::InputMethodManagerGlobalData
] => InputMethodManagerState);
smithay::reexports::wayland_server::delegate_dispatch!(State: [
    ZwpInputMethodKeyboardGrabV2: smithay::wayland::input_method::InputMethodKeyboardUserData<State>
] => InputMethodManagerState);
smithay::reexports::wayland_server::delegate_dispatch!(State: [
    ZwpInputPopupSurfaceV2: smithay::wayland::input_method::InputMethodPopupSurfaceUserData
] => InputMethodManagerState);

// ── Virtual keyboard ────────────────────────────────────────────────────
//
// smithay hands a virtual keyboard's keys straight to the focused client,
// past every binding and the plugin. Real on-screen keyboards want that
// (their own keymap), but a test standing in for the real keyboard
// (ime-live-test) needs the real path: with MYSHELL_TEST_VIRTUAL_KEYBOARD
// set its keys go through key_input like a keyboard's, as on wlroots, and
// the seat's own state tracks the modifiers.

impl Dispatch<ZwpVirtualKeyboardV1, VirtualKeyboardUserData<State>> for State {
    fn request(
        state: &mut State,
        client: &Client,
        resource: &ZwpVirtualKeyboardV1,
        request: zwp_virtual_keyboard_v1::Request,
        data: &VirtualKeyboardUserData<State>,
        dh: &DisplayHandle,
        data_init: &mut DataInit<'_, State>,
    ) {
        // Who is away types into nothing on screen.
        if matches!(request, zwp_virtual_keyboard_v1::Request::Key { .. } | zwp_virtual_keyboard_v1::Request::Modifiers { .. })
            && !crate::users::sees_screen(client)
        {
            return;
        }
        static TEST: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *TEST.get_or_init(|| std::env::var_os("MYSHELL_TEST_VIRTUAL_KEYBOARD").is_some()) {
            match request {
                zwp_virtual_keyboard_v1::Request::Key { time, key, state: pressed } => {
                    let key_state = if pressed == 1 { KeyState::Pressed } else { KeyState::Released };
                    state.input_activity();
                    state.key_input((key + 8).into(), key_state, time);
                    return;
                }
                zwp_virtual_keyboard_v1::Request::Modifiers { .. } => return,
                _ => {}
            }
        }
        <VirtualKeyboardManagerState as Dispatch<ZwpVirtualKeyboardV1, VirtualKeyboardUserData<State>, State>>::request(
            state, client, resource, request, data, dh, data_init,
        );
    }
}

smithay::reexports::wayland_server::delegate_global_dispatch!(State: [
    ZwpVirtualKeyboardManagerV1: smithay::wayland::virtual_keyboard::VirtualKeyboardManagerGlobalData
] => VirtualKeyboardManagerState);
smithay::reexports::wayland_server::delegate_dispatch!(State: [
    ZwpVirtualKeyboardManagerV1: ()
] => VirtualKeyboardManagerState);
smithay::delegate_keyboard_shortcuts_inhibit!(State);
smithay::delegate_pointer_constraints!(State);
smithay::delegate_relative_pointer!(State);
smithay::delegate_xdg_foreign!(State);
smithay::delegate_idle_notify!(State);
smithay::delegate_idle_inhibit!(State);
smithay::delegate_data_control!(State);
smithay::delegate_ext_data_control!(State);
smithay::delegate_foreign_toplevel_list!(State);
