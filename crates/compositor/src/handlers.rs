//! Smithay protocol handlers: what each client request does to the window
//! manager.

use smithay::wayland::shell::wlr_layer::KeyboardInteractivity;
use std::os::fd::OwnedFd;

use smithay::backend::allocator::dmabuf::Dmabuf;
use smithay::backend::renderer::utils::on_commit_buffer_handler;
use smithay::backend::renderer::ImportDma;
use smithay::desktop::{
    find_popup_root_surface, get_popup_toplevel_coords, layer_map_for_output, LayerSurface, PopupKeyboardGrab,
    PopupKind, PopupPointerGrab, PopupUngrabStrategy, Window, WindowSurfaceType,
};
use smithay::input::pointer::{CursorImageStatus, CursorImageSurfaceData, Focus};
use smithay::input::{Seat, SeatHandler, SeatState};
use smithay::output::Output;
use smithay::reexports::wayland_protocols::xdg::decoration::zv1::server::zxdg_toplevel_decoration_v1::Mode as DecoMode;
use smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel;
use smithay::reexports::wayland_server::protocol::wl_data_source::WlDataSource;
use smithay::reexports::wayland_server::protocol::{wl_buffer, wl_output, wl_seat, wl_surface::WlSurface};
use smithay::reexports::wayland_server::{Client, Resource};
use smithay::utils::{Point, Serial};
use smithay::wayland::buffer::BufferHandler;
use smithay::wayland::compositor::{
    add_pre_commit_hook, is_sync_subsurface, with_states, BufferAssignment, CompositorClientState, CompositorHandler,
    CompositorState, SurfaceAttributes,
};
use smithay::wayland::dmabuf::{DmabufGlobal, DmabufHandler, DmabufState, ImportNotifier};
use smithay::wayland::fractional_scale::{with_fractional_scale, FractionalScaleHandler};
use smithay::wayland::output::OutputHandler;
use smithay::wayland::selection::data_device::{
    set_data_device_focus, ClientDndGrabHandler, DataDeviceHandler, DataDeviceState, ServerDndGrabHandler,
};
use smithay::wayland::selection::primary_selection::{set_primary_focus, PrimarySelectionHandler, PrimarySelectionState};
use smithay::wayland::selection::SelectionHandler;
use smithay::wayland::shell::wlr_layer::{Layer, LayerSurface as WlrLayerSurface, LayerSurfaceData, WlrLayerShellHandler, WlrLayerShellState};
use smithay::wayland::shell::xdg::decoration::XdgDecorationHandler;
use smithay::wayland::shell::xdg::{PopupSurface, PositionerState, ToplevelSurface, XdgShellHandler, XdgShellState};
use smithay::wayland::shm::{ShmHandler, ShmState};
use smithay::wayland::tablet_manager::TabletSeatHandler;
use smithay::wayland::xdg_activation::{XdgActivationHandler, XdgActivationState, XdgActivationToken, XdgActivationTokenData};
use smithay::{
    delegate_compositor, delegate_cursor_shape, delegate_data_device, delegate_dmabuf, delegate_fractional_scale,
    delegate_layer_shell, delegate_output, delegate_presentation, delegate_primary_selection, delegate_seat,
    delegate_shm, delegate_single_pixel_buffer, delegate_viewporter, delegate_xdg_activation,
    delegate_xdg_decoration, delegate_xdg_shell,
};

use smithay::wayland::drm_syncobj::{DrmSyncobjCachedState, DrmSyncobjHandler, DrmSyncobjState};

use crate::asks::Ask;
use crate::plugin::abi::{MsAsk, MsStr, ASK_ACTIVATION, ASK_DECORATION};
use crate::state::{root_surface, ClientState, DndIcon, State};

/// A blocked commit's fence signalled: let the client's held commits apply.
fn unblock(state: &mut State, client: &smithay::reexports::wayland_server::Client) {
    let dh = state.display_handle.clone();
    state.client_compositor_state(client).blocker_cleared(state, &dh);
}

/// Whether the commit about to apply detaches the surface's buffer.
fn pending_buffer_removed(surface: &WlSurface) -> bool {
    with_states(surface, |s| {
        matches!(s.cached_state.get::<SurfaceAttributes>().pending().buffer, Some(BufferAssignment::Removed))
    })
}

// ── Surfaces ────────────────────────────────────────────────────────────

impl CompositorHandler for State {
    fn compositor_state(&mut self) -> &mut CompositorState {
        &mut self.compositor_state
    }

