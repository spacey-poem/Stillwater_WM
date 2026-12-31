use std::ffi::OsString;
use std::os::unix::process::CommandExt;
use std::process::Command;
use std::time::{Duration, Instant};

use smithay::backend::renderer::gles::GlesRenderer;
use smithay::desktop::{layer_map_for_output, PopupManager, WindowSurfaceType};
use smithay::input::keyboard::XkbConfig;
use smithay::input::pointer::{CursorImageStatus, PointerHandle};
use smithay::input::{Seat, SeatState};
use smithay::output::Output;
use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, LoopHandle, LoopSignal, Mode, PostAction};
use smithay::reexports::wayland_server::backend::{ClientData, ClientId, DisconnectReason};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{Display, DisplayHandle};
use smithay::utils::{Clock, Logical, Monotonic, Point, Rectangle};
use smithay::wayland::compositor::{CompositorClientState, CompositorState};
use smithay::wayland::cursor_shape::CursorShapeManagerState;
use smithay::wayland::dmabuf::{DmabufGlobal, DmabufState};
use smithay::wayland::fractional_scale::FractionalScaleManagerState;
use smithay::wayland::output::OutputManagerState;
use smithay::wayland::presentation::PresentationState;
use smithay::wayland::selection::data_device::DataDeviceState;
use smithay::wayland::selection::primary_selection::PrimarySelectionState;
use smithay::wayland::shell::wlr_layer::WlrLayerShellState;
use smithay::wayland::shell::xdg::decoration::XdgDecorationState;
use smithay::wayland::shell::xdg::XdgShellState;
use smithay::wayland::shm::ShmState;
use smithay::wayland::single_pixel_buffer::SinglePixelBufferState;
use smithay::wayland::socket::ListeningSocketSource;
use smithay::wayland::viewporter::ViewporterState;
use smithay::wayland::xdg_activation::XdgActivationState;

use crate::config::Config;
use crate::cursor::Cursors;
use crate::ipc::IpcServer;
use crate::render::Fx;
use crate::stats::StatsCollector;
use crate::wm::Wm;

pub enum Backend {
    Winit(crate::backend::winit::WinitData),
    Udev(crate::backend::udev::UdevData),
    Headless(crate::backend::headless::HeadlessData),
    /// Before the backend is up.
    None,
}

impl Backend {
    pub fn renderer(&mut self) -> Option<&mut GlesRenderer> {
        match self {
            Backend::Winit(w) => Some(w.backend.renderer()),
            Backend::Udev(u) => u.renderer.as_mut(),
            Backend::Headless(h) => Some(&mut h.renderer),
            Backend::None => None,
        }
    }
}

pub struct DndIcon {
    pub surface: WlSurface,
    pub offset: Point<i32, Logical>,
}

#[allow(dead_code)] // protocol states are held for their globals
pub struct State {
    pub display_handle: DisplayHandle,
    pub loop_handle: LoopHandle<'static, State>,
    pub loop_signal: LoopSignal,
    pub socket_name: OsString,
    pub clock: Clock<Monotonic>,
    pub start: Instant,
    pub config: Config,

    pub compositor_state: CompositorState,
    pub xdg_shell_state: XdgShellState,
    pub layer_shell_state: WlrLayerShellState,
    pub shm_state: ShmState,
    pub dmabuf_state: DmabufState,
    pub dmabuf_global: Option<DmabufGlobal>,
    /// linux-drm-syncobj-v1 (explicit sync), when the GPU supports
    /// syncobj eventfds; set by the backend that opens the device.
    pub syncobj_state: Option<smithay::wayland::drm_syncobj::DrmSyncobjState>,
    pub output_manager_state: OutputManagerState,
    pub seat_state: SeatState<State>,
    pub data_device_state: DataDeviceState,
    pub primary_selection_state: PrimarySelectionState,
    pub xdg_decoration_state: XdgDecorationState,
    pub viewporter_state: ViewporterState,
    pub presentation_state: PresentationState,
    pub xdg_activation_state: XdgActivationState,
    pub fractional_scale_state: FractionalScaleManagerState,
    pub cursor_shape_state: CursorShapeManagerState,
    pub single_pixel_buffer_state: SinglePixelBufferState,
    pub popups: PopupManager,

    pub seat: Seat<State>,
    pub pointer: PointerHandle<State>,
    pub cursor_status: CursorImageStatus,
    /// The plugin asked for no pointer picture (ms_host.cursor_hide).
    pub cursor_hidden: bool,
    /// The plugin's named cursor over everything (ms_host.cursor_named);
    /// cursor_hidden wins over it.
    pub cursor_named: Option<CursorImageStatus>,
    pub cursors: Cursors,
    pub dnd_icon: Option<DndIcon>,
    pub dnd_on: bool,
    /// The plugin's own drag in flight, and the drop-target node a drag is over (dnd.rs).
    pub plugin_drag: Option<crate::dnd::PluginDrag>,
    pub drop_over: Option<crate::dnd::DropOver>,
    /// What the interface last said of a drag over that node: the node, the type's index, the action.
    pub drop_answer: Option<(u64, u32, u32)>,
    pub plugin_drag_serial: u64,
    /// Keys whose press we swallowed (a binding), so their release is too.
    pub suppressed_keys: Vec<u32>,
    /// A press the plugin holds back (key_hold): not yet seen by the client.
    pub held_key: Option<crate::input::HeldKey>,
    /// Set by key_hold() while the plugin's key hook runs.
    pub hold_requested: bool,
    /// key_hold_end() from inside the key hook: done once the hook returns,
    /// so the held press lands before the key being handled.
    pub hold_end_pending: Option<bool>,
    pub in_key_hook: bool,
    /// Which keys the interface layer may want, and the ones waiting for its answer (key_rules.rs).
    pub key_rules: crate::key_rules::KeyRules,
    /// The other questions to it, and what waits for their answers (asks.rs).
    pub asks: crate::asks::Asks,
    /// The character the key in the hook types with the modifiers applied (plugin.h key_char).
    pub hook_char: u32,
    /// Double-tap-and-hold sentence gestures (Backspace, Left, Right) state.
    pub gesture: crate::input::SentenceGestureState,

    /// Every connected output, the main one first (outputs_changed).
    pub outputs: Vec<Output>,
    /// OutputMeta ids by connector name, kept for the compositor's life.
    pub output_ids: std::collections::HashMap<String, u32>,
    pub wm: Wm,
    pub fx: Fx,
    pub ipc: IpcServer,
    pub stats: StatsCollector,
    pub backend: Backend,

