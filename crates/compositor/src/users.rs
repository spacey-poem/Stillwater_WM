//! Who is on screen (the original's user_switch.cpp, the mechanism half):
//! other accounts' apps connect to this compositor directly, as
//! themselves, and one account at a time is on screen — the owner.
//!
//! Every client's account is its socket's uid (ClientState::uid). Another
//! account's clients come in through a Wayland socket the plugin gets from
//! myshell-userswitchd and hands over (wayland_listen_fd()). Everything of
//! an account that isn't the owner is parked (wm::Parked): their windows
//! with their workspaces, tiling and focus, and their layer surfaces, out
//! of the scene, the hit-testing, the keyboard and the window lists. Their
//! clients keep running: a parked window can open, map and close, and is
//! placed for real when its account comes back.
//!
//! What stays the primary account's alone (the compositor's own uid): the
//! session lock, the input method and virtual keyboard, the clipboard
//! managers (data-control) and output power. A screen capture by an
//! account that isn't on screen gets gray (screencopy.rs). The clipboard is
//! cleared on every switch.
//!
//! When to switch, passwords, the helper and each account's shell are the
//! plugin's (roles/user_switch.cpp): it only calls set_owner().

use std::os::fd::{FromRawFd, OwnedFd};
use std::os::unix::net::{UnixListener, UnixStream};
use std::sync::Arc;

use smithay::desktop::{layer_map_for_output, PopupKind, PopupManager};
use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, Mode, PostAction};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{Client, Resource};
use smithay::wayland::shell::wlr_layer::{LayerSurface as WlrLayerSurface, LayerSurfaceData};
use smithay::wayland::compositor::with_states;

use crate::state::{peer_cred, ClientState, State};
use crate::wm::Parked;

/// The compositor's own account.
pub fn primary_uid() -> u32 {
    // Safety: getuid() can't fail.
    unsafe { libc::getuid() }
}

/// A process's account given its socket credentials: `uid`, except in test
/// runs (MYSHELL_TEST_USER_SWITCH set), where a process started with
/// MYSHELL_TEST_UID=<n> counts as uid n — headless rigs have one account.
pub fn uid_of(pid: u32, uid: u32) -> u32 {
    static TEST: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if *TEST.get_or_init(|| std::env::var_os("MYSHELL_TEST_USER_SWITCH").is_some()) && pid > 0 && uid == primary_uid() {
        if let Ok(env) = std::fs::read(format!("/proc/{pid}/environ")) {
            for var in env.split(|b| *b == 0) {
                if let Some(v) = var.strip_prefix(b"MYSHELL_TEST_UID=") {
                    if let Some(n) = std::str::from_utf8(v).ok().and_then(|v| v.parse().ok()) {
                        return n;
                    }
                }
            }
        }
    }
    uid
}

/// A pid's account (the plugin's IPC connections): the process's owner.
pub fn uid_of_pid(pid: u32) -> u32 {
    use std::os::unix::fs::MetadataExt;
    match std::fs::metadata(format!("/proc/{pid}")) {
        Ok(m) if pid > 0 => uid_of(pid, m.uid()),
        _ => u32::MAX,
    }
}

pub fn client_uid(client: &Client) -> u32 {
    client.get_data::<ClientState>().map(|c| c.uid).unwrap_or_else(primary_uid)
}

/// The filter of the globals that are the primary account's alone.
pub fn primary_only(client: &Client) -> bool {
    client_uid(client) == primary_uid()
}

/// A client that came in through a security context (a sandbox's socket).
pub fn sandboxed(client: &Client) -> bool {
    client.get_data::<ClientState>().is_some_and(|c| c.security.is_some())
}

/// The filter of the globals open to every account but no sandbox (layer
/// shell, the toplevel list, screen capture).
pub fn unsandboxed(client: &Client) -> bool {
    !sandboxed(client)
}

// ── Who may capture the screen ───────────────────────────────────────────
//
// wlr-screencopy and ext-image-copy-capture are seen only by the clients
// whose executable is on the capture list (the plugin's capture_clients(),
// plus MYSHELL_CORE_CAPTURE_ALLOW, colon-separated, for test rigs), never
// by a sandboxed one. A listed client marked grant-only (the portal's
// backend) gets pictures only of the sources the person picked for it
// (Screencopy::grants); everything else it captures is gray.

/// How a listed client may capture.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CaptureMode {
    /// Anything (a tool the person added: OBS, grim).
    Free,
    /// Only what it was granted (xdg-desktop-portal-wlr).
    Granted,
}