    fn client_compositor_state<'a>(&self, client: &'a Client) -> &'a CompositorClientState {
        &client.get_data::<ClientState>().expect("client data").compositor_state
    }

    /// A commit that attaches a dmabuf the client's GPU hasn't finished
    /// drawing waits until it has: until then the surface keeps showing its
    /// last buffer. Without this the commit was applied at once and our
    /// frame sampled the unfinished buffer, so the GPU (implicit sync) held
    /// our whole frame back for the client's work: a slow client frame
    /// stuttered everything, the pointer included.
    ///
    /// "Finished" is the client's explicit-sync acquire point when it uses
    /// linux-drm-syncobj-v1 (Chromium, Firefox, Mesa, NVIDIA), else the
    /// dmabuf's implicit fence. The release point is signalled by smithay
    /// when the last reference to the buffer goes (renderer::utils::Buffer).
    fn new_surface(&mut self, surface: &WlSurface) {
        add_pre_commit_hook::<State, _>(surface, |state, _dh, surface| {
            let (dmabuf, acquire) = with_states(surface, |s| {
                let acquire = s.cached_state.get::<DrmSyncobjCachedState>().pending().acquire_point.clone();
                let dmabuf = match s.cached_state.get::<SurfaceAttributes>().pending().buffer.as_ref() {
                    Some(BufferAssignment::NewBuffer(buffer)) => smithay::wayland::dmabuf::get_dmabuf(buffer).ok().cloned(),
                    _ => None,
                };
                (dmabuf, acquire)
            });
            let Some(dmabuf) = dmabuf else { return };
            let Some(client) = surface.client() else { return };
            // Explicit sync: wait on the acquire point (already signalled → no source).
            if let Some(point) = acquire {
                if let Ok((blocker, source)) = point.generate_blocker() {
                    let client = client.clone();
                    if state.loop_handle.insert_source(source, move |_, _, st| { unblock(st, &client); Ok(()) }).is_ok() {
                        smithay::wayland::compositor::add_blocker(surface, blocker);
                        return;
                    }
                }
            }
            // Implicit sync. Already ready (the usual case for a client that waits itself): nothing to hold.
            let Ok((blocker, source)) = dmabuf.generate_blocker(smithay::reexports::calloop::Interest::READ) else { return };
            if state.loop_handle.insert_source(source, move |_, _, st| { unblock(st, &client); Ok(()) }).is_ok() {
                smithay::wayland::compositor::add_blocker(surface, blocker);
            }
        });
    }

    fn commit(&mut self, surface: &WlSurface) {
        crate::crash::test_crash("commit", wayland_backend::server::serving().map_or(0, |s| s.pid as u32));
        on_commit_buffer_handler::<Self>(surface);
        self.probe_commit(surface);
        let of = root_surface(surface);
        // (A lock that is opening over another desk than its own is on screen.)
        let over = self.wm.lock_leaving.iter().any(|(l, _)| l.wl_surface() == &of);
        if let Some(uid) = self.other_desk(&of).filter(|_| !over) {
            self.on_desk(uid, |s| s.commit_away(surface, &of));
            self.popups.commit(surface);
            if let Some(PopupKind::Xdg(xdg)) = self.popups.find_popup(surface) {
                if !xdg.is_initial_configure_sent() {
                    let _ = xdg.send_configure();
                }
            }
            self.parked_layer_commit(surface);
            return;
        }
        self.plugin_surface_commit(surface);

        // Whether this commit can change what's on screen. A window that
        // isn't drawn (another workspace, minimized, another account's)
        // committing content asks for no frame: compose() would build the
        // scene only for the damage tracker to find nothing. Layout changes
        // (first configure, map, unmap) always redraw.
        let root = root_surface(surface);
        if &root == surface {
            self.toplevel_icon_commit(surface);
        }
        let mut redraw = true;
        // The root whose frame callbacks this commit waits on, if it's a
        // window's (possibly through a popup).
        let mut waiter = root.clone();

        if is_sync_subsurface(surface) {
            // Applied with its parent's commit; that one decides.
            redraw = self.wm.surface_on_screen(&root) != Some(false);
        } else {
            if &root == surface && self.parked_commit(&root) {
                // An account's that isn't on screen (users.rs).
                redraw = false;
            } else if let Some(id) = self.wm.find_toplevel(&root) {
                let visible = self.wm.visible_workspaces();
                let w = self.wm.get(id).unwrap();
                w.window.on_commit();
                redraw = self.wm.on_screen(w, &visible) || self.screencopy.ext.captures_window(id) || self.probe.watches(id);
                if &root != surface {
                    self.plugin_window_content(id);
                }
                let w = self.wm.get(id).unwrap();
                if &root == surface {
                    let tl = w.toplevel().clone();
                    if !tl.is_initial_configure_sent() {
                        redraw = true;
                        // The plugin sees the new window first and may
                        // place it: the first configure carries its size.
                        self.wm.float_if_fixed(id);
                        self.plugin_sync();
                        // An interface of its own process places it later (asks.rs).
                        if !self.window_hold(id) {
                            self.wm.relayout();
                            tl.send_configure();
                        }
                    } else {
                        let has_buffer = with_states(surface, |s| {
                            s.data_map
                                .get::<smithay::backend::renderer::utils::RendererSurfaceStateUserData>()
                                .is_some_and(|d| d.lock().unwrap().buffer().is_some())
                        });
                        let mapped = w.mapped;
                        if has_buffer && !mapped {
                            redraw = true;
                            self.introduce_surface(surface);
                            let quiet = self.apart_opened(id);
                            self.wm.map_window(id, quiet);
                            self.focus_changed_by_wm();
                        } else if !has_buffer && mapped {
                            // Unmapped by the client (a null buffer): treat as gone until it maps again.
                            redraw = true;
                            if let Some(w) = self.wm.get_mut(id) {
                                w.mapped = false;
                            }
                            self.wm.ipc_dirty = true;
                        } else if let Some(w) = {
                            let sid = self.wm.get(id).map(|w| w.surface_id());
                            let natural_cfg = sid.and_then(|s| self.wm.items.get(&s)).is_some_and(|p| p.configure == Some((0, 0)));
                            self.wm.get_mut(id).map(|w| (w, natural_cfg))
                        } {
                            let (w, natural_cfg) = w;
                            // Floating windows (and plugin windows configured 0x0) follow their own size.
                            if (w.floating || natural_cfg) && !w.maximized && !w.fullscreen {
                                let size = w.window.geometry().size;
                                // Moved or resized by the person: its own place from now on.
                                if w.grabbed {
                                    w.keep_centred = false;
                                }
                                let keep_centred = w.keep_centred;
                                if let Some(g) = w.float_geo.as_mut().filter(|_| w.floating) {
                                    if g.size != size && size.w > 0 && size.h > 0 {
                                        // A dialog the core centred that settles on
                                        // another size: around the same centre.
                                        if keep_centred {
                                            // Drawn there only if it is where it floats
                                            // (not a rect the plugin gave it).
                                            let placed_here = w.target.loc == g.loc;
                                            g.loc.x += (g.size.w - size.w) / 2;
                                            g.loc.y += (g.size.h - size.h) / 2;
                                            if placed_here {
                                                w.target.loc = g.loc;
                                                let t = crate::wm::rect_f(w.target);
                                                w.rect.x.reset(t[0]);
                                                w.rect.y.reset(t[1]);
                                            }
                                        }
                                        g.size = size;
                                        w.target.size = size;
                                        let t = crate::wm::rect_f(w.target);
                                        w.rect.w.reset(t[2]);
                                        w.rect.h.reset(t[3]);
                                    }
                                } else if natural_cfg && !w.floating && w.target.size != size && size.w > 0 && size.h > 0 {
                                    w.target.size = size;
                                    let t = crate::wm::rect_f(w.target);
                                    w.rect.w.reset(t[2]);
                                    w.rect.h.reset(t[3]);
                                    self.wm.ipc_dirty = true;
                                }
                            }
                        }
                    }
                }
            }
        }

        self.popups.commit(surface);
        if let Some(popup) = self.popups.find_popup(surface) {
            if let PopupKind::Xdg(xdg) = &popup {
                if !xdg.is_initial_configure_sent() {
                    let _ = xdg.send_configure();
                }
            }
            // A popup of a window that isn't drawn draws nothing either.
            if let Ok(top) = find_popup_root_surface(&popup) {
                if self.wm.surface_on_screen(&top) == Some(false) {
                    redraw = false;
                }
                waiter = top;
            }
        }

        // Who committed (`msg commits`): a window's app id, a layer's namespace.
        let mut who = self.wm.find_toplevel(&root).and_then(|id| self.wm.get(id)).map(|w| format!("window {}", w.app_id));

        // Layer surfaces: arrange and send the initial configure.
        let parked_layer = self.parked_layer_commit(surface);
        for output in self.outputs.clone().into_iter().filter(|_| !parked_layer) {
            let mut map = layer_map_for_output(&output);
            let Some(layer) = map.layer_for_surface(surface, WindowSurfaceType::TOPLEVEL).cloned() else {
                continue;
            };
            let initial_sent = with_states(surface, |states| {
                states.data_map.get::<LayerSurfaceData>().unwrap().lock().unwrap().initial_configure_sent
            });
            map.arrange();
            if !initial_sent {
                layer.layer_surface().send_configure();
            }
            drop(map);
            who = Some(format!("layer {}", layer.namespace()));
            self.layer_committed(&layer);
            self.update_usable_area();
            break;
        }

        // Cursor and drag icons move with their buffer offset.
        if matches!(&self.cursor_status, CursorImageStatus::Surface(s) if s == surface) {
            with_states(surface, |states| {
                if let Some(attrs) = states.data_map.get::<CursorImageSurfaceData>() {
                    let delta = states.cached_state.get::<SurfaceAttributes>().current().buffer_delta.take();
                    if let Some(d) = delta {
                        attrs.lock().unwrap().hotspot -= d;
                    }
                }
            });
        }
        if let Some(icon) = self.dnd_icon.as_mut().filter(|i| &i.surface == surface) {
            let delta = with_states(surface, |states| {
                states.cached_state.get::<SurfaceAttributes>().current().buffer_delta.take().unwrap_or_default()
            });
            icon.offset += delta;
        }

        let who = who.unwrap_or_else(|| if &root == surface { "other".into() } else { "subsurface/popup".into() });
        let c = self.commit_counts.entry(who).or_default();
        c.0 += 1;
        c.1 += redraw as u32;

        if redraw {
            self.needs_redraw = true;
            if let Some(id) = self.wm.find_toplevel(&waiter) {
                self.vrr_feed(id);
            }
            if !self.frame_waiters.contains(&waiter) {
                self.frame_waiters.retain(|s| s.is_alive());
                self.frame_waiters.push(waiter);
            }
        }
    }
}