    /// Something changed since the last frame.
    pub needs_redraw: bool,
    /// Only the pointer moved (or its image changed) since the last frame:
    /// a frame swaps the cursor into the last one if the scene is the same
    /// (render::compose, `FrameInput::cursor_only`).
    pub cursor_moved: bool,
    /// The frame being drawn is for the pointer alone (set where a backend
    /// decides to draw, from the two flags above).
    pub cursor_only_frame: bool,
    /// Surface commits since `commits_since` (`msg commits`): per committer
    /// (a window's app id, a layer's namespace) all of them and those that
    /// asked for a frame.
    pub commit_counts: std::collections::HashMap<String, (u32, u32)>,
    pub commits_since: std::time::Instant,
    /// Monitors with no screen, made over the IPC (backend/virtual_output.rs);
    /// they are in `outputs` too.
    pub virtual_outputs: Vec<crate::backend::virtual_output::VirtualOutput>,
    /// The main monitor's setup as last seen (what stands in for it copies).
    pub last_main: Option<crate::backend::virtual_output::Setup>,
    /// Root surfaces that committed on screen since the last frame went
    /// out. A frame that drew nothing answers only these (udev's idle
    /// timer), so it doesn't hand early callbacks to everything else.
    pub frame_waiters: Vec<smithay::reexports::wayland_server::protocol::wl_surface::WlSurface>,
    pub swipe: crate::gestures::SwipeState,
    pub last_tick: Instant,
    /// Something moved at the last tick (else the next one starts a motion).
    pub was_moving: bool,
    /// Each mapped layer surface's keyboard interactivity at its last commit.
    pub layer_kbi: std::collections::HashMap<smithay::reexports::wayland_server::backend::ObjectId, smithay::wayland::shell::wlr_layer::KeyboardInteractivity>,
    pub shell_child: Option<std::process::Child>,
    /// The interface layer (a hot-reloaded C ABI library).
    pub plugin: crate::plugin::PluginHost,
    /// The desks of those signed in who aren't on screen, by account (desks.rs); when all were last looked
    /// after; whether one of them is swapped in just now; and GL names left by one that went.
    pub desks: std::collections::HashMap<u32, crate::desks::Desk>,
    pub desks_looked: Instant,
    pub desk_pics: crate::desk_pictures::DeskPictures,
    pub desk_away: bool,
    pub gl_leftovers: (Vec<u32>, Vec<u64>),
    /// The standard protocols beyond the basics (protocols.rs).
    pub protocols: crate::protocols::Protocols,
    /// Where a locked pointer asked to reappear (pointer-constraints hint,
    /// relative to the locking surface).
    pub pointer_hint: Option<Point<f64, Logical>>,
    /// The pointer is locked to this surface (a game, a VM); with the
    /// window's last screen box, for where the cursor comes back.
    pub pointer_lock: Option<(WlSurface, Rectangle<i32, Logical>)>,
    /// wlr-screencopy: copies waiting for their output's next frame.
    pub screencopy: crate::screencopy::Screencopy,
    /// wlr-output-power-management: outputs switched off.
    pub output_power: crate::output_power::OutputPower,
    /// Mouse and touchpad settings (plugin input_config).
    pub input_cfg: crate::input::InputConfig,
    /// Sticky modifiers and modifier double taps (ms_host.key_modes; sticky.rs).
    pub sticky: crate::sticky::Sticky,
    /// What the Caps Lock key is (ms_caps_key), and what its press became (its release follows it).
    pub caps_key: u32,
    /// Per-key debounce window in ms (ms_key_modes.debounce_ms; 0 = off).
    pub key_debounce_ms: u32,
    /// Last physical release timestamp (ms) per raw keycode, for key debouncing.
    pub key_last_release: std::collections::HashMap<u32, u32>,
    /// Raw keycodes whose press was dropped by debounce (so their matching release is dropped too).
    pub debounced_keys: Vec<u32>,
    /// Last physical release timestamp (ms) per mouse button code, for button debouncing.
    pub button_last_release: std::collections::HashMap<u32, u32>,
    /// Mouse button codes whose press was dropped by debounce.
    pub debounced_buttons: Vec<u32>,
    /// Last scroll wheel direction (-1, 0, +1) and timestamp (ms) for [vertical, horizontal].
    pub wheel_last: [(i8, u32); 2],
    /// Game mode (ms_key_modes.game): a key goes to the plugin (its workspace keys), else to
    /// the client; the core's own bindings and the sentence gestures stay out, VT switching stays.
    pub game_keys: bool,
    /// Touchscreens (touch.rs).
    pub touch: crate::touch::Touch,
    pub fields: crate::text_field::Fields,
    pub pen: crate::pen::Pen,
    pub caps_down: Option<Option<u32>>,
    /// Input from a remote desktop session (ms_host.remote_input).
    pub remote: crate::remote_input::Remote,
    /// The on-screen keyboard's part of the core (osk.rs).
    pub osk: crate::osk::Osk,
    /// The switches that tell a machine is folded as a tablet, by device: folded or not.
    pub folds: std::collections::HashMap<String, bool>,
    /// Input that is the overlay's alone (ms_host.secure_input).
    pub secure: crate::secure_input::SecureInput,
    /// Scroll capture's damage watches (window_probe.rs).
    pub probe: crate::window_probe::WindowProbe,
    /// Input for a window the person isn't in (window_apart.rs).
    pub apart: crate::window_apart::WindowApart,
    /// Something holds the pointer: as of the loop's last turn (ms_now.input; asking takes the pointer's lock).
    pub pointer_held: bool,
    /// The latched mask last told to the plugin (MS_KEY_LATCHED).
    pub sticky_told: u32,
    /// The primary output's picture level for the plugin (luminance_watch).
    pub luminance: crate::luminance::Luminance,
    /// The plugin took the gesture in progress (its begin): the rest of it
    /// goes to the plugin, not to the core or the clients.
    pub plugin_gesture_kind: Option<u32>,
    /// Per-monitor color adjustment state (loaded from monitors.json).
    pub monitor_colors: std::collections::HashMap<String, MonitorColorState>,
    /// Variable refresh, by output name.
    pub vrr: std::collections::HashMap<String, crate::vrr::Vrr>,
    /// Tearing, likewise.
    pub tear: std::collections::HashMap<String, crate::tear::Tear>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MonitorColorState {
    pub temperature_k: i32,
    pub contrast_pct: i32,
    pub gamma_pct: i32,
    pub invert: bool,
    /// Through the CRTC's colour matrix (CTM); 100 = none.
    pub saturation_pct: i32,
}

impl Default for MonitorColorState {
    fn default() -> Self {
        Self {
            temperature_k: 6500,
            contrast_pct: 100,
            gamma_pct: 100,
            invert: false,
            saturation_pct: 100,
        }
    }
}

#[derive(Default)]
pub struct ClientState {
    pub compositor_state: CompositorClientState,
    /// The client process (SO_PEERCRED), 0 if unknown: who may see a
    /// restricted plugin global.
    pub pid: u32,
    /// Its account (SO_PEERCRED, or MYSHELL_TEST_UID in test runs): whose
    /// screen it belongs to (users.rs).
    pub uid: u32,
    /// Set when it came in through a security-context-v1 listener (Flatpak
    /// and other sandboxes): it never sees the privileged globals
    /// (users::trusted) or a plugin's, unless the plugin opened them.
    pub security: Option<smithay::wayland::security_context::SecurityContext>,
    /// Its executable when it connected (users::capture_mode), and whether
    /// that came from the exe link (else from its own argv[0]).
    pub exe: Option<std::path::PathBuf>,
    pub exe_verified: bool,
}

/// The pid and uid at the other end of a Unix socket (0 if unknown).
pub fn peer_cred(stream: &std::os::unix::net::UnixStream) -> (u32, u32) {
    use std::os::fd::AsRawFd;
    let mut cred = libc::ucred { pid: 0, uid: 0, gid: 0 };
    let mut len = std::mem::size_of::<libc::ucred>() as libc::socklen_t;
    // Safety: a valid fd and a correctly sized out-parameter.
    let rc = unsafe {
        libc::getsockopt(stream.as_raw_fd(), libc::SOL_SOCKET, libc::SO_PEERCRED, &mut cred as *mut _ as *mut libc::c_void, &mut len)
    };
    if rc == 0 { (cred.pid.max(0) as u32, cred.uid) } else { (0, crate::users::primary_uid()) }
}

impl ClientData for ClientState {
    fn initialized(&self, _client_id: ClientId) {}
    fn disconnected(&self, _client_id: ClientId, _reason: DisconnectReason) {}
}

impl State {
    pub fn new(display: Display<State>, loop_handle: LoopHandle<'static, State>, loop_signal: LoopSignal, config: Config) -> State {
        let dh = display.handle();
        let clock = Clock::new();

        let compositor_state = CompositorState::new::<State>(&dh);
        let xdg_shell_state = XdgShellState::new::<State>(&dh);
        let layer_shell_state = WlrLayerShellState::new_with_filter::<State, _>(&dh, crate::users::unsandboxed);
        let shm_state = ShmState::new::<State>(&dh, vec![]);
        let output_manager_state = OutputManagerState::new_with_xdg_output::<State>(&dh);
        let mut seat_state = SeatState::new();
        let data_device_state = DataDeviceState::new::<State>(&dh);
        let primary_selection_state = PrimarySelectionState::new::<State>(&dh);
        let xdg_decoration_state = XdgDecorationState::new::<State>(&dh);
        let viewporter_state = ViewporterState::new::<State>(&dh);
        smithay::wayland::tearing_control::TearingControlState::new::<State>(&dh);
        let presentation_state = PresentationState::new::<State>(&dh, clock.id() as u32);
        let xdg_activation_state = XdgActivationState::new::<State>(&dh);
        let fractional_scale_state = FractionalScaleManagerState::new::<State>(&dh);
        let cursor_shape_state = CursorShapeManagerState::new::<State>(&dh);
        let single_pixel_buffer_state = SinglePixelBufferState::new::<State>(&dh);
        smithay::wayland::pointer_gestures::PointerGesturesState::new::<State>(&dh);
        // security-context-v1: sandboxes (Flatpak) hand their clients a socket
        // of their own; never offered to a sandboxed client itself.
        smithay::wayland::security_context::SecurityContextState::new::<State, _>(&dh, crate::users::trusted);
        // Windows' own icons (the global lives on with the display)
        let mut toplevel_icons = smithay::wayland::xdg_toplevel_icon::XdgToplevelIconManager::new::<State>(&dh);
        for size in [32, 48, 64, 128, 256] {
            toplevel_icons.add_icon_size(size);
        }

        crate::touch_areas::create_global(&dh);
        smithay::wayland::tablet_manager::TabletManagerState::new::<State>(&dh);
        let mut seat: Seat<State> = seat_state.new_wl_seat(&dh, "seat0");
        let kb = &config.keyboard;
        let (layout, variant) = kb.effective_layout();
        tracing::info!("keymap: layout {:?} variant {:?}", layout, variant);
        let xkb = XkbConfig {
            layout: &layout,
            variant: &variant,
            options: if kb.options.is_empty() { None } else { Some(kb.options.clone()) },
            ..Default::default()
        };
        if let Err(err) = seat.add_keyboard(xkb, kb.repeat_delay, kb.repeat_rate) {
            tracing::warn!("keymap failed ({err:?}); falling back to the default");
            seat.add_keyboard(XkbConfig::default(), kb.repeat_delay, kb.repeat_rate).expect("default keymap");
        }
        let pointer = seat.add_pointer();

        let socket = ListeningSocketSource::new_auto().expect("wayland socket");
        let socket_name = socket.socket_name().to_os_string();
        loop_handle
            .insert_source(socket, |stream, _, state: &mut State| {
                state.accept_client(stream);
            })
            .expect("socket source");
        loop_handle
            .insert_source(Generic::new(display, Interest::READ, Mode::Level), |_, display, state: &mut State| {
                // Safety: the display is not dropped while the source lives.
                unsafe {
                    display.get_mut().dispatch_clients(state).unwrap();
                }
                Ok(PostAction::Continue)
            })
            .expect("display source");

        let protocols = crate::protocols::Protocols::new(&dh, &loop_handle, &primary_selection_state);
        let dh_for_screencopy = dh.clone();
        let ipc = IpcServer::new(&socket_name.to_string_lossy(), &loop_handle);
        let wm = Wm::new(
            config.workspaces,
            config.gaps,
            config.corner_radius as f32,
            config.motion_style,
            config.effects,
            config.tuning(),
        );
        let mut wm = wm;
        wm.vertical = !config.workspace_axis.eq_ignore_ascii_case("horizontal");

        State {
            display_handle: dh,
            loop_handle,
            loop_signal,
            socket_name,
            clock,
            start: Instant::now(),
            compositor_state,
            xdg_shell_state,
            layer_shell_state,
            shm_state,
            dmabuf_state: DmabufState::new(),
            dmabuf_global: None,
            syncobj_state: None,
            output_manager_state,
            seat_state,
            data_device_state,
            primary_selection_state,
            xdg_decoration_state,
            viewporter_state,
            presentation_state,
            xdg_activation_state,
            fractional_scale_state,
            cursor_shape_state,
            single_pixel_buffer_state,
            popups: PopupManager::default(),
            seat,
            pointer,
            cursor_status: CursorImageStatus::default_named(),
            cursor_hidden: false,
            cursor_named: None,
            cursors: Cursors::load(),
            dnd_icon: None,
            dnd_on: false,
            plugin_drag: None,
            drop_over: None,
            drop_answer: None,
            plugin_drag_serial: 0,
            suppressed_keys: Vec::new(),
            held_key: None,
            hold_requested: false,
            hold_end_pending: None,
            in_key_hook: false,
            key_rules: Default::default(),
            asks: Default::default(),
            hook_char: 0,
            gesture: crate::input::SentenceGestureState::default(),
            outputs: Vec::new(),
            output_ids: std::collections::HashMap::new(),
            wm,
            fx: Fx::new(&config),
            ipc,
            stats: StatsCollector::new(config.stats_log_secs),
            backend: Backend::None,
            needs_redraw: true,
            cursor_moved: false,
            cursor_only_frame: false,
            commit_counts: Default::default(),
            commits_since: std::time::Instant::now(),
            virtual_outputs: Vec::new(),
            last_main: None,
            frame_waiters: Vec::new(),
            swipe: Default::default(),
            last_tick: Instant::now(),
            was_moving: false,
            layer_kbi: std::collections::HashMap::new(),
            shell_child: None,
            plugin: crate::plugin::PluginHost::new(config.plugin_path()),
            desks: Default::default(),
            desks_looked: Instant::now(),
            desk_pics: Default::default(),
            desk_away: false,
            gl_leftovers: Default::default(),
            protocols,
            pointer_hint: None,
            pointer_lock: None,
            screencopy: crate::screencopy::Screencopy::new(&dh_for_screencopy),
            output_power: crate::output_power::OutputPower::new(&dh_for_screencopy),
            input_cfg: crate::input::InputConfig::default(),
            sticky: Default::default(),
            caps_key: 0,
            key_debounce_ms: 0,
            key_last_release: std::collections::HashMap::new(),
            debounced_keys: Vec::new(),
            button_last_release: std::collections::HashMap::new(),
            debounced_buttons: Vec::new(),
            wheel_last: [(0, 0); 2],
            game_keys: false,
            touch: Default::default(),
            fields: Default::default(),
            pen: Default::default(),
            caps_down: None,
            remote: Default::default(),
            osk: Default::default(),
            folds: Default::default(),
            probe: Default::default(),
            apart: Default::default(),
            pointer_held: false,
            sticky_told: 0,
            secure: Default::default(),
            luminance: crate::luminance::Luminance::default(),
            plugin_gesture_kind: None,
            vrr: Default::default(),
            tear: Default::default(),
            monitor_colors: crate::config::load_persisted_monitors()
                .into_iter()
                .map(|(k, v)| {
                    (
                        k,
                        MonitorColorState {
                            temperature_k: v.color_temperature_k.unwrap_or(6500).clamp(1000, 6500),
                            contrast_pct: v.contrast_pct.unwrap_or(100).clamp(50, 150),
                            gamma_pct: v.gamma_pct.unwrap_or(100).clamp(50, 200),
                            invert: v.invert_colors.unwrap_or(false),
                            saturation_pct: v.saturation_pct.unwrap_or(100).clamp(0, 200),
                        },
                    )
                })
                .collect(),
            config,
        }
    }