static CAPTURE_LIST: std::sync::RwLock<Vec<(std::path::PathBuf, CaptureMode)>> = std::sync::RwLock::new(Vec::new());

/// The plugin's list: one executable path a line, '?' first for grant-only.
pub fn set_capture_clients(list: &str) {
    let parsed = list
        .lines()
        .map(str::trim)
        .filter(|l| !l.is_empty())
        .map(|l| match l.strip_prefix('?') {
            Some(p) => (std::path::PathBuf::from(p.trim()), CaptureMode::Granted),
            None => (std::path::PathBuf::from(l), CaptureMode::Free),
        })
        .collect();
    *CAPTURE_LIST.write().unwrap() = parsed;
}

fn env_capture_list() -> &'static [std::path::PathBuf] {
    static LIST: std::sync::OnceLock<Vec<std::path::PathBuf>> = std::sync::OnceLock::new();
    LIST.get_or_init(|| {
        stillwater_common::ipc::env_var("CAPTURE_ALLOW")
            .map(|v| v.split(':').filter(|p| !p.is_empty()).map(std::path::PathBuf::from).collect())
            .unwrap_or_default()
    })
}

/// An executable's capture mode on the list (paths compared as written and
/// canonicalized, so a symlinked /usr/bin entry matches its target).
pub fn capture_mode_of(exe: &std::path::Path) -> Option<CaptureMode> {
    let same = |p: &std::path::Path| p == exe || std::fs::canonicalize(p).is_ok_and(|c| c == exe);
    if env_capture_list().iter().any(|p| same(p)) {
        return Some(CaptureMode::Free);
    }
    CAPTURE_LIST.read().unwrap().iter().find(|(p, _)| same(p)).map(|(_, m)| *m)
}

/// A client's capture mode; None: it may not capture (sandboxed, unknown
/// executable, not listed). An executable known only from the command line
/// (another account's process: its exe link can't be read) is the process's
/// own word: it counts for a grant-only entry (the person still picks what
/// it sees), never for one that captures anything.
pub fn capture_mode(client: &Client) -> Option<CaptureMode> {
    if sandboxed(client) {
        return None;
    }
    let cs = client.get_data::<ClientState>()?;
    let mode = capture_mode_of(cs.exe.as_deref()?)?;
    match (cs.exe_verified, mode) {
        (true, m) => Some(m),
        (false, CaptureMode::Granted) => Some(CaptureMode::Granted),
        (false, CaptureMode::Free) => None,
    }
}

/// The filter of the capture globals.
pub fn capture_allowed(client: &Client) -> bool {
    capture_mode(client).is_some()
}

/// A process's executable, read once when it connects (a later exec doesn't
/// change what it was let in as), and whether it is the kernel's word (the
/// exe link) or only the process's own (argv[0], all that can be read of
/// another account's process).
pub fn exe_of_pid(pid: u32) -> (Option<std::path::PathBuf>, bool) {
    if pid == 0 {
        return (None, false);
    }
    if let Ok(p) = std::fs::read_link(format!("/proc/{pid}/exe")) {
        return (Some(p), true);
    }
    let argv0 = std::fs::read(format!("/proc/{pid}/cmdline"))
        .ok()
        .and_then(|c| c.split(|b| *b == 0).next().map(|a| String::from_utf8_lossy(a).into_owned()))
        .filter(|a| a.starts_with('/'))
        .map(std::path::PathBuf::from);
    (argv0, false)
}

/// The filter of the privileged globals (lock, input injection, clipboard
/// control, output power, security contexts):
/// the primary account's clients, unless sandboxed.
pub fn trusted(client: &Client) -> bool {
    primary_only(client) && !sandboxed(client)
}

impl State {
    /// A connection on any of the Wayland sockets.
    pub fn accept_client(&mut self, stream: UnixStream) {
        self.accept_client_in(stream, None);
    }

    /// A connection; `security` when it came through a security context's
    /// listener (it then counts as sandboxed).
    pub fn accept_client_in(&mut self, stream: UnixStream, security: Option<smithay::wayland::security_context::SecurityContext>) {
        let (pid, uid) = peer_cred(&stream);
        let uid = uid_of(pid, uid);
        if let Some(ctx) = &security {
            tracing::info!(
                "sandboxed client: pid {pid}, {} {}",
                ctx.sandbox_engine.as_deref().unwrap_or("?"),
                ctx.app_id.as_deref().unwrap_or("?")
            );
        }
        let (exe, exe_verified) = exe_of_pid(pid);
        let data = Arc::new(ClientState { pid, uid, security, exe, exe_verified, ..Default::default() });
        if let Err(err) = self.display_handle.insert_client(stream, data) {
            tracing::warn!("client insert failed: {err}");
        }
    }