impl BufferHandler for State {
    fn buffer_destroyed(&mut self, _buffer: &wl_buffer::WlBuffer) {}
}

impl ShmHandler for State {
    fn shm_state(&self) -> &ShmState {
        &self.shm_state
    }
}

impl DmabufHandler for State {
    fn dmabuf_state(&mut self) -> &mut DmabufState {
        &mut self.dmabuf_state
    }

    fn dmabuf_imported(&mut self, _global: &DmabufGlobal, dmabuf: Dmabuf, notifier: ImportNotifier) {
        let ok = self.backend.renderer().is_some_and(|r| r.import_dmabuf(&dmabuf, None).is_ok());
        if ok {
            let _ = notifier.successful::<State>();
        } else {
            notifier.failed();
        }
    }

    fn new_surface_feedback(&mut self, surface: &WlSurface, _global: &DmabufGlobal) -> Option<smithay::wayland::dmabuf::DmabufFeedback> {
        self.surface_formats(surface)
    }
}

// ── Seat & selection ────────────────────────────────────────────────────

impl SeatHandler for State {
    type KeyboardFocus = WlSurface;
    type PointerFocus = WlSurface;
    type TouchFocus = WlSurface;

    fn seat_state(&mut self) -> &mut SeatState<State> {
        &mut self.seat_state
    }

    fn focus_changed(&mut self, seat: &Seat<Self>, focused: Option<&WlSurface>) {
        let dh = &self.display_handle;
        let client = focused.and_then(|s| dh.get_client(s.id()).ok());
        set_data_device_focus(dh, seat, client.clone());
        set_primary_focus(dh, seat, client);
    }

    fn cursor_image(&mut self, _seat: &Seat<Self>, image: CursorImageStatus) {
        self.cursor_status = image;
        self.cursor_moved = true;
    }

    fn cursor_refused(&mut self, _seat: &Seat<Self>, serial: Serial, image: CursorImageStatus) {
        self.apart_cursor(serial, image);
    }

    fn led_state_changed(&mut self, _seat: &Seat<Self>, led_state: smithay::input::keyboard::LedState) {
        if let crate::state::Backend::Udev(u) = &mut self.backend {
            u.set_leds(led_state);
        }
    }
}

impl TabletSeatHandler for State {
    fn tablet_tool_image(&mut self, _: &smithay::backend::input::TabletToolDescriptor, image: CursorImageStatus) {
        if self.pen.has_app() {
            self.cursor_status = image;
            self.cursor_moved = true;
        }
    }
}

impl SelectionHandler for State {
    type SelectionUserData = Vec<(String, Vec<u8>)>;

    fn data_control_allowed(client: &Client) -> bool {
        crate::users::sees_screen(client)
    }