    pub fn primary_output(&self) -> Option<&Output> {
        self.outputs.first()
    }

    /// Which of the connected outputs is the main one: the one the
    /// Settings made so, else the built-in panel, else the first.
    fn pick_primary(&self, persisted: &std::collections::HashMap<String, crate::config::PersistedMonitor>) -> Option<usize> {
        if self.outputs.is_empty() {
            return None;
        }
        let chosen = self.outputs.iter().position(|o| persisted.get(&o.name()).and_then(|p| p.primary) == Some(true));
        let builtin = || {
            self.outputs.iter().position(|o| {
                let n = o.name();
                n.starts_with("eDP") || n.starts_with("LVDS") || n.starts_with("DSI")
            })
        };
        // A virtual output only when there's no real one.
        let real = || self.outputs.iter().position(|o| !self.is_virtual_output(o));
        Some(chosen.or_else(builtin).or_else(real).unwrap_or(0))
    }

    /// SET_MONITOR_POSITION: its top-left relative to the main output's.
    pub fn set_monitor_position(&mut self, name: &str, x: i32, y: i32) -> Result<(), String> {
        if !self.outputs.iter().any(|o| o.name() == name) {
            return Err(format!("unknown monitor: {name}"));
        }
        let mut persisted = crate::config::load_persisted_monitors();
        let entry = persisted.entry(name.to_string()).or_default();
        entry.x = Some(x);
        entry.y = Some(y);
        crate::config::save_persisted_monitors(&persisted);
        self.outputs_changed();
        Ok(())
    }