    /// Accepts Wayland clients on a listening socket made elsewhere (the
    /// helper makes one in another account's runtime dir). Takes `fd`.
    pub fn accept_wayland_fd(&mut self, fd: i32) -> bool {
        if fd < 0 {
            return false;
        }
        // Safety: the caller hands the fd over.
        let listener = UnixListener::from(unsafe { OwnedFd::from_raw_fd(fd) });
        listener.set_nonblocking(true).ok();
        let res = self.loop_handle.insert_source(Generic::new(listener, Interest::READ, Mode::Level), |_, l, state: &mut State| {
            loop {
                match l.accept() {
                    Ok((stream, _)) => state.accept_client(stream),
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
                    Err(e) => {
                        tracing::warn!("wayland socket accept: {e}");
                        break;
                    }
                }
            }
            Ok(PostAction::Continue)
        });
        if res.is_err() {
            tracing::warn!("couldn't accept on a handed-over wayland socket");
        }
        res.is_ok()
    }

    /// `uid`'s windows and layer surfaces on screen, the owner's until now
    /// parked: exactly what they left, or an empty desktop.
    pub fn set_owner(&mut self, uid: u32) {
        if uid == self.wm.owner {
            return;
        }
        tracing::info!("on screen: uid {} -> {uid}", self.wm.owner);
        let leaving = self.wm.owner;
        self.remote_release_all();

        // Whatever the leaving account had going: grabs, drags, menus, the overview.
        self.cancel_tile_drag();
        if let Some(p) = self.seat.get_pointer() {
            if p.is_grabbed() {
                p.unset_grab(self, smithay::utils::SERIAL_COUNTER.next_serial(), 0);
            }
        }
        if let Some(k) = self.seat.get_keyboard() {
            if k.is_grabbed() {
                k.unset_grab(self);
            }
        }
        for w in &self.wm.wins {
            dismiss_popups(w.toplevel().wl_surface());
        }
        self.wm.set_overview(false);
        self.wm.overview.reset(0.0);
        self.wm.closing.clear();
        self.wm.closing_layers.clear();

        let mut out = Parked::new(0);
        self.wm.swap_user(&mut out);
        out.camera = self.wm.camera.target;
        for o in self.outputs.clone() {
            let mut map = layer_map_for_output(&o);
            let layers: Vec<_> = map.layers().cloned().collect();
            for l in layers {
                map.unmap_layer(&l);
                self.wm.layer_anims.remove(&l.wl_surface().id());
                dismiss_popups(l.wl_surface());
                out.layers.push((o.clone(), l));
            }
        }
        self.wm.parked.insert(leaving, out);

        let mut arriving = self.wm.parked.remove(&uid).unwrap_or_else(|| Parked::new(self.wm.initial_workspaces));
        self.wm.swap_user(&mut arriving);
        self.wm.owner = uid;
        self.wm.camera.reset(arriving.camera);
        self.wm.free_scroll = false;
        for (o, l) in arriving.layers {
            let o = if self.outputs.contains(&o) { o } else { match self.primary_output() { Some(p) => p.clone(), None => continue } };
            let res = layer_map_for_output(&o).map_layer(&l);
            if let Err(err) = res {
                tracing::warn!("layer remap failed: {err}");
            }
        }
        // Stacking as they left it: the most recently focused on top.
        let history = self.wm.focus_history.clone();
        self.wm.wins.sort_by_key(|w| history.iter().position(|f| *f == w.id).map(|p| p + 1).unwrap_or(0));

        // Nothing copied in one account's apps may be pasted into another's.
        smithay::wayland::selection::data_device::clear_data_device_selection(&self.display_handle, &self.seat);
        smithay::wayland::selection::primary_selection::clear_primary_selection(&self.display_handle, &self.seat);

        self.update_usable_area();
        self.wm.relayout();
        self.wm.ipc_dirty = true;
        self.focus_changed_by_wm();
        self.needs_redraw = true;
    }

    /// A new toplevel of a client whose account isn't on screen: parked.
    pub fn park_new_window(&mut self, surface: &WlSurface, window: smithay::desktop::Window) -> bool {
        let Some(uid) = surface.client().map(|c| client_uid(&c)) else { return false };
        if uid == self.wm.owner {
            return false;
        }
        tracing::info!("window of uid {uid} opened while away: parked");
        self.wm.with_parked(uid, |wm| {
            wm.add_window(window);
        });
        true
    }