    fn new_selection(
        &mut self,
        ty: smithay::wayland::selection::SelectionTarget,
        source: Option<smithay::wayland::selection::SelectionSource>,
        seat: Seat<Self>,
    ) {
        if ty != smithay::wayland::selection::SelectionTarget::Clipboard {
            return;
        }
        let Some(source) = source else { return };
        let app_id = if source.is_data_control() || self.wm.locked {
            String::new()
        } else {
            seat.get_keyboard()
                .and_then(|k| k.current_focus())
                .and_then(|surface| {
                    let top = if let Some(popup) = self.popups.find_popup(&surface) {
                        find_popup_root_surface(&popup).unwrap_or_else(|_| root_surface(&surface))
                    } else {
                        root_surface(&surface)
                    };
                    let is_layer = self.outputs.iter().any(|o| {
                        layer_map_for_output(o)
                            .layer_for_surface(&top, WindowSurfaceType::TOPLEVEL)
                            .is_some()
                    });
                    if is_layer {
                        return None;
                    }
                    self.wm.find_toplevel(&top).and_then(|id| self.wm.get(id)).map(|w| w.app_id.clone())
                })
                .unwrap_or_default()
        };
        self.plugin_clipboard_owner(&app_id);
    }

    fn send_selection(
        &mut self,
        _ty: smithay::wayland::selection::SelectionTarget,
        mime_type: String,
        fd: OwnedFd,
        _seat: Seat<Self>,
        user_data: &Self::SelectionUserData,
    ) {
        let Some(data) = user_data.iter().find(|(m, _)| *m == mime_type).map(|(_, b)| b.clone()) else {
            return;
        };
        std::thread::spawn(move || {
            use std::io::Write;
            let mut f = std::fs::File::from(fd);
            let _ = f.write_all(&data);
        });
    }
}

impl DataDeviceHandler for State {
    fn data_device_state(&self) -> &DataDeviceState {
        &self.data_device_state
    }
    // The plugin's drop targets (dnd.rs): drags over no client surface.
    fn dnd_foreign_motion(
        &mut self,
        location: Point<f64, smithay::utils::Logical>,
        metadata: &smithay::wayland::selection::data_device::SourceMetadata,
        own: bool,
    ) -> Option<(Option<String>, smithay::reexports::wayland_server::protocol::wl_data_device_manager::DndAction)> {
        self.dnd_motion_foreign(location, metadata, own)
    }
    fn dnd_foreign_leave(&mut self) {
        self.dnd_leave_foreign();
    }
    fn dnd_foreign_drop(
        &mut self,
        mime: String,
        action: smithay::reexports::wayland_server::protocol::wl_data_device_manager::DndAction,
        source: Option<WlDataSource>,
    ) {
        self.dnd_drop_foreign(mime, action, source);
    }
}

impl ClientDndGrabHandler for State {
    fn started(&mut self, _source: Option<WlDataSource>, icon: Option<WlSurface>, _seat: Seat<Self>) {
        self.dnd_icon = icon.map(|surface| DndIcon { surface, offset: Point::from((0, 0)) });
        self.dnd_set(true);
    }
    fn dropped(&mut self, _target: Option<WlSurface>, _validated: bool, _seat: Seat<Self>) {
        self.dnd_icon = None;
        self.dnd_set(false);
    }
}

// The plugin's own drags (dnd.rs): the compositor is their source.
impl ServerDndGrabHandler for State {
    fn send(&mut self, mime_type: String, fd: OwnedFd, _seat: Seat<Self>) {
        self.plugin_drag_send(&mime_type, fd);
    }
    fn action(&mut self, action: smithay::reexports::wayland_server::protocol::wl_data_device_manager::DndAction, _seat: Seat<Self>) {
        if let Some(d) = self.plugin_drag.as_mut() {
            d.action = action;
        }
    }
    fn dropped(&mut self, _seat: Seat<Self>) {
        self.dnd_set(false);
        self.plugin_drag_dropped();
    }
    fn cancelled(&mut self, _seat: Seat<Self>) {
        self.dnd_set(false);
        self.plugin_drag_end(false);
    }
    fn finished(&mut self, _seat: Seat<Self>) {
        self.plugin_drag_end(true);
    }
}

impl PrimarySelectionHandler for State {
    fn primary_selection_state(&self) -> &PrimarySelectionState {
        &self.primary_selection_state
    }
}

impl OutputHandler for State {}

// ── xdg-shell ───────────────────────────────────────────────────────────

impl XdgShellHandler for State {
    fn xdg_shell_state(&mut self) -> &mut XdgShellState {
        &mut self.xdg_shell_state
    }

    fn new_toplevel(&mut self, surface: ToplevelSurface) {
        // A client that unmaps (null buffer) before destroying its toplevel
        // leaves nothing to picture by then: take the close snapshot while
        // the last buffer is still there.
        add_pre_commit_hook::<State, _>(surface.wl_surface(), |state, _dh, surface| {
            if pending_buffer_removed(surface) {
                if let Some(id) = state.wm.find_toplevel(surface) {
                    state.start_close_animation(id);
                }
            }
            state.keep_last_picture(surface);
        });
        let wl = surface.wl_surface().clone();
        let window = Window::new_wayland_window(surface);
        if !self.park_new_window(&wl, window.clone()) {
            self.wm.add_window(window);
        }
        self.needs_redraw = true;
    }