    /// SET_MONITOR_PRIMARY: the main output from now on.
    pub fn set_monitor_primary(&mut self, name: &str) -> Result<(), String> {
        if !self.outputs.iter().any(|o| o.name() == name) {
            return Err(format!("unknown monitor: {name}"));
        }
        let mut persisted = crate::config::load_persisted_monitors();
        // Positions are relative to the main output: re-expressed against
        // the new one, so nothing moves in the layout.
        let origin = self.outputs.iter().find(|o| o.name() == name).map(|o| o.current_location()).unwrap_or_default();
        for o in &self.outputs {
            let e = persisted.entry(o.name()).or_default();
            let loc = o.current_location() - origin;
            e.x = Some(loc.x);
            e.y = Some(loc.y);
        }
        for (n, e) in persisted.iter_mut() {
            e.primary = if n == name { Some(true) } else { None };
        }
        crate::config::save_persisted_monitors(&persisted);
        self.outputs_changed();
        let scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        self.wm.tuning.scale = scale as f32;
        self.ipc.broadcast_config(&self.wm);
        Ok(())
    }

    /// SET_MONITOR_MAX_WINDOWS: a monitor's tile limit, the main one's too (the plugin reads it; within what fits).
    pub fn set_monitor_max_windows(&mut self, name: &str, max_windows: u32) -> Result<(), String> {
        if !self.outputs.iter().any(|o| o.name() == name) {
            return Err(format!("unknown monitor: {name}"));
        }
        let mut persisted = crate::config::load_persisted_monitors();
        persisted.entry(name.to_string()).or_default().max_windows = (max_windows > 0).then_some(max_windows.min(16));
        crate::config::save_persisted_monitors(&persisted);
        self.outputs_changed();
        Ok(())
    }

    pub fn output_geometry(&self, output: &Output) -> Rectangle<i32, Logical> {
        let loc = output.current_location();
        let size = output
            .current_mode()
            .map(|m| {
                output
                    .current_transform()
                    .transform_size(m.size)
                    .to_f64()
                    .to_logical(output.current_scale().fractional_scale())
                    .to_i32_round()
            })
            .unwrap_or_default();
        Rectangle::new(loc, size)
    }

    /// The output layout changed: the main output first and at 0,0, the
    /// others where the Settings' arrangement put them (else in a row to
    /// its right, as is one that would overlap another); the window
    /// manager's list of them; then the shell's zones and the tiling.
    pub fn outputs_changed(&mut self) {
        self.sync_stand_in();
        let persisted = crate::config::load_persisted_monitors();
        if let Some(i) = self.pick_primary(&persisted) {
            let o = self.outputs.remove(i);
            self.outputs.insert(0, o);
        }
        self.remember_main();
        let mut placed: Vec<Rectangle<i32, Logical>> = Vec::new();
        for (i, o) in self.outputs.iter().enumerate() {
            let size = self.output_geometry(o).size;
            let saved = persisted.get(&o.name()).and_then(|p| Some((p.x?, p.y?)));
            let fits = |loc: (i32, i32)| !placed.iter().any(|r| r.overlaps(Rectangle::new(loc.into(), size)));
            let loc = match saved {
                _ if i == 0 => (0, 0),
                Some(loc) if fits(loc) => loc,
                _ => (placed.iter().map(|r| r.loc.x + r.size.w).max().unwrap_or(0), 0),
            };
            o.change_current_state(None, None, None, Some(loc.into()));
            placed.push(Rectangle::new(loc.into(), size));
        }
        let mut metas = Vec::with_capacity(self.outputs.len());
        for (i, o) in self.outputs.iter().enumerate() {
            let name = o.name();
            let next = self.output_ids.len() as u32 + 1;
            let id = *self.output_ids.entry(name.clone()).or_insert(next);
            metas.push(crate::wm::OutputMeta {
                id,
                rect: self.output_geometry(o),
                scale: o.current_scale().fractional_scale(),
                refresh_mhz: o.current_mode().map_or(0, |m| m.refresh as u32),
                primary: i == 0,
                max_windows: persisted.get(&name).and_then(|p| p.max_windows).unwrap_or(0),
                name,
            });
        }
        if self.wm.outputs != metas {
            self.wm.outputs = metas;
            // Windows on an output that went (or became the main one) are
            // drawn on the main one until the plugin re-homes them: tell
            // their surfaces.
            let ids: Vec<u64> = self.wm.wins.iter().filter(|w| w.output != 0).map(|w| w.id).collect();
            for id in ids {
                self.window_output_changed(id);
            }
        }
        for o in self.outputs.clone() {
            layer_map_for_output(&o).arrange();
        }
        self.update_usable_area();
        self.lock_resize();
        self.needs_redraw = true;
    }