    /// A parked toplevel committed: configured and mapped among its
    /// account's windows, drawn when they come back.
    pub fn parked_commit(&mut self, root: &WlSurface) -> bool {
        let Some(uid) = self.wm.parked_toplevel(root) else { return false };
        let has_buffer = with_states(root, |s| {
            s.data_map
                .get::<smithay::backend::renderer::utils::RendererSurfaceStateUserData>()
                .is_some_and(|d| d.lock().unwrap().buffer().is_some())
        });
        self.wm.with_parked(uid, |wm| {
            let Some(id) = wm.find_toplevel(root) else { return };
            let w = wm.get(id).unwrap();
            w.window.on_commit();
            let tl = w.toplevel().clone();
            let mapped = w.mapped;
            if !tl.is_initial_configure_sent() {
                wm.float_if_fixed(id);
                wm.relayout();
                tl.send_configure();
            } else if has_buffer && !mapped {
                wm.map_window(id);
            } else if !has_buffer && mapped {
                if let Some(w) = wm.get_mut(id) {
                    w.mapped = false;
                }
            }
        });
        true
    }

    pub fn parked_toplevel_destroyed(&mut self, surface: &WlSurface) -> bool {
        let Some(uid) = self.wm.parked_toplevel(surface) else { return false };
        self.wm.with_parked(uid, |wm| {
            if let Some(id) = wm.find_toplevel(surface) {
                wm.remove_window(id);
            }
        });
        true
    }

    /// A new layer surface of an account that isn't on screen: parked (it
    /// still gets its first configure: parked_layer_commit()).
    pub fn park_new_layer(&mut self, surface: WlrLayerSurface, output: smithay::output::Output, namespace: String) -> bool {
        let Some(uid) = surface.wl_surface().client().map(|c| client_uid(&c)) else { return false };
        if uid == self.wm.owner {
            return false;
        }
        let layer = smithay::desktop::LayerSurface::new(surface, namespace);
        let initial = self.wm.initial_workspaces;
        self.wm.parked.entry(uid).or_insert_with(|| Parked::new(initial)).layers.push((output, layer));
        true
    }

    /// A parked layer surface committed: its first configure is worked out
    /// against the screen as it is (mapped for that instant only); its
    /// account's arrival configures it again.
    pub fn parked_layer_commit(&mut self, surface: &WlSurface) -> bool {
        let found = self.wm.parked.values().find_map(|p| p.layers.iter().find(|(_, l)| l.wl_surface() == surface).cloned());
        let Some((output, layer)) = found else { return false };
        let initial_sent = with_states(surface, |states| {
            states.data_map.get::<LayerSurfaceData>().unwrap().lock().unwrap().initial_configure_sent
        });
        if !initial_sent {
            let mut map = layer_map_for_output(&output);
            if map.map_layer(&layer).is_ok() {
                map.arrange();
                layer.layer_surface().send_configure();
                map.unmap_layer(&layer);
                map.arrange();
            }
        }
        true
    }

    pub fn parked_layer_destroyed(&mut self, surface: &WlrLayerSurface) -> bool {
        for p in self.wm.parked.values_mut() {
            if let Some(i) = p.layers.iter().position(|(_, l)| l.layer_surface() == surface) {
                p.layers.remove(i);
                return true;
            }
        }
        false
    }
}

/// Every xdg popup open on `root` told it's done.
fn dismiss_popups(root: &WlSurface) {
    for (popup, _) in PopupManager::popups_for_surface(root) {
        if let PopupKind::Xdg(p) = popup {
            p.send_popup_done();
        }
    }
}

#[cfg(test)]
mod capture_tests {
    use super::*;
    use std::path::Path;

    #[test]
    fn capture_list() {
        set_capture_clients("?/usr/libexec/xdg-desktop-portal-wlr\n/usr/bin/obs\n\n");
        assert_eq!(capture_mode_of(Path::new("/usr/libexec/xdg-desktop-portal-wlr")), Some(CaptureMode::Granted));
        assert_eq!(capture_mode_of(Path::new("/usr/bin/obs")), Some(CaptureMode::Free));
        assert_eq!(capture_mode_of(Path::new("/usr/bin/grim")), None);
        set_capture_clients("");
        assert_eq!(capture_mode_of(Path::new("/usr/bin/obs")), None);
    }
}