    fn toplevel_destroyed(&mut self, surface: ToplevelSurface) {
        if self.parked_toplevel_destroyed(surface.wl_surface()) {
            return;
        }
        let Some(id) = self.wm.find_toplevel(surface.wl_surface()) else { return };
        self.start_close_animation(id);
        self.wm.remove_window(id);
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    fn new_popup(&mut self, surface: PopupSurface, _positioner: PositionerState) {
        // At the scale of the window it pops from (an extra output's).
        match smithay::desktop::find_popup_root_surface(&PopupKind::Xdg(surface.clone())) {
            Ok(root) => self.introduce_surface_of(surface.wl_surface(), &root),
            Err(_) => self.introduce_surface(surface.wl_surface()),
        }
        self.unconstrain_popup(&surface);
        let _ = self.popups.track_popup(PopupKind::Xdg(surface));
    }

    fn reposition_request(&mut self, surface: PopupSurface, positioner: PositionerState, token: u32) {
        surface.with_pending_state(|state| {
            state.geometry = positioner.get_geometry();
            state.positioner = positioner;
        });
        self.unconstrain_popup(&surface);
        surface.send_repositioned(token);
    }

    fn grab(&mut self, surface: PopupSurface, seat: wl_seat::WlSeat, serial: Serial) {
        if self.wm.locked {
            return;  // nothing behind the lock takes the keyboard
        }
        if self.apart_popup(surface.wl_surface()) {
            return;  // (nor what an agent's click opened, while the person is elsewhere)
        }
        let Some(seat) = Seat::<State>::from_resource(&seat) else { return };
        if self.other_desk(surface.wl_surface()).is_some() {
            return;  // (nor from a desk that isn't on screen)
        }
        let theirs = surface.wl_surface().client().map(|c| c.id());
        let kind = PopupKind::Xdg(surface);
        let Ok(root) = find_popup_root_surface(&kind) else { return };
        let Ok(mut grab) = self.popups.grab_popup(root, kind, &seat, serial) else { return };
        if let Some(keyboard) = seat.get_keyboard() {
            if keyboard.is_grabbed()
                && !(keyboard.has_grab(serial) || keyboard.has_grab(grab.previous_serial().unwrap_or(serial)))
            {
                grab.ungrab(PopupUngrabStrategy::All);
                return;
            }
            keyboard.set_focus(self, grab.current_grab(), serial);
            keyboard.set_grab(self, PopupKeyboardGrab::new(&grab), serial);
        }
        if let Some(pointer) = seat.get_pointer() {
            if pointer.is_grabbed()
                && !(pointer.has_grab(serial) || pointer.has_grab(grab.previous_serial().unwrap_or_else(|| grab.serial())))
            {
                grab.ungrab(PopupUngrabStrategy::All);
                return;
            }
            pointer.set_grab(self, PopupPointerGrab::new(&grab), serial, Focus::Keep);
            self.touch.popup = theirs;
        }
    }

    fn move_request(&mut self, surface: ToplevelSurface, seat: wl_seat::WlSeat, serial: Serial) {
        let Some(seat) = Seat::<State>::from_resource(&seat) else { return };
        let Some(id) = self.wm.find_toplevel(surface.wl_surface()) else { return };
        let pointer = seat.get_pointer().unwrap();
        let start = if pointer.has_grab(serial) { pointer.grab_start_data() } else { self.touch_takes(serial) };
        let Some(start) = start else { return };
        // The plugin's, if it takes it; else a tiled window is rearranged by
        // its card and a floating one moves.
        if self.ask_move(id, start.clone(), serial) != Some(false) {
            // The plugin's, or its answer is awaited (asks.rs).
        } else if !self.plugin.is_loaded() && self.drag_eligible(id) {
            // The core's own tile drag is the no-plugin fallback only.
            self.arm_tile_drag(id, start, serial, false);
        } else {
            self.begin_move(id, start, serial);
        }
    }

    fn resize_request(&mut self, surface: ToplevelSurface, seat: wl_seat::WlSeat, serial: Serial, edges: xdg_toplevel::ResizeEdge) {
        let Some(seat) = Seat::<State>::from_resource(&seat) else { return };
        let Some(id) = self.wm.find_toplevel(surface.wl_surface()) else { return };
        let pointer = seat.get_pointer().unwrap();
        let start = if pointer.has_grab(serial) { pointer.grab_start_data() } else { self.touch_takes(serial) };
        let Some(start) = start else { return };
        // The plugin's, if it takes it (a PiP's resize, say).
        if self.ask_resize(id, start.clone(), serial, edges.into(), edges as u32) {
            return;
        }
        self.begin_resize(id, start, serial, edges.into());
    }

    fn maximize_request(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.maximize_request(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            if !self.wm.get(id).unwrap().maximized {
                self.wm.toggle_maximize(id);
            }
        }
        if !surface.is_initial_configure_sent() {
            return;
        }
        surface.send_pending_configure();
    }

    fn unmaximize_request(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.unmaximize_request(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            if self.wm.get(id).unwrap().maximized {
                self.wm.toggle_maximize(id);
            }
        }
    }

    fn fullscreen_request(&mut self, surface: ToplevelSurface, output: Option<wl_output::WlOutput>) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.fullscreen_request(surface, output));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            if self.wm.get(id).is_some_and(|w| w.page_only) {
                return; // it is told so already, and stays where it is
            }
            self.wm.set_fullscreen(id, true);
            let asked = output.and_then(|o| Output::from_resource(&o));
            if let Some(m) = asked.and_then(|o| self.wm.outputs.iter().find(|m| m.name == o.name())) {
                let on = if m.primary { 0 } else { m.id };
                self.asks.monitors.retain(|(w, _)| *w != id);
                self.asks.monitors.push((id, on));
            }
        }
    }

    fn unfullscreen_request(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.unfullscreen_request(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            self.wm.set_page_only(id, false);
            self.wm.set_fullscreen(id, false);
        }
    }

    fn minimize_request(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.minimize_request(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            self.wm.set_minimized(id, true);
            self.focus_changed_by_wm();
        }
    }

    fn title_changed(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.title_changed(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            if self.wm.get_mut(id).unwrap().read_title() {
                self.wm.ipc_dirty = true;
            }
        }
    }

    /// xdg_toplevel.set_parent and xdg-foreign's set_parent_of (Chromium,
    /// Electron and the portals' dialogs) both come after the toplevel was
    /// made, so add_window never saw the parent: the window becomes a dialog
    /// here. Usually before its first commit (the plugin then first sees it
    /// floating); a late one is lifted out of its tile.
    fn parent_changed(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.parent_changed(surface));
            return;
        }
        let Some(id) = self.wm.find_toplevel(surface.wl_surface()) else { return };
        if surface.parent().is_some() {
            self.wm.float_as_dialog(id);
            if self.wm.inherit_capture_hidden(id) {
                self.capture_hidden_changed();
            }
            self.needs_redraw = true;
        }
    }

    fn app_id_changed(&mut self, surface: ToplevelSurface) {
        if let Some(uid) = self.other_desk(surface.wl_surface()) {
            self.on_desk(uid, |s| s.app_id_changed(surface));
            return;
        }
        if let Some(id) = self.wm.find_toplevel(surface.wl_surface()) {
            if self.wm.get_mut(id).unwrap().read_title() {
                self.wm.ipc_dirty = true;
                let app_id = self.wm.get(id).unwrap().app_id.clone();
                if crate::wm::is_dialog_app_id(&app_id) && !self.wm.get(id).unwrap().floating {
                    self.wm.set_floating(id, true);
                }
            }
        }
    }
}