    /// The primary output minus its layer surfaces' exclusive zones.
    pub fn update_usable_area(&mut self) {
        let Some(out) = self.primary_output().cloned() else { return };
        let geo = self.output_geometry(&out);
        let mut map = layer_map_for_output(&out);
        map.arrange();
        let zone = map.non_exclusive_zone();
        drop(map);
        // Less the on-screen keyboard's room, counted from there (osk.rs).
        let whole = geo;
        let left = self.wm.inset_of(Rectangle::from_size(whole.size));
        let geo = Rectangle::new(whole.loc, left.size);
        let mut zone = zone.intersection(left).unwrap_or(left);
        zone.loc -= left.loc;
        // And what the interface layer keeps clear (top, right, bottom, left).
        let [t, r, b, l] = self.wm.reserved;
        zone.loc.x += l;
        zone.loc.y += t;
        zone.size.w = (zone.size.w - l - r).max(1);
        zone.size.h = (zone.size.h - t - b).max(1);
        let changed = self.wm.output != geo || self.wm.usable != zone;
        self.wm.output = geo;
        self.wm.scale = out.current_scale().fractional_scale();
        self.wm.usable = zone;
        if changed {
            self.wm.relayout();
            self.fx.output_changed();
            self.ipc.broadcast(&crate::ipc::IpcServer::output_event(&self.wm));
        }
    }

    /// Run a command line detached from the compositor; its pid.
    pub fn spawn(&self, command: &str) -> Option<u32> {
        let mut child = self.spawn_child(command)?;
        let pid = child.id();
        // Reap it in the background.
        std::thread::spawn(move || {
            let _ = child.wait();
        });
        Some(pid)
    }

    /// `sh -c command` in the session's environment, in its own session
    /// (it outlives us and gets no signals of ours); the caller reaps it.
    pub fn spawn_child(&self, command: &str) -> Option<std::process::Child> {
        self.spawn_child_io(command, false)
    }

    /// spawn_child, with a pipe on its stdin when `stdin_pipe` (a recording's encoder:
    /// record.rs writes the frames to it; our end is close-on-exec, so the encoder
    /// sees the end when we close it).
    pub fn spawn_child_io(&self, command: &str, stdin_pipe: bool) -> Option<std::process::Child> {
        let command = command.trim();
        if command.is_empty() {
            return None;
        }
        tracing::info!("spawn: {command}");
        let mut cmd = Command::new("/bin/sh");
        cmd.arg("-c").arg(command);
        cmd.env("WAYLAND_DISPLAY", &self.socket_name);
        cmd.env(stillwater_common::ipc::SOCKET_ENV, self.ipc.path());
        // DISPLAY is passed on: main() removes the one we started with and sets only
        // xwayland-satellite's, so it is always ours (X11-only apps need it).
        if stdin_pipe {
            cmd.stdin(std::process::Stdio::piped());
        }
        // Its own session, so it outlives us and gets no signals of ours.
        unsafe {
            cmd.pre_exec(|| {
                libc::setsid();
                Ok(())
            });
        }
        match cmd.spawn() {
            Ok(child) => Some(child),
            Err(err) => {
                tracing::warn!("spawn {command:?} failed: {err}");
                None
            }
        }
    }

    /// The surface under a point (global logical), and where its origin is.
    pub fn surface_under(&self, pos: Point<f64, Logical>) -> Option<(WlSurface, Point<f64, Logical>)> {
        if self.secure.pointer() && !self.wm.locked {
            return None; // a modal card has the pointer, on every monitor
        }
        self.under(pos, &std::cell::Cell::new(0))
    }

    /// The plugin node that catches the pointer at a point (global logical), 0 if none does.
    pub fn node_under(&self, pos: Point<f64, Logical>) -> u64 {
        let node = std::cell::Cell::new(0);
        self.under(pos, &node);
        node.get()
    }

    /// surface_under(), and in `node` the catching node that stopped the search.
    fn under(&self, pos: Point<f64, Logical>, node: &std::cell::Cell<u64>) -> Option<(WlSurface, Point<f64, Logical>)> {
        let out = self.outputs.iter().find(|o| self.output_geometry(o).to_f64().contains(pos))?;
        let og = self.output_geometry(out);
        let local = pos - og.loc.to_f64();
        if self.wm.locked {
            let s = self.lock_surface_for(out)?;
            return smithay::desktop::utils::under_from_surface_tree(&s, local, (0, 0), WindowSurfaceType::ALL)
                .map(|(s, p)| (s, p.to_f64() + og.loc.to_f64()));
        }
        let is_primary = self.primary_output() == Some(out);
        // Zoomed out is the main output's: an extra output's windows work on.
        let in_overview = is_primary && self.wm.overview_progress() >= 0.01;
        // Topmost first, by the same scene the frame is drawn from.
        let scene = crate::scene::build(&self.wm, &self.fx.shadow_cfg, out, is_primary);
        for e in scene.iter().rev() {
            if e.passthrough {
                continue;
            }
            match &e.what {
                // Zoomed out, the desktop is a picture in the view (the
                // original's overview): only the shell's surfaces over it work.
                crate::scene::What::Layer { .. } if in_overview && e.desktop => {}
                crate::scene::What::Layer { surface, geo, .. } => {
                    if let Some((s, p)) = surface.surface_under(local - geo.loc.to_f64(), WindowSurfaceType::ALL) {
                        return Some((s, (p + geo.loc).to_f64() + og.loc.to_f64()));
                    }
                }
                // A node that catches the pointer (a decoration's bar):
                // no client gets it; the plugin sees it through pointer/button.
                crate::scene::What::Node(id) => {
                    let Some(n) = self.wm.nodes.get(id).filter(|n| n.catch_pointer) else { continue };
                    let r = e.rect;
                    // A reveal: only where the box has grown to.
                    let shown = e.content_clip.is_none_or(|(c, _)| {
                        let b = e.outline.map_or(c, |o| o.bounds(c));
                        local.x >= b[0] as f64 && local.y >= b[1] as f64 && local.x < (b[0] + b[2]) as f64 && local.y < (b[1] + b[3]) as f64
                    });
                    if shown && local.x >= r[0] as f64 && local.y >= r[1] as f64 && local.x < (r[0] + r[2]) as f64 && local.y < (r[1] + r[3]) as f64 {
                        // Only where its targets are, when it says (catch_rects, node-local px).
                        let (lx, ly) = (local.x as f32 - r[0] as f32, local.y as f32 - r[1] as f32);
                        let hit = n.catch_rects.as_ref().is_none_or(|rs| rs.iter().any(|c| lx >= c[0] && ly >= c[1] && lx < c[0] + c[2] && ly < c[1] + c[3]));
                        if hit {
                            node.set(*id);
                            return None;
                        }
                    }
                }
                crate::scene::What::Window(id) if !in_overview => {
                    let Some(w) = self.wm.get(*id) else { continue };
                    if w.minimized {
                        continue;
                    }
                    let geo = w.window.geometry();
                    // Smaller than the screen it fills: the point as if it weren't scaled up.
                    let resting = e.band == crate::scene::BAND_FULLSCREEN;
                    let at_real = if resting && geo.size.w > 0 && geo.size.h > 0 && e.rect[2] > 0.0 && e.rect[3] > 0.0 {
                        let k = (e.rect[2] as f64 / geo.size.w as f64, e.rect[3] as f64 / geo.size.h as f64);
                        let at = |v: f64, o: f32, k: f64| if (k - 1.0).abs() < 1e-4 { v } else { o as f64 + (v - o as f64) / k };
                        Point::from((at(local.x, e.rect[0], k.0), at(local.y, e.rect[1], k.1)))
                    } else {
                        local
                    };
                    // Surface origin, screen space (at rest the rect is the real size).
                    let origin = Point::<f64, Logical>::from((e.rect[0] as f64, e.rect[1] as f64)) - geo.loc.to_f64();
                    let rel = at_real - origin;
                    let og_loc = og.loc.to_f64() + (local - at_real);
                    // Popups reach past the window; the rest is cropped to
                    // its declared geometry, as the original's subsurface
                    // clip did: a CSD client's shadow margin (its resize
                    // zone) never gets the pointer, so no resize cursors.
                    if let Some((s, p)) = w.window.surface_under(rel, WindowSurfaceType::POPUP) {
                        return Some((s, p.to_f64() + origin + og_loc));
                    }
                    let r = e.rect;
                    let inside = local.x >= r[0] as f64 && local.y >= r[1] as f64 && local.x < (r[0] + r[2]) as f64 && local.y < (r[1] + r[3]) as f64;
                    if !inside {
                        if resting {
                            return None; // the black beside it: what it covers isn't there
                        }
                        continue;
                    }
                    if let Some((s, p)) = w.window.surface_under(rel, WindowSurfaceType::TOPLEVEL | WindowSurfaceType::SUBSURFACE) {
                        return Some((s, p.to_f64() + origin + og_loc));
                    }
                }
                _ => {}
            }
        }
        None
    }