impl State {
    fn unconstrain_popup(&self, popup: &PopupSurface) {
        let Ok(root) = find_popup_root_surface(&PopupKind::Xdg(popup.clone())) else { return };
        let Some(main) = self.primary_output().cloned() else { return };
        let win = self.wm.find_toplevel(&root).and_then(|id| self.wm.get(id));
        // Kept on the output its window is on (an extra output's local px).
        let out = win.and_then(|w| self.output_of_win(w)).unwrap_or(main);
        let out = &out;
        let og = self.output_geometry(out);
        // The popup's parent window, where it is on screen.
        let parent_origin = if let Some(w) = win {
            let r = if w.screen_fixed { crate::wm::rect_f(w.target) } else { self.wm.to_screen(w.ws, crate::wm::rect_f(w.target)) };
            Point::from((r[0] as i32, r[1] as i32))
        } else {
            // A layer surface's popup.
            let map = layer_map_for_output(out);
            match map.layer_for_surface(&root, WindowSurfaceType::TOPLEVEL).and_then(|l| map.layer_geometry(l)) {
                Some(g) => g.loc,
                None => return,
            }
        };
        let room = if self.primary_output() == Some(out) { self.wm.inset_of(og) } else { og };
        let mut target = smithay::utils::Rectangle::new(room.loc - og.loc, room.size);
        target.loc -= get_popup_toplevel_coords(&PopupKind::Xdg(popup.clone()));
        target.loc -= parent_origin + smithay::desktop::popup_origin(&root);
        popup.with_pending_state(|state| {
            state.geometry = state.positioner.get_unconstrained_geometry(target);
        });
    }

    /// A layer surface committed: start its hero box on its first buffer.
    fn layer_committed(&mut self, layer: &LayerSurface) {
        let id = layer.wl_surface().id();
        let has_buffer = with_states(layer.wl_surface(), |s| {
            s.data_map
                .get::<smithay::backend::renderer::utils::RendererSurfaceStateUserData>()
                .is_some_and(|d| d.lock().unwrap().buffer().is_some())
        });
        let style = self.wm.layer_styles.get(layer.namespace()).copied();
        if has_buffer && !self.wm.layer_anims.contains_key(&id) {
            let hero = style.is_some_and(|s| s.hero);
            let mut progress = stillwater_common::motion::Spring::new(1.0);
            if hero && self.wm.effects.animations {
                progress.reset(0.0);
                progress.target = 1.0;
            }
            let origin = self.wm.hero_origins.get(layer.namespace()).copied();
            self.wm.layer_anims.insert(id.clone(), crate::wm::LayerAnim { progress, origin });
            // Any keyboard-interactive layer (exclusive or on demand: the
            // launcher, the command palette, a popout) takes the keyboard
            // on map, as the original does.
            let kbi = layer.cached_state().keyboard_interactivity;
            self.layer_kbi.insert(id.clone(), kbi);
            if kbi != KeyboardInteractivity::None && !self.wm.locked {
                self.give_layer_keyboard(layer);
            }
        } else if !has_buffer && self.wm.layer_anims.contains_key(&id) {
            self.start_layer_close(layer);
            self.wm.layer_anims.remove(&id);
            self.layer_kbi.remove(&id);
            // Closed while holding the keyboard: back to the focused window.
            let held = self.seat.get_keyboard().and_then(|k| k.current_focus()).is_some_and(|f| &f == layer.wl_surface());
            if held {
                self.focus_changed_by_wm();
            }
        } else if has_buffer {
            // Interactivity switched while mapped: on (from none) takes the
            // keyboard as a map would; off gives it back.
            let kbi = layer.cached_state().keyboard_interactivity;
            let prev = self.layer_kbi.insert(id.clone(), kbi);
            if prev == Some(KeyboardInteractivity::None) && kbi != KeyboardInteractivity::None && !self.wm.locked {
                self.give_layer_keyboard(layer);
            } else if kbi == KeyboardInteractivity::None && prev.is_some_and(|p| p != KeyboardInteractivity::None) {
                let held = self.seat.get_keyboard().and_then(|k| k.current_focus()).is_some_and(|f| &f == layer.wl_surface());
                if held {
                    self.focus_changed_by_wm();
                }
            }
        }
    }

    fn give_layer_keyboard(&mut self, layer: &LayerSurface) {
        let serial = smithay::utils::SERIAL_COUNTER.next_serial();
        if let Some(kb) = self.seat.get_keyboard() {
            kb.set_focus(self, Some(layer.wl_surface().clone()), serial);
        }
    }

    /// Keyboard focus follows the window manager's focused window (unless a
    /// layer surface holds it exclusively).
    pub fn focus_changed_by_wm(&mut self) {
        if self.desk_away {
            return;  // (the keyboard is another desk's)
        }
        let Some(kb) = self.seat.get_keyboard() else { return };
        // Locked: the keyboard is the lock's, whatever the windows do
        // behind it (a user switch swaps them all).
        if self.wm.locked {
            let lock = self.wm.lock_surfaces.first().map(|(s, _)| s.wl_surface().clone());
            if kb.current_focus() != lock {
                kb.set_focus(self, lock, smithay::utils::SERIAL_COUNTER.next_serial());
            }
            return;
        }
        if let Some(cur) = kb.current_focus() {
            if self.layer_has_exclusive_focus(&cur) {
                return;
            }
        }
        let target = self.wm.focus.and_then(|id| self.wm.get(id)).map(|w| w.toplevel().wl_surface().clone());
        let serial = smithay::utils::SERIAL_COUNTER.next_serial();
        kb.set_focus(self, target, serial);
        self.needs_redraw = true;
    }