    /// The window (if any) at a point on the primary output.
    pub fn window_at(&self, pos: Point<f64, Logical>) -> Option<u64> {
        let out = self.primary_output()?;
        let local = pos - self.output_geometry(out).loc.to_f64();
        if self.wm.overview_progress() > 0.01 {
            for w in self.wm.wins.iter().rev() {
                let Some((r, _)) = self.wm.window_screen_rect(w) else { continue };
                if w.minimized {
                    continue;
                }
                if local.x >= r[0] as f64 && local.y >= r[1] as f64 && local.x < (r[0] + r[2]) as f64 && local.y < (r[1] + r[3]) as f64 {
                    return Some(w.id);
                }
            }
            return None;
        }
        let (surface, _) = self.surface_under(pos)?;
        let root = root_surface(&surface);
        self.wm.find_toplevel(&root)
    }

    pub fn tick_animations(&mut self) -> bool {
        self.tick_animations_at(Instant::now())
    }

    /// Steps every motion to `at`: the time the frame being made will be
    /// presented (udev: the next vblank), or now. A time not after the last
    /// step steps nothing and asks for no redraw.
    pub fn tick_animations_at(&mut self, at: Instant) -> bool {
        if at <= self.last_tick {
            return false;
        }
        let mut dt = at.duration_since(self.last_tick).as_secs_f32().min(0.1);
        // A motion starting after idle: the time since the last tick was
        // spent at rest, not moving; one frame's step, or it starts with a jump.
        if !self.was_moving {
            dt = dt.min(self.frame_interval().as_secs_f32());
        }
        self.last_tick = at;
        let moving = self.wm.tick(dt) | self.tick_tile_drag(dt) | self.lock_tick(at) | self.turn_tick(at);
        self.was_moving = moving;
        self.plugin_animation_events();
        if moving {
            self.needs_redraw = true;
        }
        moving
    }

    pub fn frame_interval(&self) -> Duration {
        self.primary_output().map_or(Duration::from_micros(16_667), crate::clock::shortest)
    }
}

pub fn root_surface(surface: &WlSurface) -> WlSurface {
    let mut root = surface.clone();
    while let Some(parent) = smithay::wayland::compositor::get_parent(&root) {
        root = parent;
    }
    root
}

impl State {
    /// The panel's sliders (bloom, glass windows, scale).
    pub fn set_tuning(&mut self, tuning: stillwater_common::ipc::Tuning) {
        let tuning = tuning.clamped();
        let scale_changed = (tuning.scale - self.wm.tuning.scale).abs() > 1e-4;
        self.wm.tuning = tuning;
        if scale_changed {
            self.apply_scale(tuning.scale as f64);
            crate::config::save_persisted_scale(tuning.scale as f64);
        }
        self.ipc.broadcast_config(&self.wm);
        self.needs_redraw = true;
    }

    /// A new display scale, live: the outputs take it, the layout follows in
    /// logical px (the tiles animate to their new boxes), and every surface
    /// is told — wp_fractional_scale for clients that draw at any scale
    /// (crisp at 125%, 150%...), the integer buffer scale for the rest.
    /// The main output's scale (the panel's slider; each extra output
    /// keeps its own, SET_MONITOR_SCALE).
    pub fn apply_scale(&mut self, scale: f64) {
        tracing::info!("scale: {scale}");
        let Some(main) = self.primary_output().cloned() else { return };
        main.change_current_state(None, None, Some(smithay::output::Scale::Fractional(scale)), None);
        self.outputs_changed();
        self.send_scale_to_output_surfaces(&main, scale);
        let mut persisted = crate::config::load_persisted_monitors();
        persisted.entry(main.name()).or_default().scale = Some(scale);
        crate::config::save_persisted_monitors(&persisted);
    }

    /// Tells a new surface tree the scale and output it is shown on: its
    /// window's output (a popup: the window it pops from), else the main one.
    pub fn introduce_surface(&self, surface: &WlSurface) {
        self.introduce_surface_of(surface, surface);
    }

    /// introduce_surface() for a surface that belongs to `owner`'s window
    /// (a popup's root toplevel surface).
    pub fn introduce_surface_of(&self, surface: &WlSurface, owner: &WlSurface) {
        let out = self.wm.find_toplevel(owner).and_then(|id| self.wm.get(id)).and_then(|w| self.output_of_win(w));
        let Some(o) = out.or_else(|| self.primary_output().cloned()) else {
            send_scale_to_tree(surface, 1.0);
            return;
        };
        send_scale_to_tree(surface, o.current_scale().fractional_scale());
        o.enter(surface);
    }

    /// The Output with this id (OutputMeta::id), if connected.
    pub fn output_by_id(&self, id: u32) -> Option<Output> {
        let meta = self.wm.outputs.iter().find(|m| m.id == id)?;
        self.outputs.iter().find(|o| o.name() == meta.name).cloned()
    }

    /// The extra output a window is shown on; None: the main one.
    pub fn output_of_win(&self, w: &crate::wm::Win) -> Option<Output> {
        match self.wm.win_output(w) {
            0 => None,
            id => self.output_by_id(id),
        }
    }

    /// The output a window is shown on, the main one included.
    pub fn win_screen_output(&self, w: &crate::wm::Win) -> Option<Output> {
        self.output_of_win(w).or_else(|| self.primary_output().cloned())
    }

    /// A window went to another output (MS_SPACE_OUTPUT, or back): its
    /// surfaces (and popups) leave the others and enter that one, and
    /// draw at its scale from their next frame (the plugin's drop motion
    /// covers the resize).
    pub fn window_output_changed(&mut self, id: u64) {
        let Some(w) = self.wm.get(id) else { return };
        let Some(out) = self.win_screen_output(w) else { return };
        let s = w.toplevel().wl_surface().clone();
        let mut roots: Vec<WlSurface> = PopupManager::popups_for_surface(&s).map(|(p, _)| p.wl_surface().clone()).collect();
        roots.push(s);
        let scale = out.current_scale().fractional_scale();
        for root in &roots {
            smithay::wayland::compositor::with_surface_tree_downward(
                root,
                (),
                |_, _, _| smithay::wayland::compositor::TraversalAction::DoChildren(()),
                |surface, _, _| {
                    for o in &self.outputs {
                        if o != &out {
                            o.leave(surface);
                        }
                    }
                    out.enter(surface);
                },
                |_, _, _| true,
            );
            send_scale_to_tree(root, scale);
        }
        self.needs_redraw = true;
    }