    pub fn layer_has_exclusive_focus(&self, surface: &WlSurface) -> bool {
        self.outputs.iter().any(|o| {
            let map = layer_map_for_output(o);
            map.layer_for_surface(surface, WindowSurfaceType::TOPLEVEL).is_some_and(|l| {
                l.wl_surface().is_alive()
                    && l.cached_state().keyboard_interactivity
                        == smithay::wayland::shell::wlr_layer::KeyboardInteractivity::Exclusive
            })
        })
    }
}

// ── layer-shell ─────────────────────────────────────────────────────────

impl WlrLayerShellHandler for State {
    fn shell_state(&mut self) -> &mut WlrLayerShellState {
        &mut self.layer_shell_state
    }

    fn new_layer_surface(&mut self, surface: WlrLayerSurface, output: Option<wl_output::WlOutput>, _layer: Layer, namespace: String) {
        let output = output
            .as_ref()
            .and_then(Output::from_resource)
            .or_else(|| self.primary_output().cloned());
        let Some(output) = output else { return };
        add_pre_commit_hook::<State, _>(surface.wl_surface(), |state, _dh, surface| {
            if pending_buffer_removed(surface) && state.wm.layer_anims.remove(&surface.id()).is_some() {
                let layer = state.outputs.iter().find_map(|o| {
                    layer_map_for_output(o).layer_for_surface(surface, WindowSurfaceType::TOPLEVEL).cloned()
                });
                if let Some(layer) = layer {
                    state.start_layer_close(&layer);
                }
            }
        });
        self.introduce_surface(surface.wl_surface());
        if self.park_new_layer(surface.clone(), output.clone(), namespace.clone()) {
            return;
        }
        let mut map = layer_map_for_output(&output);
        if let Err(err) = map.map_layer(&LayerSurface::new(surface, namespace)) {
            tracing::warn!("layer map failed: {err}");
        }
    }

    fn layer_destroyed(&mut self, surface: WlrLayerSurface) {
        if self.parked_layer_destroyed(&surface) {
            return;
        }
        let found = self.outputs.iter().find_map(|o| {
            let map = layer_map_for_output(o);
            let layer = map.layers().find(|l| l.layer_surface() == &surface).cloned();
            layer.map(|l| (o.clone(), l))
        });
        if let Some((output, layer)) = found {
            let id = layer.wl_surface().id();
            if self.wm.layer_anims.remove(&id).is_some() {
                self.start_layer_close(&layer);
            }
            layer_map_for_output(&output).unmap_layer(&layer);
        }
        self.update_usable_area();
        // Give focus back to the window.
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    fn new_popup(&mut self, _parent: WlrLayerSurface, popup: PopupSurface) {
        self.unconstrain_popup(&popup);
    }
}

// ── Smaller protocols ───────────────────────────────────────────────────

impl XdgDecorationHandler for State {
    // Client-side unless the plugin grants server-side decorations to a
    // window that asks for them (it then draws them).
    fn new_decoration(&mut self, toplevel: ToplevelSurface) {
        toplevel.with_pending_state(|s| s.decoration_mode = Some(DecoMode::ClientSide));
    }
    fn request_mode(&mut self, toplevel: ToplevelSurface, mode: DecoMode) {
        if let Some(uid) = self.other_desk(toplevel.wl_surface()) {
            self.on_desk(uid, |s| s.request_mode(toplevel, mode));
            return;
        }
        let id = self.wm.find_toplevel(toplevel.wl_surface());
        let mut ssd = false;
        if let Some(id) = id.filter(|_| mode == DecoMode::ServerSide) {
            // Not known yet: the client's own, until it is (asks.rs).
            let ms = MsAsk { what: ASK_DECORATION, window: id, arg: 1, ..MsAsk::default() };
            ssd = self.ask(&mut Some(Ask::Decoration { toplevel: toplevel.clone() }), &ms) == Some(true);
        }
        self.decorate(toplevel, ssd);
    }
    fn unset_mode(&mut self, toplevel: ToplevelSurface) {
        self.request_mode(toplevel, DecoMode::ClientSide);
    }
}

impl State {
    /// Who draws a window's frame: the plugin (`ssd`) or the client.
    pub(crate) fn decorate(&mut self, toplevel: ToplevelSurface, ssd: bool) {
        let id = self.wm.find_toplevel(toplevel.wl_surface());
        if let Some(w) = id.and_then(|id| self.wm.get_mut(id)) {
            w.ssd = ssd;
        }
        toplevel.with_pending_state(|s| s.decoration_mode = Some(if ssd { DecoMode::ServerSide } else { DecoMode::ClientSide }));
        if toplevel.is_initial_configure_sent() {
            toplevel.send_pending_configure();
        }
    }

    /// The window comes up and has the focus.
    pub(crate) fn activation_grant(&mut self, id: u64) {
        if self.wm.get(id).is_some_and(|w| w.minimized) {
            self.wm.set_minimized(id, false);
        }
        self.wm.focus_window(Some(id));
        self.focus_changed_by_wm();
    }
}

impl XdgActivationHandler for State {
    fn activation_state(&mut self) -> &mut XdgActivationState {
        &mut self.xdg_activation_state
    }