    pub fn set_app_icons(&mut self, icons: Vec<(String, String)>) {
        for (app_id, path) in icons {
            self.fx.icons.set_path(&app_id, &path);
        }
    }

    pub fn list_monitors(&self) -> Vec<stillwater_common::ipc::MonitorInfo> {
        use std::collections::BTreeMap;
        self.outputs
            .iter()
            .map(|o| {
                let props = o.physical_properties();
                let cur = o.current_mode();
                let pref = o.preferred_mode();
                let mut dedup: BTreeMap<(i32, i32, i32), bool> = BTreeMap::new();
                for m in o.modes() {
                    let is_pref = pref == Some(m);
                    dedup
                        .entry((m.size.w, m.size.h, m.refresh))
                        .and_modify(|p| *p = *p || is_pref)
                        .or_insert(is_pref);
                }
                if let Some(m) = cur {
                    dedup.entry((m.size.w, m.size.h, m.refresh)).or_insert(pref == Some(m));
                }
                let mut modes: Vec<stillwater_common::ipc::MonitorMode> = dedup
                    .into_iter()
                    .map(|((width, height, refresh_mhz), preferred)| stillwater_common::ipc::MonitorMode {
                        width,
                        height,
                        refresh_mhz,
                        preferred,
                    })
                    .collect();
                modes.sort_by(|a, b| {
                    b.width
                        .cmp(&a.width)
                        .then(b.height.cmp(&a.height))
                        .then(b.refresh_mhz.cmp(&a.refresh_mhz))
                });
                let color = self.monitor_colors.get(&o.name()).copied().unwrap_or_default();
                let color_supported = self.udev_is_color_supported(&o.name());
                let vrr = self.vrr.get(&o.name());
                let tear = self.tear.get(&o.name());
                let saturation_supported = self.udev_is_saturation_supported(&o.name());
                stillwater_common::ipc::MonitorInfo {
                    name: o.name(),
                    make: props.make,
                    model: props.model,
                    width: cur.map_or(0, |m| m.size.w),
                    height: cur.map_or(0, |m| m.size.h),
                    refresh_mhz: cur.map_or(0, |m| m.refresh),
                    transform: transform_name(o.current_transform()).to_string(),
                    scale: o.current_scale().fractional_scale(),
                    color_supported,
                    color_temperature_k: color.temperature_k,
                    contrast_pct: color.contrast_pct,
                    gamma_pct: color.gamma_pct,
                    invert_colors: color.invert,
                    saturation_supported,
                    saturation_pct: if saturation_supported { color.saturation_pct } else { 100 },
                    vrr_support: vrr.map_or(crate::vrr::Can::No, |v| v.can).name().into(),
                    vrr: vrr.map_or(crate::vrr::Choice::Off, |v| v.choice).name().into(),
                    vrr_on: vrr.is_some_and(|v| v.on),
                    vrr_refused: vrr.is_some_and(|v| v.refused),
                    tearing_support: tear.is_some_and(|t| t.can),
                    tearing: tear.map_or(crate::tear::Choice::Asked, |t| t.choice).name().into(),
                    tearing_on: tear.is_some_and(|t| t.on),
                    modes,
                    x: o.current_location().x,
                    y: o.current_location().y,
                    logical_width: self.output_geometry(o).size.w,
                    logical_height: self.output_geometry(o).size.h,
                    primary: self.primary_output() == Some(o),
                    is_virtual: self.is_virtual_output(o),
                    max_windows: self.wm.outputs.iter().find(|m| m.name == o.name()).map_or(0, |m| m.max_windows),
                }
            })
            .collect()
    }

    pub fn set_monitor_mode(&mut self, name: &str, width: i32, height: i32, refresh_mhz: i32) -> Result<(), String> {
        if width <= 0 || height <= 0 {
            return Err("invalid resolution".into());
        }
        let applied_mode = match &self.backend {
            _ if self.virtual_outputs.iter().any(|v| v.output.name() == name) => {
                self.virtual_set_mode(name, width, height, refresh_mhz).ok_or("unknown monitor")??
            }
            Backend::Udev(_) => self.udev_set_monitor_mode(name, width, height, refresh_mhz)?,
            Backend::Winit(_) | Backend::Headless(_) | Backend::None => {
                let Some(o) = self.outputs.iter().find(|o| o.name() == name).cloned() else {
                    return Err(format!("unknown monitor: {name}"));
                };
                let refresh = if refresh_mhz > 0 { refresh_mhz } else { o.current_mode().map_or(60_000, |m| m.refresh) };
                let mode = smithay::output::Mode { size: (width, height).into(), refresh };
                o.add_mode(mode);
                o.change_current_state(Some(mode), None, None, None);
                if let Backend::Headless(hd) = &mut self.backend {
                    use smithay::backend::renderer::Offscreen;
                    if let Ok(t) = hd.renderer.create_buffer(smithay::backend::allocator::Fourcc::Abgr8888, (width, height).into()) {
                        hd.target = t;
                    }
                }
                mode
            }
        };
        self.outputs_changed();
        let mut persisted = crate::config::load_persisted_monitors();
        let entry = persisted.entry(name.to_string()).or_default();
        entry.width = Some(applied_mode.size.w);
        entry.height = Some(applied_mode.size.h);
        entry.refresh_mhz = Some(applied_mode.refresh);
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }

    /// `passing`: the machine was turned in the hand (the interface's glue/rotation_glue.cpp): what the person chose stays
    /// saved, and "saved" is that.
    pub fn set_monitor_transform(&mut self, name: &str, transform_str: &str, passing: bool) -> Result<(), String> {
        let chosen = (passing && transform_str == "saved").then(|| crate::config::load_persisted_monitors().remove(name).and_then(|p| p.transform).unwrap_or_else(|| "normal".into()));
        let transform_str = chosen.as_deref().unwrap_or(transform_str);
        let Some(transform) = parse_transform(transform_str) else {
            return Err(format!("invalid transform: {transform_str}"));
        };
        let Some(o) = self.outputs.iter().find(|o| o.name() == name).cloned() else {
            return Err(format!("unknown monitor: {name}"));
        };
        if passing && o.current_transform() == transform {
            return Ok(());
        }
        self.turn_begin(&o, transform);
        o.change_current_state(None, Some(transform), None, None);
        self.outputs_changed();
        if passing {
            return Ok(());
        }
        let mut persisted = crate::config::load_persisted_monitors();
        let entry = persisted.entry(name.to_string()).or_default();
        entry.transform = Some(transform_name(transform).to_string());
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }

    pub fn set_monitor_scale(&mut self, name: &str, scale: f64) -> Result<(), String> {
        let scale = scale.clamp(0.5, 4.0);
        let Some(o) = self.outputs.iter().find(|o| o.name() == name).cloned() else {
            return Err(format!("unknown monitor: {name}"));
        };
        o.change_current_state(None, None, Some(smithay::output::Scale::Fractional(scale)), None);
        self.outputs_changed();
        if self.primary_output() == Some(&o) {
            self.wm.tuning.scale = scale as f32;
            crate::config::save_persisted_scale(scale);
            self.ipc.broadcast_config(&self.wm);
        }
        self.send_scale_to_output_surfaces(&o, scale);
        let mut persisted = crate::config::load_persisted_monitors();
        let entry = persisted.entry(name.to_string()).or_default();
        entry.scale = Some(scale);
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }

    fn send_scale_to_output_surfaces(&self, output: &Output, scale: f64) {
        let mut roots: Vec<WlSurface> = Vec::new();
        for w in &self.wm.wins {
            // The windows shown on it (an extra output's own, or the strip's on the main one).
            if self.win_screen_output(w).as_ref() == Some(output) {
                let s = w.toplevel().wl_surface().clone();
                roots.extend(PopupManager::popups_for_surface(&s).map(|(p, _)| p.wl_surface().clone()));
                roots.push(s);
            }
        }
        let map = layer_map_for_output(output);
        for l in map.layers() {
            let s = l.wl_surface().clone();
            roots.extend(PopupManager::popups_for_surface(&s).map(|(p, _)| p.wl_surface().clone()));
            roots.push(s);
        }
        if self.primary_output() == Some(output) {
            if let CursorImageStatus::Surface(s) = &self.cursor_status {
                roots.push(s.clone());
            }
        }
        for root in roots {
            send_scale_to_tree(&root, scale);
        }
    }

    pub fn set_monitor_color(
        &mut self,
        name: &str,
        temperature_k: i32,
        contrast_pct: i32,
        gamma_pct: i32,
        invert: bool,
        saturation_pct: i32,
    ) -> Result<(), String> {
        if !self.outputs.iter().any(|o| o.name() == name) {
            return Err(format!("unknown monitor: {name}"));
        }
        let tk = temperature_k.clamp(1000, 6500);
        let ct = contrast_pct.clamp(50, 150);
        let gm = gamma_pct.clamp(50, 200);
        let ramp = color_adjustment_ramp(tk, ct, gm, invert, 1024);
        let sat = self.udev_set_monitor_color(name, ramp, saturation_pct)?;
        let color = MonitorColorState {
            temperature_k: tk,
            contrast_pct: ct,
            gamma_pct: gm,
            invert,
            saturation_pct: sat,
        };
        self.monitor_colors.insert(name.to_string(), color);
        let mut persisted = crate::config::load_persisted_monitors();
        let entry = persisted.entry(name.to_string()).or_default();
        entry.color_temperature_k = Some(tk);
        entry.contrast_pct = Some(ct);
        entry.gamma_pct = Some(gm);
        entry.invert_colors = Some(invert);
        entry.saturation_pct = Some(sat);
        crate::config::save_persisted_monitors(&persisted);
        Ok(())
    }
}

fn blackbody_rgb(kelvin: f64) -> [f64; 3] {
    let t = kelvin / 100.0;
    let r = 255.0_f64;
    let g = 99.4708025861 * t.ln() - 161.1195681661;
    let b = if t <= 19.0 { 0.0 } else { 138.5177312231 * (t - 10.0).ln() - 305.0447927307 };
    [
        (r / 255.0).clamp(0.0, 1.0),
        (g / 255.0).clamp(0.0, 1.0),
        (b / 255.0).clamp(0.0, 1.0),
    ]
}

/// Rec. 709 luma: the grey a pixel keeps when saturation goes to 0.
const LUMA: [f64; 3] = [0.2126, 0.7152, 0.0722];

/// The 3×3 colour matrix (row-major, out = M · in) for `saturation_pct`:
/// M = s·I + (1 − s)·[L L L]ᵀ. Each row sums to 1, so greys stay grey and
/// white stays white; 0 is greyscale, 200 doubles colour. None at 100 (no
/// matrix: the CTM is cleared). It runs on the encoded values (no degamma
/// LUT), which is close enough for a saturation control.
pub fn saturation_matrix(saturation_pct: i32) -> Option<[f64; 9]> {
    let pct = saturation_pct.clamp(0, 200);
    if pct == 100 {
        return None;
    }
    let s = pct as f64 / 100.0;
    let mut m = [0.0; 9];
    for row in 0..3 {
        for col in 0..3 {
            m[row * 3 + col] = (1.0 - s) * LUMA[col] + if row == col { s } else { 0.0 };
        }
    }
    Some(m)
}

pub fn color_adjustment_ramp(
    temperature_k: i32,
    contrast_pct: i32,
    gamma_pct: i32,
    invert: bool,
    size: usize,
) -> Option<Vec<u16>> {
    if (temperature_k >= 6500 && contrast_pct == 100 && gamma_pct == 100 && !invert) || size < 2 {
        return None;
    }
    let neutral = blackbody_rgb(6500.0);
    let warm = blackbody_rgb(temperature_k.clamp(1000, 6500) as f64);
    let whitepoint = [warm[0] / neutral[0], warm[1] / neutral[1], warm[2] / neutral[2]];
    let contrast = (contrast_pct as f64 / 100.0).max(0.0);
    let inv_gamma = 1.0 / (gamma_pct as f64 / 100.0).max(0.1);
    let mut ramp = vec![0u16; size * 3];
    let (r, rest) = ramp.split_at_mut(size);
    let (g, b) = rest.split_at_mut(size);
    for i in 0..size {
        let x = i as f64 / (size - 1) as f64;
        let mut y = ((x - 0.5) * contrast + 0.5).clamp(0.0, 1.0);
        y = y.powf(inv_gamma);
        if invert {
            y = 1.0 - y;
        }
        r[i] = (y * whitepoint[0] * 65535.0).round() as u16;
        g[i] = (y * whitepoint[1] * 65535.0).round() as u16;
        b[i] = (y * whitepoint[2] * 65535.0).round() as u16;
    }
    Some(ramp)
}

pub fn parse_transform(s: &str) -> Option<smithay::utils::Transform> {
    match s.trim().to_ascii_lowercase().as_str() {
        "normal" | "0" => Some(smithay::utils::Transform::Normal),
        "90" => Some(smithay::utils::Transform::_90),
        "180" => Some(smithay::utils::Transform::_180),
        "270" => Some(smithay::utils::Transform::_270),
        _ => None,
    }
}

pub fn transform_name(t: smithay::utils::Transform) -> &'static str {
    match t {
        smithay::utils::Transform::Normal => "normal",
        smithay::utils::Transform::_90 => "90",
        smithay::utils::Transform::_180 => "180",
        smithay::utils::Transform::_270 => "270",
        smithay::utils::Transform::Flipped => "flipped",
        smithay::utils::Transform::Flipped90 => "flipped-90",
        smithay::utils::Transform::Flipped180 => "flipped-180",
        smithay::utils::Transform::Flipped270 => "flipped-270",
    }
}

fn send_scale_to_tree(root: &WlSurface, scale: f64) {
    use smithay::wayland::compositor::{send_surface_state, with_surface_tree_downward, TraversalAction};
    let int_scale = scale.ceil() as i32;
    with_surface_tree_downward(
        root,
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        |surface, states, _| {
            smithay::wayland::fractional_scale::with_fractional_scale(states, |fs| fs.set_preferred_scale(scale));
            send_surface_state(surface, states, int_scale, smithay::utils::Transform::Normal);
        },
        |_, _, _| true,
    );
}