    /// A client's own token holds only if it asked with the serial of an input event it got
    /// while it had the keyboard or the pointer (a click, a key): a program in the background
    /// can't make one to take focus with. Refused tokens are never tracked, so an activation
    /// with them does nothing.
    fn token_created(&mut self, _token: XdgActivationToken, data: XdgActivationTokenData) -> bool {
        self.expire_activation_tokens();
        let Some((serial, seat)) = data.serial.as_ref() else { return false };
        if smithay::input::Seat::<State>::from_resource(seat).as_ref() != Some(&self.seat) {
            return false;
        }
        let Some(client) = data.client_id.as_ref() else { return false };
        let owns = |focus: Option<WlSurface>| focus.and_then(|f| f.client()).is_some_and(|c| c.id() == *client);
        let keyboard = self.seat.get_keyboard().is_some_and(|kb| {
            owns(kb.current_focus()) && kb.last_enter().is_some_and(|e| serial.is_no_older_than(&e))
        });
        let pointer = self.seat.get_pointer().is_some_and(|p| {
            owns(p.current_focus()) && p.last_enter().is_some_and(|e| serial.is_no_older_than(&e))
        });
        keyboard || pointer
    }

    fn request_activation(&mut self, token: XdgActivationToken, token_data: XdgActivationTokenData, surface: WlSurface) {
        let launch = token_data.user_data.get::<LaunchToken>().is_some();
        let age = token_data.timestamp.elapsed();
        if age >= if launch { LAUNCH_TOKEN_LIFE } else { INPUT_TOKEN_LIFE } {
            self.xdg_activation_state.remove_token(&token);
            return;
        }
        // A client's own token is good once; a launch's for all its windows.
        if !launch {
            self.xdg_activation_state.remove_token(&token);
        }
        if let Some(uid) = self.other_desk(&surface) {
            self.on_desk(uid, |s| s.activation_asked(token, launch, surface));
            return;
        }
        self.activation_asked(token, launch, surface);
    }
}

impl State {
    fn activation_asked(&mut self, token: XdgActivationToken, launch: bool, surface: WlSurface) {
        let Some(id) = self.wm.find_toplevel(&surface) else { return };
        // A browser raises the window that was clicked in: not when an agent clicked, the person in another of its windows.
        if !launch && self.apart_opened(id) {
            return;
        }
        let kind = if launch { crate::plugin::abi::MS_ACTIVATION_LAUNCH } else { crate::plugin::abi::MS_ACTIVATION_INPUT };
        let ms = MsAsk { what: ASK_ACTIVATION, window: id, arg: kind, token: MsStr::new(&token), ..MsAsk::default() };
        if self.ask(&mut Some(Ask::Activation { id }), &ms) == Some(true) {
            self.activation_grant(id);
        }
    }
}

/// Marks a token the compositor made for a launch (State::launch_activation_token).
struct LaunchToken;
const INPUT_TOKEN_LIFE: std::time::Duration = std::time::Duration::from_secs(10);
const LAUNCH_TOKEN_LIFE: std::time::Duration = std::time::Duration::from_secs(60);

impl State {
    /// A token for a program the plugin starts (host activation_token_new): good for 60 s,
    /// for every window that activates with it.
    pub fn launch_activation_token(&mut self, app_id: &str) -> String {
        self.expire_activation_tokens();
        let data = XdgActivationTokenData {
            app_id: (!app_id.is_empty()).then(|| app_id.to_string()),
            ..Default::default()
        };
        data.user_data.insert_if_missing(|| LaunchToken);
        let (token, _) = self.xdg_activation_state.create_external_token(data);
        token.to_string()
    }

    fn expire_activation_tokens(&mut self) {
        self.xdg_activation_state.retain_tokens(|_, d| {
            d.timestamp.elapsed() < if d.user_data.get::<LaunchToken>().is_some() { LAUNCH_TOKEN_LIFE } else { INPUT_TOKEN_LIFE }
        });
    }
}

impl FractionalScaleHandler for State {
    fn new_fractional_scale(&mut self, surface: WlSurface) {
        let scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        with_states(&surface, |states| {
            with_fractional_scale(states, |fs| fs.set_preferred_scale(scale));
        });
    }
}

delegate_compositor!(State);
delegate_shm!(State);
delegate_dmabuf!(State);

impl DrmSyncobjHandler for State {
    fn drm_syncobj_state(&mut self) -> Option<&mut DrmSyncobjState> {
        self.syncobj_state.as_mut()
    }
}
smithay::delegate_drm_syncobj!(State);
delegate_seat!(State);
smithay::delegate_tablet_manager!(State);
delegate_data_device!(State);
delegate_primary_selection!(State);
delegate_output!(State);
delegate_xdg_shell!(State);
delegate_layer_shell!(State);
delegate_xdg_decoration!(State);
delegate_viewporter!(State);
smithay::delegate_tearing_control!(State);
delegate_presentation!(State);
delegate_xdg_activation!(State);
delegate_fractional_scale!(State);
delegate_cursor_shape!(State);
delegate_single_pixel_buffer!(State);
smithay::delegate_pointer_gestures!(State);

// xdg-toplevel-icon-v1: read at the toplevel's commit (State::toplevel_icon_commit).
impl smithay::wayland::xdg_toplevel_icon::XdgToplevelIconHandler for State {}
smithay::delegate_xdg_toplevel_icon!(State);

// ── security-context-v1 ─────────────────────────────────────────────────
// A sandbox (Flatpak's, any other) hands its app a socket of its own; every
// client that connects through it is marked with the context (ClientState::
// security), so it never sees the privileged globals (users::trusted,
// users::unsandboxed) nor a plugin's unless opened (proto_global_sandboxed).
impl smithay::wayland::security_context::SecurityContextHandler for State {
    fn context_created(
        &mut self,
        source: smithay::wayland::security_context::SecurityContextListenerSource,
        context: smithay::wayland::security_context::SecurityContext,
    ) {
        tracing::info!(
            "security context: {} {} {}",
            context.sandbox_engine.as_deref().unwrap_or("?"),
            context.app_id.as_deref().unwrap_or("?"),
            context.instance_id.as_deref().unwrap_or("")
        );
        let res = self.loop_handle.insert_source(source, move |stream, _, state: &mut State| {
            state.accept_client_in(stream, Some(context.clone()));
        });
        if let Err(err) = res {
            tracing::warn!("security context listener: {err}");
        }
    }
}
smithay::delegate_security_context!(State);
