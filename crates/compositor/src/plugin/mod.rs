//! The interface layer: a shared library (C ABI, usually C++; see
//! plugin/include/myshell/plugin.h and plugin/README.md) the compositor
//! loads and hot-reloads.
//!
//! What makes a reload safe is that the plugin owns nothing that outlives
//! it: the compositor keeps every client object, socket connection and
//! Wayland protocol object, and after loading a new version replays them
//! all to it (with the tags the old one left on them), then the whole world
//! as "added" (window, layer, workspace and output events are diffs of a
//! snapshot taken every loop iteration, so a replay is a diff from empty).
//!
//! The file is polled; once it has changed and then held still for a poll
//! (the build finished writing it), it's copied to a private path, opened,
//! and only then is the running version unloaded. If the new one fails to
//! init, the old one (still mapped) is brought back with its own stash.

// ObjectId and ClientId hash by identity; their liveness flag is the only
// interior mutability, and it doesn't take part.
#![allow(clippy::mutable_key_type)]

pub mod abi;
pub mod bridge;
mod host;
mod outer;
mod places;
pub mod sockets;

use std::collections::{BTreeMap, HashMap};
use std::ffi::c_void;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use smithay::desktop::{layer_map_for_output, WindowSurfaceType};
use smithay::input::keyboard::ModifiersState;
use smithay::reexports::calloop::timer::{TimeoutAction, Timer};
use smithay::reexports::calloop::generic::Generic;
use smithay::reexports::calloop::{Interest, Mode, PostAction, RegistrationToken};
use smithay::reexports::wayland_server::backend::{ClientId, ObjectId};
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::Resource;
use smithay::wayland::shell::wlr_layer::Layer;

use abi::*;

use crate::state::State;

const POLL: Duration = Duration::from_millis(300);

/// Handles for the objects a plugin may name: one counter for all kinds
/// (protocol objects, surfaces, clients, sockets, timers), so a handle
/// never means two things.
#[derive(Default)]
pub struct Handles {
    next: u64,
    /// The plugin's own number for the next thing it makes (handle_next), and the highest it has used.
    picked: Option<Handle>,
    picked_last: Handle,
    by_obj: HashMap<ObjectId, Handle>,
    objs: HashMap<Handle, ObjectId>,
    by_client: HashMap<ClientId, Handle>,
    clients: HashMap<Handle, ClientId>,
}

impl Handles {
    pub fn fresh(&mut self) -> Handle {
        self.next += 1;
        self.next
    }

    /// The plugin's number for what it makes next. Its numbers are above PICKED and only go up, so
    /// one never means two things, the last version's included; any other is refused.
    pub fn pick(&mut self, h: Handle) -> bool {
        let ok = h > self.picked_last.max(abi::PICKED);
        self.picked = ok.then_some(h);
        self.picked_last = if ok { h } else { self.picked_last };
        ok
    }

    pub fn take_picked(&mut self) -> Option<Handle> {
        self.picked.take()
    }

    /// `h` is the object's handle from now on (it must not have one yet).
    pub fn name_object(&mut self, id: &ObjectId, h: Handle) {
        self.by_obj.insert(id.clone(), h);
        self.objs.insert(h, id.clone());
    }

    pub fn object(&mut self, id: &ObjectId) -> Handle {
        if let Some(h) = self.by_obj.get(id) {
            return *h;
        }
        let h = self.fresh();
        self.by_obj.insert(id.clone(), h);
        self.objs.insert(h, id.clone());
        h
    }

    pub fn find_object(&self, id: &ObjectId) -> Option<Handle> {
        self.by_obj.get(id).copied()
    }

    pub fn object_id(&self, h: Handle) -> Option<ObjectId> {
        self.objs.get(&h).cloned()
    }

    pub fn forget_object(&mut self, id: &ObjectId) {
        if let Some(h) = self.by_obj.remove(id) {
            self.objs.remove(&h);
        }
    }

    pub fn client(&mut self, id: &ClientId) -> Handle {
        if let Some(h) = self.by_client.get(id) {
            return *h;
        }
        let h = self.fresh();
        self.by_client.insert(id.clone(), h);
        self.clients.insert(h, id.clone());
        h
    }

    pub fn client_id(&self, h: Handle) -> Option<ClientId> {
        self.clients.get(&h).cloned()
    }
}

#[derive(Clone, PartialEq)]
struct WinSnap {
    surface: Handle,
    title: String,
    app_id: String,
    ws: u32,
    flags: u32,
    rect: MsRect,
    pid: u32,
    parent: u64,
    output: u32,
    identifier: String,
    min: (i32, i32), // its client's own smallest size
}

#[derive(Clone, PartialEq)]
struct LayerSnap {
    ns: String,
    layer: u32,
    pid: u32,
    rect: MsRect,
}

/// What the plugin was last told.
#[derive(Default)]
struct World {
    wins: BTreeMap<u64, WinSnap>,
    layers: BTreeMap<Handle, LayerSnap>,
    ws: Option<MsWorkspaces>,
    out: Option<MsOutput>,
    outs: Vec<crate::wm::OutputMeta>,
    /// Osk::serial: 0, not told yet.
    faces: u64,
    posture: u32,
    field: crate::text_field::Said,
}

struct Loaded {
    _lib: libloading::os::unix::Library,
    /// The sealed copy it was loaded from: open as long as it is loaded, so
    /// no other version gets its descriptor's path. (Dropped after _lib.)
    _image: OwnedFd,
    module: MsModule,
    init: InitFn,
}

pub struct PluginHost {
    /// Whose desk it is of (desks.rs); without a display manager the compositor's account, whoever is on screen.
    pub uid: u32,
    /// Its desk is to go (desk_remove).
    pub going: bool,
    /// The library to load and watch.
    pub path: Option<PathBuf>,
    loaded: Option<Loaded>,
    /// The vtable the plugin holds a pointer to (so: boxed, never moved).
    host: Box<MsHost>,
    /// What the plugin reads instead of asking (plugin.h ms_now), and its region's rectangles.
    now: Box<MsNow>,
    now_region: Vec<MsRect>,
    depth: u32,
    /// When module `activity` was last called (its rate limit).
    last_activity: Option<std::time::Instant>,
    /// node_follow: the plugin's grab is on (nodes go with the pointer), and the pointer as last told
    /// (main output px; the pointer itself can't be asked from within a grab).
    pub grabbed: bool,
    pub pointer_at: (f64, f64),
    /// Where it was when the grab ended: what is still to come was worked out before that.
    pub let_go: (f64, f64),
    /// camera_follow: the swipe's travel so far, what the next camera_set is for, and, while the camera
    /// goes with the fingers, that with the position and zoom as given.
    pub fingers: (f64, f64),
    pub camera_next: Option<MsCameraFollow>,
    pub camera_goes: Option<(MsCameraFollow, f32, f32)>,
    pub swipe_serial: u64,
    pub reload_pending: bool,
    pub stash: Vec<u8>,
    generation: u64,
    file_sig: Option<(SystemTime, u64)>,
    candidate: Option<(SystemTime, u64)>,
    pub handles: Handles,
    pub bridge: bridge::Bridge,
    pub sockets: sockets::Sockets,
    pub timers: HashMap<Handle, ()>,
    last: World,
    /// Strings handed out by host functions, kept until the callback returns.
    scratch: Vec<Vec<u8>>,
    pids: HashMap<ClientId, u32>,
    syncs: u64,
    /// Children from process_spawn(), kept across reloads.
    pub processes: BTreeMap<Handle, Process>,
    /// canvas_paint() is running: host functions that render refuse.
    pub painting: bool,
    /// Destroyed canvases' fbos, deleted at the next paint pass (GL current).
    pub dead_fbos: Vec<u32>,
    /// Async canvases' GLsyncs no longer wanted (resized, destroyed), deleted
    /// at the next paint pass (GL current).
    pub dead_syncs: Vec<u64>,
    /// An async canvas was damaged: its paint is started at the end of this
    /// loop iteration (plugin_start_async_paints), without a frame. The
    /// frame comes with canvas_ready(), when there is something new to show.
    pub async_wanted: bool,
    /// frame_request(): ms_module.frame before the next frame (plugin_frame).
    pub frame_wanted: bool,
    /// gl_worker_context(): the plugin threads' GL contexts, by handle.
    pub worker_contexts: HashMap<u64, smithay::backend::egl::EGLContext>,
    /// fd_watch(): each watch's loop source (it holds a dup of the fd).
    pub fd_watches: HashMap<Handle, RegistrationToken>,
    /// The watch whose fd_ready() is running, and whether it unwatched itself.
    fd_dispatch: Option<(Handle, bool)>,
    /// place_share(): the page another program reads.
    places: Option<places::Places>,
}

pub struct Process {
    pub child: std::process::Child,
    pub tag: Vec<u8>,
}

pub type ComposeFn =
    unsafe extern "C" fn(*mut std::ffi::c_void, Handle, *const abi::MsCanvasTarget, *const abi::MsCanvasBackdrop) -> std::ffi::c_int;

/// How long the camera waits, after a swipe, to be told where to settle.
const CAMERA_SETTLES: Duration = Duration::from_millis(400);

/// `r`, worked out for the pointer at `from`: for `at`. By whole px, as the plugin rounds, but for one
/// given with fractions.
fn moved(r: [f32; 4], from: (f64, f64), at: (f64, f64), exact: bool) -> [f32; 4] {
    let (dx, dy) = (at.0 - from.0, at.1 - from.1);
    let (dx, dy) = if exact { (dx, dy) } else { (dx.round(), dy.round()) };
    [r[0] + dx as f32, r[1] + dy as f32, r[2], r[3]]
}

/// The camera for the fingers at `at`, given it for where `f` says.
fn followed(f: &MsCameraFollow, at: (f64, f64), position: f32, zoom: f32) -> (f32, f32) {
    let (dx, dy) = ((at.0 - f.x) as f32, (at.1 - f.y) as f32);
    (
        (position + f.position_x * dx + f.position_y * dy).min(f.position_max).max(f.position_min),
        (zoom + f.zoom_x * dx + f.zoom_y * dy).min(f.zoom_max).max(f.zoom_min),
    )
}

impl PluginHost {
    /// The pointer for what comes with a node_follow.
    pub fn follow_at(&self) -> (f64, f64) {
        if self.grabbed { self.pointer_at } else { self.let_go }
    }

    pub fn new(path: Option<PathBuf>) -> PluginHost {
        // Numbers of its own: the core goes by them in places where the desks' things meet (the effects' slots).
        static HOSTS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let nth = HOSTS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        PluginHost {
            uid: crate::users::primary_uid(),
            going: false,
            path,
            loaded: None,
            host: Box::new(host::vtable()),
            now: Box::new(MsNow {
                size: std::mem::size_of::<MsNow>() as u32,
                // Safety: numbers and a pointer nobody follows while region_count is 0.
                ..unsafe { std::mem::zeroed() }
            }),
            now_region: Vec::new(),
            depth: 0,
            last_activity: None,
            reload_pending: false,
            stash: Vec::new(),
            generation: 0,
            file_sig: None,
            candidate: None,
            handles: Handles { next: (nth % 1024) << 40, ..Handles::default() },
            bridge: bridge::Bridge::default(),
            sockets: sockets::Sockets::default(),
            timers: HashMap::new(),
            fd_watches: HashMap::new(),
            fd_dispatch: None,
            places: None,
            last: World::default(),
            scratch: Vec::new(),
            pids: HashMap::new(),
            syncs: 0,
            processes: BTreeMap::new(),
            painting: false,
            dead_fbos: Vec::new(),
            grabbed: false,
            pointer_at: (0.0, 0.0),
            let_go: (0.0, 0.0),
            fingers: (0.0, 0.0),
            camera_next: None,
            camera_goes: None,
            swipe_serial: 0,
            frame_wanted: false,
            dead_syncs: Vec::new(),
            async_wanted: false,
            worker_contexts: HashMap::new(),
        }
    }

    /// Inside one of its calls.
    pub fn busy(&self) -> bool {
        self.depth > 0
    }

    pub fn is_loaded(&self) -> bool {
        self.loaded.is_some()
    }

    /// The plugin's canvas_compose, for the frame being built.
    pub fn compose_fn(&self) -> Option<(ComposeFn, *mut std::ffi::c_void)> {
        let loaded = self.loaded.as_ref()?;
        let f = loaded.module.canvas_compose?;
        Some((f, loaded.module.this))
    }
}

fn runtime_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from).unwrap_or_else(std::env::temp_dir)
}

/// The library's bytes in memory nobody can change any more, this process
/// included: what runs is what was read. (A copy in a folder could be
/// rewritten by any program of this account, under the mapping too.) In C
/// terms: memfd_create, write, fcntl(F_ADD_SEALS).
fn sealed_image(path: &Path) -> std::io::Result<OwnedFd> {
    use std::io::{Error, Write};
    const MFD_EXEC: libc::c_uint = 0x10; // Linux 6.3; an older kernel says EINVAL
    let flags = libc::MFD_CLOEXEC | libc::MFD_ALLOW_SEALING;
    let make = |flags| unsafe { libc::memfd_create(c"stillwater-interface".as_ptr(), flags) };
    let mut fd = make(flags | MFD_EXEC);
    if fd < 0 && Error::last_os_error().raw_os_error() == Some(libc::EINVAL) {
        fd = make(flags);
    }
    if fd < 0 {
        return Err(Error::last_os_error());
    }
    // Safety: a fresh descriptor of ours.
    let mut file = std::fs::File::from(unsafe { OwnedFd::from_raw_fd(fd) });
    file.write_all(&std::fs::read(path)?)?;
    let seals = libc::F_SEAL_WRITE | libc::F_SEAL_GROW | libc::F_SEAL_SHRINK | libc::F_SEAL_SEAL;
    if unsafe { libc::fcntl(file.as_raw_fd(), libc::F_ADD_SEALS, seals) } < 0 {
        return Err(Error::last_os_error());
    }
    Ok(file.into())
}

/// The copies an older compositor that was killed (no unload) left behind.
fn remove_stale_copies() {
    let Ok(dir) = std::fs::read_dir(runtime_dir()) else { return };
    for entry in dir.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let Some(rest) = name.strip_prefix("myshell-core-plugin-") else { continue };
        let pid = rest.split('-').next().unwrap_or("");
        if !pid.is_empty() && pid != std::process::id().to_string() && !Path::new("/proc").join(pid).exists() {
            let _ = std::fs::remove_file(entry.path());
        }
    }
}

fn file_sig(path: &Path) -> Option<(SystemTime, u64)> {
    let m = std::fs::metadata(path).ok()?;
    Some((m.modified().ok()?, m.len()))
}

fn rect(r: smithay::utils::Rectangle<i32, smithay::utils::Logical>) -> MsRect {
    MsRect { x: r.loc.x, y: r.loc.y, w: r.size.w, h: r.size.h }
}

fn layer_kind(l: Layer) -> u32 {
    match l {
        Layer::Background => 0,
        Layer::Bottom => 1,
        Layer::Top => 2,
        Layer::Overlay => 3,
    }
}

unsafe extern "C" fn collect_reply(user: *mut c_void, text: MsStr) {
    let out = &mut *(user as *mut String);
    out.push_str(&text.string());
}

fn client_pid_cached(
    pids: &mut HashMap<ClientId, u32>,
    dh: &smithay::reexports::wayland_server::DisplayHandle,
    client: Option<ClientId>,
) -> u32 {
    let Some(c) = client else { return 0 };
    *pids
        .entry(c.clone())
        .or_insert_with(|| dh.backend_handle().get_client_credentials(c).map(|cr| cr.pid as u32).unwrap_or(0))
}

impl State {
    /// Runs `f` against a module with the host's context pointing at us.
    /// Nothing of `self` is borrowed while the plugin runs: it may call any
    /// host function, which gets `self` back through the context.
    fn call_module<R>(&mut self, module: MsModule, f: impl FnOnce(&MsModule) -> R) -> R {
        self.plugin.host.ctx = self as *mut State as *mut c_void;
        self.plugin_now();
        self.plugin.depth += 1;
        let at = crate::crash::in_interface();
        let r = f(&module);
        drop(at);
        self.plugin.depth -= 1;
        if self.plugin.depth == 0 {
            self.plugin.scratch.clear();
        }
        r
    }

    /// Brings what the plugin reads instead of asking up to date (before each call into it).
    fn plugin_now(&mut self) {
        let idle_inhibited = self.idle_inhibited();
        let px = self.primary_output().and_then(|o| o.current_mode().map(|m| o.current_transform().transform_size(m.size))).unwrap_or_default();
        let scale = self.primary_output().map_or(1.0, |o| o.current_scale().fractional_scale());
        let popups = self.wm.focus.and_then(|id| self.wm.get(id)).map_or(0, |w| crate::users::popup_count(w.toplevel().wl_surface()));
        let typed = self.key_typed();
        let cursor = self.cursor_kind();
        let last = match self.field_last() {
            Some(crate::text_field::By::Finger) => MS_INPUT_TOUCHED,
            Some(crate::text_field::By::Mouse) => MS_INPUT_CLICKED,
            None => 0,
        };
        let input = MS_INPUT_APART
            | last
            | if self.pointer_held { MS_INPUT_POINTER_HELD } else { 0 }
            | if self.touch.finger { MS_INPUT_TOUCH_ONLY } else { 0 };
        let now = &mut *self.plugin.now;
        (now.cursor, now.input) = (cursor, input);
        (now.popups_of, now.popups) = (self.wm.focus.unwrap_or(0), popups);
        now.locked = self.wm.locked as u32;
        now.idle_inhibited = idle_inhibited as u32;
        now.dnd_active = self.dnd_on as u32;
        now.owner = self.wm.owner;
        now.desk = self.plugin.uid;
        now.repeat_rate = self.config.keyboard.repeat_rate;
        now.repeat_delay = self.config.keyboard.repeat_delay;
        now.remote_input = self.remote.now as u32;
        now.key_char = typed;
        (now.output_px_w, now.output_px_h, now.output_scale) = (px.w, px.h, scale);
        now.strip = self.wm.strip_now();
        now.core_pid = std::process::id();
        now.glass_sigma = if self.wm.effects.blur { crate::render::blur::window_sigma(self.fx.blur_cfg.passes, self.fx.blur_cfg.radius) } else { 0.0 };
    }

    /// The same for what is under the pointer: before the callbacks about it only, as it takes the
    /// pointer's lock (held through grab_end(): asked there, the compositor would hang).
    pub(crate) fn plugin_now_pointer(&mut self) {
        let focus = self.plugin_pointer_focus();
        let node = self.node_under(self.pointer.current_location());
        (self.plugin.now.pointer_focus, self.plugin.now.pointer_node) = (focus, node);
    }

    /// Calls into the loaded plugin, if there is one.
    pub fn plugin_call<R>(&mut self, f: impl FnOnce(&MsModule) -> R) -> Option<R> {
        let module = self.plugin.loaded.as_ref()?.module;
        Some(self.call_module(module, f))
    }

    /// Loads the plugin (if one is configured) and starts watching it.
    pub fn plugin_start(&mut self) {
        let Some(path) = self.plugin.path.clone() else { return };
        tracing::info!("plugin: {}", path.display());
        remove_stale_copies();
        self.plugin_reload_now();
        let _ = self.loop_handle.insert_source(Timer::from_duration(POLL), |_, _, state: &mut State| {
            state.every_desk(|s| s.plugin_poll());
            TimeoutAction::ToDuration(POLL)
        });
    }

    fn plugin_poll(&mut self) {
        let Some(path) = self.plugin.path.as_deref() else { return };
        let sig = file_sig(path);
        if sig.is_none() || sig == self.plugin.file_sig {
            self.plugin.candidate = None;
            return;
        }
        // Changed: wait for it to hold still for one poll (the linker done).
        if self.plugin.candidate == sig {
            self.plugin.candidate = None;
            self.plugin_reload_now();
        } else {
            self.plugin.candidate = sig;
        }
    }

    /// Swaps the plugin for the file's current version (after the current
    /// callback, when called from one).
    pub fn plugin_reload_now(&mut self) {
        if self.plugin.depth > 0 {
            self.plugin.reload_pending = true;
            return;
        }
        self.plugin.reload_pending = false;
        let Some(path) = self.plugin.path.clone() else { return };
        self.plugin.file_sig = file_sig(&path);
        self.plugin.generation += 1;
        let image = match sealed_image(&path) {
            Ok(fd) => fd,
            Err(e) => {
                tracing::error!("plugin {}: {e}", path.display());
                return;
            }
        };
        // Its own path every time: dlopen() would hand back the old one. (The
        // number may come round again: the dots keep the names apart.)
        let copy = format!("/proc/self/fd/{}{}", "./".repeat(self.plugin.generation as usize % 1000), image.as_raw_fd());
        let lib = match unsafe { libloading::os::unix::Library::open(Some(&copy), libc::RTLD_NOW | libc::RTLD_LOCAL) } {
            Ok(l) => l,
            Err(e) => {
                tracing::error!("plugin {}: {e}; keeping the running version", path.display());
                return;
            }
        };
        let init: InitFn = match unsafe { lib.get::<InitFn>(INIT_SYMBOL) } {
            Ok(sym) => *sym,
            Err(e) => {
                tracing::error!("plugin {}: no myshell_module_init ({e}); keeping the running version", path.display());
                return;
            }
        };

        let old = self.plugin_unload_current();
        match self.plugin_init(init) {
            Some(module) => {
                self.plugin.loaded = Some(Loaded { _lib: lib, _image: image, module, init });
                drop(old);
                tracing::info!("plugin: loaded {} (generation {})", path.display(), self.plugin.generation);
                self.plugin_replay();
            }
            None => {
                drop(lib);
                tracing::error!("plugin {}: init failed; keeping the running version", path.display());
                if let Some(mut old) = old {
                    if let Some(module) = self.plugin_init(old.init) {
                        old.module = module;
                        self.plugin.loaded = Some(old);
                        self.plugin_replay();
                    }
                }
            }
        }
    }

    /// Unloads the running version (its stash kept for the next), returning
    /// its library still mapped, in case the next one doesn't come up.
    fn plugin_unload_current(&mut self) -> Option<Loaded> {
        let loaded = self.plugin.loaded.take()?;
        self.plugin.stash.clear();
        if !self.desk_away {
            self.remote_release_all(); // the sessions it allowed end with it
        }
        self.call_module(loaded.module, |m| {
            if let Some(f) = m.unload {
                unsafe { f(m.this) }
            }
        });
        self.plugin_forget();
        self.plugin.timers.clear();
        self.plugin_fd_unwatch_all();
        Some(loaded)
    }

    /// What it had said for as long as it runs goes with it; the next one says again.
    fn plugin_forget(&mut self) {
        self.key_rules_clear();
        self.asks.rules = None;
        self.asks.edges = 0;
        if !self.desk_away {
            self.set_secure_input(0); // its cards went with it
            self.screencopy.plugin_drop();
        }
        self.plugin.last = World::default();
    }

    /// ms_host.replay: the interface behind the plugin (plugin/split/relay.cpp) is a new one, told
    /// everything as after a load.
    pub fn plugin_replay_now(&mut self) {
        if !self.desk_away {
            self.remote_release_all();
        }
        self.plugin_forget();
        self.plugin_replay();
    }

    fn plugin_init(&mut self, init: InitFn) -> Option<MsModule> {
        self.plugin_places_forget();
        let mut out = MsModule::zeroed();
        let stash = std::mem::take(&mut self.plugin.stash);
        let host: *const MsHost = &*self.plugin.host;
        self.plugin.now.test_input = self.test_input_allowed() as u32;
        let rc = self.call_module(MsModule::zeroed(), |_| unsafe {
            init(host, stash.as_ptr() as *const c_void, stash.len(), &mut out)
        });
        // Kept: a failed init falls back to the previous version, which wants it too.
        self.plugin.stash = stash;
        if rc != 0 || out.abi_version != ABI_VERSION {
            if rc == 0 {
                tracing::error!("plugin: built for ABI {}, the compositor has {ABI_VERSION}", out.abi_version);
                self.call_module(out, |m| {
                    if let Some(f) = m.unload {
                        unsafe { f(m.this) }
                    }
                });
            } else {
                tracing::error!("plugin: init returned {rc}");
            }
            self.plugin.timers.clear();
            self.plugin_fd_unwatch_all();
            return None;
        }
        out.truncate_to(out.size as usize);
        Some(out)
    }

    /// Everything that outlived the old version, to the new one.
    fn plugin_replay(&mut self) {
        let mut conns: Vec<(Handle, Handle, u32, Vec<u8>)> =
            self.plugin.sockets.conns.iter().map(|(h, c)| (*h, c.listener, c.pid, c.tag.clone())).collect();
        conns.sort_by_key(|c| c.0);
        for (h, listener, pid, tag) in conns {
            self.plugin_call(|m| {
                if let Some(f) = m.socket_open {
                    unsafe { f(m.this, listener, h, pid, MsStr::from_bytes(&tag)) }
                }
            });
        }
        // In creation order: a bound global before the objects made from it.
        let mut objects: Vec<Handle> = self.plugin.bridge.objects.keys().copied().collect();
        objects.sort();
        for h in objects {
            self.bridge_announce(h);
        }
        let procs: Vec<(Handle, u32, Vec<u8>)> =
            self.plugin.processes.iter().map(|(h, p)| (*h, p.child.id(), p.tag.clone())).collect();
        for (h, pid, tag) in procs {
            self.plugin_call(|m| {
                if let Some(f) = m.process_open {
                    unsafe { f(m.this, h, pid, MsStr::from_bytes(&tag)) }
                }
            });
        }
        // The old version's named cursor (a handle it was over) is its own.
        if !self.desk_away {
            self.cursor_named = None;
        }
        // The new version's GPU state (a Skia context) is new: it paints
        // every canvas whole (the textures and their contents are kept).
        // Async canvases are plain again (the new version asks anew): the
        // front stays, the rest of the ring and a paint that was out go.
        for n in self.wm.nodes.values_mut() {
            if let Some(c) = n.canvas.as_mut() {
                self.plugin.dead_syncs.extend(canvas_syncs(c));
                // In place again: its own texture with an fbo (a ring texture
                // has none), made and painted whole at the next pass.
                if c.async_on || !c.ring.is_empty() {
                    c.texture = None;
                    if c.fbo != 0 {
                        self.plugin.dead_fbos.push(std::mem::take(&mut c.fbo));
                    }
                }
                c.async_on = false;
                c.ring.clear();
            }
            if let Some(c) = n.canvas.as_mut().filter(|c| c.size.0 > 0) {
                c.whole = true;
                self.needs_redraw = true;
            }
        }
        self.plugin.last = World::default();
        self.plugin_sync();
        // Windows' own icons, after the windows themselves
        let iconic: Vec<u64> = self.wm.wins.iter().filter(|w| w.icon.is_some()).map(|w| w.id).collect();
        for id in iconic {
            self.plugin_window_icon(id);
        }
    }

    /// Before a frame: the canvases damaged since the last are painted by
    /// the plugin (canvas_paint) into their textures, on the core's GL
    /// context. A canvas without its texture yet gets one (and an fbo).
    /// The renderer is never borrowed across the plugin call: its host
    /// functions reach the State again, and those that render refuse
    /// while `painting`.
    /// ms_module.frame, once, when the plugin asked for it (frame_request): before the canvases are
    /// painted and the frame is built, so what it sets is in this frame.
    pub fn plugin_frame(&mut self) {
        if !std::mem::take(&mut self.plugin.frame_wanted) {
            return;
        }
        let now_us = {
            let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
            // Safety: a valid timespec out pointer.
            unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
            ts.tv_sec as u64 * 1_000_000 + ts.tv_nsec as u64 / 1000
        };
        self.plugin_call(|m| {
            if let Some(f) = m.frame {
                unsafe { f(m.this, now_us) }
            }
        });
    }

    pub fn plugin_paint_canvases(&mut self) {
        self.desk_pictures_draw();
        crate::render::blur::time_again();
        self.plugin_canvas_told();
        self.plugin_frame();
        self.plugin_places_tell();
        use smithay::backend::allocator::Fourcc;
        use smithay::backend::renderer::gles::{ffi, GlesTexture};
        use smithay::backend::renderer::Offscreen;

        let dead = std::mem::take(&mut self.plugin.dead_fbos);
        if !dead.is_empty() {
            if let Some(r) = self.backend.renderer() {
                let _ = r.with_context(|gl| unsafe { gl.DeleteFramebuffers(dead.len() as i32, dead.as_ptr()) });
            }
        }
        let syncs = std::mem::take(&mut self.plugin.dead_syncs);
        if !syncs.is_empty() {
            if let Some(r) = self.backend.renderer() {
                let _ = r.with_context(|gl| unsafe {
                    for &sy in &syncs {
                        gl.DeleteSync(sy as ffi::types::GLsync);
                    }
                });
            }
        }
        let can_paint = self.plugin.loaded.as_ref().is_some_and(|l| l.module.canvas_paint.is_some());
        let can_compose = self.plugin.loaded.as_ref().is_some_and(|l| l.module.canvas_compose.is_some());
        if !can_paint {
            return;
        }
        let pending: Vec<Handle> =
            self.wm.nodes.iter().filter(|(h, n)| n.canvas.as_ref().is_some_and(|c| c.pending()) && !self.fx.node_covered(**h)).map(|(h, _)| *h).collect();
        for &h in &pending {
            if self.wm.nodes.get(&h).and_then(|n| n.canvas.as_ref()).is_some_and(|c| c.is_async()) {
                self.plugin_paint_async(h);
                continue;
            }
            // Its texture and fbo, made if new; the fbo bound for the plugin.
            let serial = self.wm.next_snapshot_serial();
            let Some(renderer) = self.backend.renderer() else { return };
            let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) else { continue };
            let (w, ht) = c.size;
            let fresh = c.texture.is_none();
            if fresh {
                let tex: GlesTexture = match renderer.create_buffer(Fourcc::Abgr8888, (w, ht).into()) {
                    Ok(t) => t,
                    Err(e) => {
                        tracing::warn!("canvas {h}: texture {w}x{ht}: {e:?}");
                        c.size = (0, 0);
                        continue;
                    }
                };
                crate::render::blur::set_clamp(renderer, &tex);
                let tex_id = tex.tex_id();
                let fbo = renderer.with_context(|gl| unsafe {
                    let mut fbo = 0;
                    gl.GenFramebuffers(1, &mut fbo);
                    gl.BindFramebuffer(ffi::FRAMEBUFFER, fbo);
                    gl.FramebufferTexture2D(ffi::FRAMEBUFFER, ffi::COLOR_ATTACHMENT0, ffi::TEXTURE_2D, tex_id, 0);
                    let ok = gl.CheckFramebufferStatus(ffi::FRAMEBUFFER) == ffi::FRAMEBUFFER_COMPLETE;
                    gl.BindFramebuffer(ffi::FRAMEBUFFER, 0);
                    if !ok {
                        gl.DeleteFramebuffers(1, &fbo);
                        return 0;
                    }
                    fbo
                });
                match fbo {
                    Ok(f) if f != 0 => {
                        c.texture = Some(tex);
                        c.fbo = f;
                        c.serial = serial;
                        c.painted = false;
                        c.history.clear();
                    }
                    _ => {
                        tracing::warn!("canvas {h}: no framebuffer for its texture");
                        c.size = (0, 0);
                        continue;
                    }
                }
            }
            let whole = fresh || c.whole || !c.painted;
            let damage: Vec<MsRect> = if whole {
                vec![MsRect { x: 0, y: 0, w, h: ht }]
            } else {
                c.dirty.iter().map(|r| MsRect { x: r[0], y: r[1], w: r[2], h: r[3] }).collect()
            };
            c.dirty.clear();
            c.whole = false;
            let target = MsCanvasTarget {
                fbo: c.fbo,
                texture: c.texture.as_ref().map(|t| t.tex_id()).unwrap_or(0),
                format: ffi::RGBA8,
                fresh: (fresh || !c.painted) as u32,
                width: w,
                height: ht,
                ndamage: damage.len() as u32,
                // A compose canvas is only recorded here; canvas_compose draws it.
                reserved: if c.compose.is_some() && can_compose { abi::CANVAS_RECORD } else { 0 },
                damage: damage.as_ptr(),
                wait_sync: 0,
            };
            let _ = renderer.with_context(|gl| unsafe {
                gl.BindFramebuffer(ffi::FRAMEBUFFER, target.fbo);
                gl.Viewport(0, 0, w, ht);
                gl.Disable(ffi::SCISSOR_TEST);
            });

            let t0 = crate::render::drawstats::thread_cpu();
            self.plugin.painting = true;
            self.plugin_call(|m| {
                if let Some(f) = m.canvas_paint {
                    unsafe { f(m.this, h, &target) }
                }
            });
            self.plugin.painting = false;
            let t1 = crate::render::drawstats::thread_cpu();

            if let Some(r) = self.backend.renderer() {
                let _ = r.with_context(|gl| unsafe { reset_gl(gl) });
            }
            crate::render::drawstats::canvas_paint_time(t1 - t0, crate::render::drawstats::thread_cpu() - t1);
            // What changed, for each output's element to catch up on.
            if let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) {
                if c.texture.as_ref().map(|t| t.tex_id()) == Some(target.texture) {
                    c.generation += 1;
                    if whole {
                        c.history.clear();
                    }
                    let rects = damage.iter().map(|r| [r.x, r.y, r.w, r.h]).collect();
                    c.history.push_back((c.generation, rects));
                    while c.history.len() > crate::scene::CANVAS_HISTORY {
                        c.history.pop_front();
                    }
                    if std::mem::take(&mut c.hard_damage) || !c.painted {
                        c.hard_generation = c.hard_generation.wrapping_add(1);
                    }
                    c.painted = true;
                }
            }
            // Painted for the frame drawn right after this pass (every
            // caller draws next): that frame shows it, composed in full
            // (not a cursor-only reuse). Asking for another frame here drew
            // each canvas paint twice.
            self.cursor_only_frame = false;
        }
    }

    /// Once per loop iteration: the damaged async canvases' paints are
    /// started now rather than by a frame. A frame here would only show the
    /// old buffer again (the paint is still out); canvas_ready() asks for
    /// the one that shows it. A frame drawn anyway starts them too
    /// (plugin_paint_canvases), so no paint waits on this.
    pub fn plugin_start_async_paints(&mut self) {
        if !std::mem::take(&mut self.plugin.async_wanted) {
            return;
        }
        if !self.plugin.loaded.as_ref().is_some_and(|l| l.module.canvas_paint.is_some()) {
            return;
        }
        let pending: Vec<Handle> = self
            .wm
            .nodes
            .iter()
            .filter(|(_, n)| n.canvas.as_ref().is_some_and(|c| c.is_async() && c.pending()))
            .map(|(h, _)| *h)
            .collect();
        for h in pending {
            self.plugin_paint_async(h);
        }
    }

    /// An async canvas's paint (canvas_async): a buffer of its ring that is
    /// neither shown nor out, the damage since that buffer was last shown,
    /// and canvas_paint() with MS_CANVAS_ASYNC (no fbo bound: the plugin
    /// records, a thread of its draws, canvas_ready() brings it back).
    fn plugin_paint_async(&mut self, h: Handle) {
        use smithay::backend::allocator::Fourcc;
        use smithay::backend::renderer::gles::{ffi, GlesTexture};
        use smithay::backend::renderer::Offscreen;
        let Some(renderer) = self.backend.renderer() else { return };
        let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) else { return };
        let (w, ht) = c.size;
        let front = c.texture.as_ref().map(|t| t.tex_id());
        let idx = match c.ring.iter().position(|b| Some(b.tex.tex_id()) != front) {
            Some(i) => i,
            None if c.ring.len() < 3 => {
                let tex: GlesTexture = match renderer.create_buffer(Fourcc::Abgr8888, (w, ht).into()) {
                    Ok(t) => t,
                    Err(e) => {
                        tracing::warn!("canvas {h}: async texture {w}x{ht}: {e:?}");
                        return;
                    }
                };
                crate::render::blur::set_clamp(renderer, &tex);
                c.ring.push(crate::scene::RingBuf { tex, age: 0 });
                c.ring.len() - 1
            }
            None => return,
        };
        // Buffer age: what changed since this buffer was the front, from the
        // history; out of reach (or never painted): all of it.
        let age = c.ring[idx].age;
        let reaches = age > 0 && c.painted && c.history.front().is_some_and(|(g, _)| *g <= age + 1);
        let whole = c.whole || !reaches;
        let mut rects: Vec<[i32; 4]> = if whole {
            vec![[0, 0, w, ht]]
        } else {
            let mut v: Vec<[i32; 4]> = c.history.iter().filter(|(g, _)| *g > age).flat_map(|(_, r)| r.iter().copied()).collect();
            v.extend(c.dirty.iter().copied());
            v
        };
        if rects.is_empty() {
            rects.push([0, 0, 0, 0]);
        }
        // The front's history counts what this paint changes over it. A
        // buffer painted for the first time (age 0) is all new pixels, drawn
        // by another context than the front was (its antialiasing can differ
        // by a shade anywhere): all of it.
        let all_new = c.whole || !c.painted || age == 0;
        let asked: Vec<[i32; 4]> = if all_new { vec![[0, 0, w, ht]] } else { c.dirty.clone() };
        c.dirty.clear();
        c.whole = false;
        // One fence, made and flushed now, covers everything the core did
        // before: its last sampling of this buffer and, for a new one, the
        // texture's storage (a fence must be flushed before another context
        // waits on it).
        let wait_sync = renderer
            .with_context(|gl| unsafe {
                let f = gl.FenceSync(ffi::SYNC_GPU_COMMANDS_COMPLETE, 0) as u64;
                gl.Flush();
                f
            })
            .unwrap_or(0);
        let Some(c) = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()) else { return };
        let tex_id = c.ring[idx].tex.tex_id();
        c.in_flight = Some(crate::scene::InFlight { buf: idx, rects: asked, whole: all_new, wait_sync });
        let damage: Vec<MsRect> = rects.iter().map(|r| MsRect { x: r[0], y: r[1], w: r[2], h: r[3] }).collect();
        let target = MsCanvasTarget {
            fbo: 0,
            texture: tex_id,
            format: ffi::RGBA8,
            fresh: whole as u32,
            width: w,
            height: ht,
            ndamage: damage.len() as u32,
            reserved: abi::CANVAS_ASYNC,
            damage: damage.as_ptr(),
            wait_sync,
        };
        let t0 = crate::render::drawstats::thread_cpu();
        self.plugin.painting = true;
        self.plugin_call(|m| {
            if let Some(f) = m.canvas_paint {
                unsafe { f(m.this, h, &target) }
            }
        });
        self.plugin.painting = false;
        crate::render::drawstats::canvas_paint_time(crate::render::drawstats::thread_cpu() - t0, 0);
    }

    /// canvas_ready(): the async paint into `texture` is done. The core waits
    /// on `sync` on the GPU (no CPU stall) and shows that buffer; the old
    /// front's next paint is fenced then (plugin_paint_async).
    pub fn plugin_canvas_ready(&mut self, h: Handle, texture: u32, sync: u64) -> bool {
        use smithay::backend::renderer::gles::ffi;
        let Some(renderer) = self.backend.renderer() else { return false };
        let ok = self
            .wm
            .nodes
            .get(&h)
            .and_then(|n| n.canvas.as_ref())
            .and_then(|c| c.in_flight.as_ref().map(|f| (c, f)))
            .is_some_and(|(c, f)| c.ring.get(f.buf).is_some_and(|b| b.tex.tex_id() == texture));
        if !ok {
            if sync != 0 {
                self.plugin.dead_syncs.push(sync);
            }
            return false;
        }
        let c = self.wm.nodes.get_mut(&h).and_then(|n| n.canvas.as_mut()).unwrap();
        let f = c.in_flight.take().unwrap();
        let old_front = c.texture.as_ref().map(|t| t.tex_id());
        let _ = renderer.with_context(|gl| unsafe {
            if sync != 0 {
                gl.WaitSync(sync as ffi::types::GLsync, 0, ffi::TIMEOUT_IGNORED);
                gl.DeleteSync(sync as ffi::types::GLsync);
            }
            if f.wait_sync != 0 {
                gl.DeleteSync(f.wait_sync as ffi::types::GLsync);
            }
        });
        // The old front's next paint fences then (plugin_paint_async). The
        // in-place texture it had before turning async: its fbo goes.
        if !c.ring.iter().any(|b| Some(b.tex.tex_id()) == old_front) && c.fbo != 0 {
            self.plugin.dead_fbos.push(std::mem::take(&mut c.fbo));
        }
        c.texture = Some(c.ring[f.buf].tex.clone());
        c.generation += 1;
        if f.whole {
            c.history.clear();
        }
        c.history.push_back((c.generation, f.rects));
        while c.history.len() > crate::scene::CANVAS_HISTORY {
            c.history.pop_front();
        }
        if std::mem::take(&mut c.hard_damage) || !c.painted {
            c.hard_generation = c.hard_generation.wrapping_add(1);
        }
        c.ring[f.buf].age = c.generation;
        c.painted = true;
        self.needs_redraw = true;
        true
    }

    /// Children that ended since the last look, to the plugin.
    fn plugin_reap(&mut self) {
        use std::os::unix::process::ExitStatusExt;
        let mut ended = Vec::new();
        for (h, p) in self.plugin.processes.iter_mut() {
            if let Ok(Some(status)) = p.child.try_wait() {
                let code = status.code().unwrap_or_else(|| -status.signal().unwrap_or(0));
                ended.push((*h, code));
            }
        }
        for (h, code) in ended {
            self.plugin.processes.remove(&h);
            self.screencopy.recordings.retain(|r| r.handle != h);  // its encoder went
            self.plugin_call(|m| {
                if let Some(f) = m.process_exit {
                    unsafe { f(m.this, h, code) }
                }
            });
        }
    }

    /// A surface the plugin has a handle for committed.
    pub fn plugin_surface_commit(&mut self, surface: &WlSurface) {
        if !self.plugin.is_loaded() {
            return;
        }
        let Some(h) = self.plugin.handles.find_object(&surface.id()) else { return };
        self.plugin_call(|m| {
            if let Some(f) = m.surface_commit {
                unsafe { f(m.this, h) }
            }
        });
    }

    /// A window's subsurface committed on its own (ms_module.window_content).
    pub fn plugin_window_content(&mut self, window: u64) {
        if !self.plugin.is_loaded() {
            return;
        }
        self.plugin_call(|m| {
            if let Some(f) = m.window_content {
                unsafe { f(m.this, window) }
            }
        });
    }

    /// Offers a gesture event to the plugin; true if it has the gesture.
    pub fn plugin_gesture(&mut self, g: MsGesture) -> bool {
        if g.kind == GESTURE_SWIPE {
            self.camera_goes(&g);
        }
        if !self.plugin.is_loaded() {
            return false;
        }
        self.plugin_call(|m| m.gesture.map(|f| unsafe { f(m.this, &g) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    /// camera_follow: the camera goes with the fingers, before the plugin hears of them.
    fn camera_goes(&mut self, g: &MsGesture) {
        match g.phase {
            GESTURE_BEGIN => {
                self.plugin.fingers = (0.0, 0.0);
                self.plugin.camera_goes = None;
                self.plugin.swipe_serial += 1;
            }
            GESTURE_UPDATE => {
                self.plugin.fingers.0 += g.dx;
                self.plugin.fingers.1 += g.dy;
                if let Some((f, position, zoom)) = self.plugin.camera_goes {
                    let (p, z) = followed(&f, self.plugin.fingers, position, zoom);
                    self.wm.set_camera(p, z, true);
                    self.needs_redraw = true;
                }
            }
            _ if self.plugin.camera_goes.is_some() => {
                // The plugin says where it settles. Nothing from it (it hangs, it is being started again):
                // not left between two.
                let serial = self.plugin.swipe_serial;
                let uid = self.desk_uid();
                let _ = self.loop_handle.insert_source(Timer::from_duration(CAMERA_SETTLES), move |_, _, state: &mut State| {
                    state.on_desk(uid, |state| {
                        if state.plugin.swipe_serial == serial && state.plugin.camera_goes.take().is_some() {
                            let at = state.wm.camera.target.round();
                            state.wm.set_camera(at, 1.0, false);
                            state.needs_redraw = true;
                        }
                    });
                    TimeoutAction::Drop
                });
            }
            _ => {}
        }
    }

    /// camera_set.
    pub fn plugin_camera(&mut self, position: f32, zoom: f32, follow: bool) {
        let next = self.plugin.camera_next.take();
        self.plugin.camera_goes = None;
        match next {
            Some(f) if follow => {
                self.plugin.camera_goes = Some((f, position, zoom));
                let (p, z) = followed(&f, self.plugin.fingers, position, zoom);
                self.wm.set_camera(p, z, true);
            }
            _ => self.wm.set_camera(position, zoom, follow),
        }
    }

    /// node_follow on a window's surface.
    pub fn plugin_item_follow(&mut self, h: Handle, x: f64, y: f64) -> bool {
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        let Some(p) = self.wm.items.get_mut(&id) else { return false };
        p.follow_from = Some((x, y));
        true
    }

    /// The pointer moved (output-local logical px of the primary output).
    pub fn plugin_pointer(&mut self, x: f64, y: f64) {
        let was = std::mem::replace(&mut self.plugin.pointer_at, (x, y));
        let (dx, dy) = ((x - was.0) as f32, (y - was.1) as f32);
        if self.plugin.grabbed && (dx, dy) != (0.0, 0.0) {
            for n in self.wm.nodes.values_mut().filter(|n| n.follows) {
                n.shift(dx, dy);
                self.needs_redraw = true;
            }
            let mut windows = false;
            for i in self.wm.items.values_mut() {
                if let Some((given, from)) = i.follow {
                    i.rect = Some(moved(given, from, (x, y), i.rect_exact));
                    i.instant = true;  // (whatever it was last set with: no spring behind the pointer)
                    windows = true;
                }
            }
            if windows {
                self.wm.relayout();
                self.needs_redraw = true;
            }
        }
        if !self.plugin.is_loaded() {
            return;
        }
        self.plugin_now_pointer();
        self.plugin_call(|m| {
            if let Some(f) = m.pointer {
                unsafe { f(m.this, x, y) }
            }
        });
    }

    /// Unloads the plugin for good (the compositor is quitting).
    pub fn plugin_shutdown(&mut self) {
        drop(self.plugin_unload_current());
        // Recordings get their files finished: the pipes close, the encoders have a moment.
        let recs: Vec<crate::record::Recording> = std::mem::take(&mut self.screencopy.recordings);
        let deadline = std::time::Instant::now() + Duration::from_secs(3);
        for mut r in recs {
            r.finish();
            if let Some(p) = self.plugin.processes.get_mut(&r.handle) {
                while std::time::Instant::now() < deadline && matches!(p.child.try_wait(), Ok(None)) {
                    std::thread::sleep(Duration::from_millis(20));
                }
            }
        }
    }

    /// Once per loop iteration: a reload asked for from inside a callback,
    /// and what changed in the world since the plugin was last told.
    pub fn plugin_iteration(&mut self) {
        if self.plugin.reload_pending && self.plugin.depth == 0 {
            self.plugin_reload_now();
        }
        self.plugin_reap();
        self.plugin_captured();
        self.record_wake();
        if std::mem::take(&mut self.fx.uncovered) {
            self.needs_redraw = true;
        }
        self.plugin_sync();
        self.ask_monitors();
    }

    /// The same for a desk that isn't on screen (desks.rs): what is taken of the screen isn't its.
    pub fn plugin_iteration_away(&mut self) {
        if self.plugin.reload_pending && self.plugin.depth == 0 {
            self.plugin_reload_now();
        }
        self.plugin_reap();
        self.plugin_sync();
        self.ask_monitors();
    }

    fn plugin_world(&mut self) -> World {
        let mut world = World::default();
        let dh = self.display_handle.clone();
        // Unmapped ones too (no WIN_MAPPED): a new window is in the world
        // before its first configure, so the plugin decides its first size.
        for w in &self.wm.wins {
            let surface = w.toplevel().wl_surface();
            let mut flags = if w.mapped { WIN_MAPPED } else { 0 };
            if self.wm.focus == Some(w.id) {
                flags |= WIN_FOCUSED;
            }
            if w.minimized {
                flags |= WIN_MINIMIZED;
            }
            if w.floating {
                flags |= WIN_FLOATING;
            }
            if w.maximized {
                flags |= WIN_MAXIMIZED;
            }
            if w.fullscreen {
                flags |= WIN_FULLSCREEN;
            }
            // Once it has drawn itself so, not when it was told.
            if w.page_only && w.toplevel().current_state().states.contains(smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel::State::Fullscreen) {
                flags |= WIN_PAGE_ONLY;
            }
            if w.ssd {
                flags |= WIN_SSD;
            }
            if self.wm.capture_hidden.contains(&w.id) {
                flags |= WIN_CAPTURE_HIDDEN;
            }
            {
                use smithay::wayland::keyboard_shortcuts_inhibit::KeyboardShortcutsInhibitorSeat;
                use smithay::wayland::pointer_constraints::{with_pointer_constraint, PointerConstraint};
                if self.seat.keyboard_shortcuts_inhibitor_for_surface(surface).is_some_and(|i| i.is_active()) {
                    flags |= WIN_KEYS_INHIBIT;
                }
                if with_pointer_constraint(surface, &self.pointer, |c| c.is_some_and(|c| c.is_active() && matches!(&*c, PointerConstraint::Locked(_)))) {
                    flags |= WIN_POINTER_LOCKED;
                }
            }
            let snap = WinSnap {
                surface: self.plugin.handles.object(&surface.id()),
                title: w.title.clone(),
                app_id: w.app_id.clone(),
                ws: w.ws as u32,
                flags,
                rect: rect(w.target),
                pid: client_pid_cached(&mut self.plugin.pids, &dh, surface.client().map(|c| c.id())),
                parent: w.toplevel().parent().and_then(|p| self.wm.find_toplevel(&p)).unwrap_or(0),
                output: self.wm.win_output(w),
                identifier: self.window_toplevel_identifier(w.id).unwrap_or_default(),
                min: self.wm.min_size(w.id).map_or((0, 0), |m| (m.w.max(0), m.h.max(0))),
            };
            world.wins.insert(w.id, snap);
        }
        if self.desk_away {
            // Its layer surfaces are off the outputs: as it knew them, until it is back.
            let handles = &self.plugin.handles;
            let bh = dh.backend_handle();
            world.layers = self.plugin.last.layers.clone();
            world.layers.retain(|h, _| handles.object_id(*h).is_some_and(|id| bh.object_info(id).is_ok()));
        }
        for o in self.outputs.iter().filter(|_| !self.desk_away) {
            let map = layer_map_for_output(o);
            for l in map.layers() {
                let surface = l.wl_surface();
                let h = self.plugin.handles.object(&surface.id());
                let snap = LayerSnap {
                    ns: l.namespace().to_string(),
                    layer: layer_kind(l.layer()),
                    pid: client_pid_cached(&mut self.plugin.pids, &dh, surface.client().map(|c| c.id())),
                    rect: map.layer_geometry(l).map(rect).unwrap_or_default(),
                };
                world.layers.insert(h, snap);
            }
        }
        let occupied = self.wm.occupied().iter().take(64).enumerate().fold(0u64, |m, (i, o)| if *o { m | 1 << i } else { m });
        world.ws = Some(MsWorkspaces {
            active: self.wm.active_ws as u32,
            count: self.wm.workspace_count() as u32,
            overview: self.wm.overview_on as u32,
            reserved: 0,
            occupied,
        });
        world.outs = self.wm.outputs.clone();
        if let Some(o) = self.primary_output() {
            world.out = Some(MsOutput {
                rect: rect(self.wm.output),
                usable: rect(self.wm.usable),
                scale: o.current_scale().fractional_scale(),
                refresh_mhz: o.current_mode().map_or(0, |m| m.refresh as u32),
                reserved: 0,
            });
        }
        world
    }

    /// Hands the plugin what changed since the last time (window, layer,
    /// workspace and output events).
    pub(crate) fn plugin_sync(&mut self) {
        if !self.plugin.is_loaded() {
            return;
        }
        self.plugin.syncs += 1;
        if self.plugin.syncs.is_multiple_of(512) {
            self.plugin_purge();
        }
        let mut cur = self.plugin_world();
        cur.faces = if self.desk_away { self.plugin.last.faces } else { self.osk_faces() };
        cur.posture = self.posture();
        cur.field = if self.desk_away { crate::text_field::Said { flags: 0, ..self.plugin.last.field } } else { self.field_now() };
        let last = std::mem::take(&mut self.plugin.last);
        let window = |state: &mut State, what: u32, id: u64, w: &WinSnap| {
            let sandbox = state.plugin_window_sandbox(id).unwrap_or_default();
            let mw = MsWindow {
                id,
                surface: w.surface,
                title: MsStr::new(&w.title),
                app_id: MsStr::new(&w.app_id),
                workspace: w.ws,
                flags: w.flags,
                rect: w.rect,
                pid: w.pid,
                output: w.output,
                parent: w.parent,
                sandbox: MsStr::new(&sandbox),
                identifier: MsStr::new(&w.identifier),
                min_w: w.min.0,
                min_h: w.min.1,
            };
            state.plugin_call(|m| {
                if let Some(f) = m.window {
                    unsafe { f(m.this, what, &mw) }
                }
            });
        };
        for (id, w) in &last.wins {
            if !cur.wins.contains_key(id) {
                window(self, REMOVED, *id, w);
            }
        }
        for (id, w) in &cur.wins {
            match last.wins.get(id) {
                None => window(self, ADDED, *id, w),
                Some(old) if old != w => window(self, CHANGED, *id, w),
                _ => {}
            }
        }
        let layer = |state: &mut State, what: u32, h: Handle, l: &LayerSnap| {
            let ml = MsLayer { surface: h, name_space: MsStr::new(&l.ns), layer: l.layer, pid: l.pid, rect: l.rect };
            state.plugin_call(|m| {
                if let Some(f) = m.layer {
                    unsafe { f(m.this, what, &ml) }
                }
            });
        };
        for (h, l) in &last.layers {
            if !cur.layers.contains_key(h) {
                layer(self, REMOVED, *h, l);
            }
        }
        for (h, l) in &cur.layers {
            match last.layers.get(h) {
                None => layer(self, ADDED, *h, l),
                Some(old) if old != l => layer(self, CHANGED, *h, l),
                _ => {}
            }
        }
        if let Some(ws) = cur.ws.filter(|ws| Some(*ws) != last.ws) {
            self.plugin_call(|m| {
                if let Some(f) = m.workspaces {
                    unsafe { f(m.this, &ws) }
                }
            });
        }
        if cur.faces != last.faces {
            self.osk_tell_faces();
        }
        if cur.posture != last.posture {
            let flags = cur.posture;
            self.plugin_call(|m| {
                if let Some(f) = m.posture {
                    unsafe { f(m.this, flags) }
                }
            });
        }
        if cur.field != last.field {
            let flags = self.field_flags(cur.field);
            self.plugin_call(|m| {
                if let Some(f) = m.text_field {
                    unsafe { f(m.this, flags) }
                }
            });
        }
        if let Some(out) = cur.out.filter(|o| Some(*o) != last.out) {
            self.plugin_call(|m| {
                if let Some(f) = m.output {
                    unsafe { f(m.this, &out) }
                }
            });
        }
        // Every output, whenever any changed (after the main one's own event).
        if cur.outs != last.outs {
            let infos: Vec<MsOutputInfo> = cur
                .outs
                .iter()
                .map(|o| MsOutputInfo {
                    id: o.id,
                    primary: o.primary as u32,
                    name: MsStr::new(&o.name),
                    rect: rect(o.rect),
                    scale: o.scale,
                    refresh_mhz: o.refresh_mhz,
                    max_windows: o.max_windows,
                })
                .collect();
            self.plugin_call(|m| {
                if let Some(f) = m.outputs {
                    unsafe { f(m.this, infos.as_ptr(), infos.len() as u32) }
                }
            });
        }
        // A reload during the callbacks starts over from empty.
        if self.plugin.is_loaded() && !self.plugin.reload_pending {
            self.plugin.last = cur;
        }
    }

    /// Forgets handles of objects that died without our hearing of it (core
    /// objects: surfaces named in events and arguments).
    fn plugin_purge(&mut self) {
        let bh = self.display_handle.backend_handle();
        let dead: Vec<ObjectId> =
            self.plugin.handles.by_obj.keys().filter(|id| bh.object_info((*id).clone()).is_err()).cloned().collect();
        for id in dead {
            self.plugin.handles.forget_object(&id);
        }
        let gone: Vec<ClientId> =
            self.plugin.handles.by_client.keys().filter(|c| bh.get_client_data((*c).clone()).is_err()).cloned().collect();
        for c in gone {
            if let Some(h) = self.plugin.handles.by_client.remove(&c) {
                self.plugin.handles.clients.remove(&h);
            }
            self.plugin.pids.remove(&c);
        }
    }

    pub fn plugin_timer_start(&mut self, ms: u32, repeat: bool) -> Handle {
        let h = self.plugin.handles.fresh();
        let generation = self.plugin.generation;
        let every = Duration::from_millis(ms.max(1) as u64);
        self.plugin.timers.insert(h, ());
        let uid = self.desk_uid();
        let fire = move |state: &mut State| {
            if state.plugin.generation != generation || !state.plugin.timers.contains_key(&h) {
                return TimeoutAction::Drop;
            }
            if !repeat {
                state.plugin.timers.remove(&h);
            }
            state.plugin_call(|m| {
                if let Some(f) = m.timer {
                    unsafe { f(m.this, h) }
                }
            });
            if repeat && state.plugin.timers.contains_key(&h) {
                TimeoutAction::ToDuration(every)
            } else {
                TimeoutAction::Drop
            }
        };
        let _ = self.loop_handle.insert_source(Timer::from_duration(every), move |_, _, state: &mut State| {
            state.on_desk(uid, fire).unwrap_or(TimeoutAction::Drop)
        });
        h
    }

    /// The timer's source drops itself the next time it fires.
    pub fn plugin_timer_cancel(&mut self, h: Handle) {
        self.plugin.timers.remove(&h);
    }

    /// fd_watch(): fd_ready() while `fd` is readable (events & 1) or
    /// writable (& 2), level-triggered. The source holds its own dup of the
    /// fd, so the plugin may close its copy right after fd_unwatch(), even
    /// from inside fd_ready() (the dup keeps the epoll removal valid).
    pub fn plugin_fd_watch(&mut self, fd: i32, events: u32) -> Handle {
        use std::os::fd::BorrowedFd;
        if fd < 0 || events & 3 == 0 {
            return 0;
        }
        // Safety: the plugin vouches the fd is open for this call; we keep a dup.
        let Ok(dup) = unsafe { BorrowedFd::borrow_raw(fd) }.try_clone_to_owned() else { return 0 };
        let interest = Interest { readable: events & 1 != 0, writable: events & 2 != 0 };
        let h = self.plugin.handles.fresh();
        let generation = self.plugin.generation;
        let uid = self.desk_uid();
        let ready_ = move |state: &mut State, ready: smithay::reexports::calloop::Readiness| {
            if state.plugin.generation != generation || !state.plugin.fd_watches.contains_key(&h) {
                return PostAction::Remove;
            }
            let what = (ready.readable as u32) | ((ready.writable as u32) << 1) | ((ready.error as u32) << 2);
            state.plugin.fd_dispatch = Some((h, false));
            state.plugin_call(|m| {
                if let Some(f) = m.fd_ready {
                    unsafe { f(m.this, h, what) }
                }
            });
            let gone = matches!(state.plugin.fd_dispatch.take(), Some((_, true)));
            if gone { PostAction::Remove } else { PostAction::Continue }
        };
        let token = self.loop_handle.insert_source(Generic::new(dup, interest, Mode::Level), move |ready, _, state: &mut State| {
            Ok(state.on_desk(uid, |s| ready_(s, ready)).unwrap_or(PostAction::Remove))
        });
        match token {
            Ok(t) => {
                self.plugin.fd_watches.insert(h, t);
                h
            }
            Err(e) => {
                tracing::warn!("plugin fd_watch({fd}): {e}");
                0
            }
        }
    }

    pub fn plugin_fd_unwatch(&mut self, h: Handle) {
        let Some(token) = self.plugin.fd_watches.remove(&h) else { return };
        match &mut self.plugin.fd_dispatch {
            // Its own callback: removed when the callback returns.
            Some((d, gone)) if *d == h => *gone = true,
            _ => self.loop_handle.remove(token),
        }
    }

    fn plugin_fd_unwatch_all(&mut self) {
        for (_, token) in std::mem::take(&mut self.plugin.fd_watches) {
            self.loop_handle.remove(token);
        }
    }

    /// A key press, before the compositor's bindings: true if the plugin took it.
    pub fn plugin_key(&mut self, keysym: u32, mods: &ModifiersState) -> bool {
        self.plugin_key_event(keysym, mods, 1)
    }

    /// A window asks to be moved (its titlebar dragged, Mod+drag): true if
    /// the plugin takes it (then its grab carries the pointer).
    pub fn plugin_move_request(&mut self, id: u64) -> bool {
        self.plugin_call(|m| m.move_request.map(|f| unsafe { f(m.this, id) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    pub fn plugin_resize_request(&mut self, id: u64, edges: u32) -> bool {
        self.plugin_call(|m| m.resize_request.map(|f| unsafe { f(m.this, id, edges) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    pub fn plugin_button(&mut self, button: u32, pressed: bool) {
        if self.plugin.is_loaded() {
            self.plugin_now_pointer();
        }
        self.plugin_call(|m| {
            if let Some(f) = m.button {
                unsafe { f(m.this, button, pressed as u32) }
            }
        });
    }

    pub fn plugin_grab_end(&mut self, cancelled: bool) {
        self.plugin.grabbed = false;
        self.plugin.let_go = self.plugin.pointer_at;
        for n in self.wm.nodes.values_mut() {
            n.follows = false;
        }
        for i in self.wm.items.values_mut() {
            i.follow = None;
        }
        self.plugin_call(|m| {
            if let Some(f) = m.grab_end {
                unsafe { f(m.this, cancelled as u32) }
            }
        });
    }

    /// A client asked for a frame of an output (wlr-screencopy): for the
    /// plugin's capture monitor.
    pub fn plugin_capture_frame(&mut self, client: &smithay::reexports::wayland_server::Client, pid: u32, output: &smithay::output::Output, cursor: bool) {
        self.plugin_capture_frame_ext(client, pid, abi::MS_CAPTURE_PROTO_SCREENCOPY, Some(output), 0, cursor);
    }

    /// The same for any capture protocol: an output's frame (its client
    /// wl_output handle goes in `output`), or a window's (`window`, its id).
    pub fn plugin_capture_frame_ext(
        &mut self,
        client: &smithay::reexports::wayland_server::Client,
        pid: u32,
        protocol: u32,
        output: Option<&smithay::output::Output>,
        window: u64,
        cursor: bool,
    ) {
        if !self.plugin.is_loaded() {
            return;
        }
        let c = self.plugin.handles.client(&client.id());
        let target = match output {
            // The client's own wl_output for it (0 if it has none bound).
            Some(output) => {
                let wl_output = output.client_outputs(client).into_iter().next();
                wl_output.map(|o| self.plugin.handles.object(&smithay::reexports::wayland_server::Resource::id(&o))).unwrap_or(0)
            }
            None => window,
        };
        self.plugin_call(|m| {
            if let Some(f) = m.capture_frame {
                unsafe { f(m.this, c, pid, protocol, target, cursor as u32) }
            }
        });
    }

    /// A window's own icon changed (or it was replayed): to the plugin, which
    /// decides what shows (State::toplevel_icon_commit reads it).
    pub fn plugin_window_icon(&mut self, id: u64) {
        if !self.plugin.is_loaded() {
            return;
        }
        let Some(w) = self.wm.get(id) else { return };
        let icon = w.icon.clone().unwrap_or_default();
        let name = MsStr::new(&icon.name);
        let pixels = if icon.rgba.is_empty() { std::ptr::null() } else { icon.rgba.as_ptr() };
        let size = if icon.rgba.is_empty() { 0 } else { icon.size };
        self.plugin_call(|m| {
            if let Some(f) = m.window_icon {
                unsafe { f(m.this, id, name, pixels, size) }
            }
        });
    }

    /// A window asks to be activated with a good token: the plugin's call
    /// whether it gets focus (true when there's no plugin or it doesn't say).
    pub fn plugin_window_activation(&mut self, id: u64, kind: u32, token: MsStr) -> bool {
        if !self.plugin.is_loaded() {
            return true;
        }
        self.plugin_call(|m| match m.window_activation {
            Some(f) => unsafe { f(m.this, id, kind, token) != 0 },
            None => true,
        })
        .unwrap_or(true)
    }

    /// At a toplevel's commit: the xdg-toplevel-icon it has now, when it
    /// changed, kept on the window and handed to the plugin.
    pub fn toplevel_icon_commit(&mut self, surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface) {
        use smithay::reexports::wayland_server::protocol::wl_shm::Format;
        use smithay::wayland::xdg_toplevel_icon::ToplevelIconCachedState;
        use std::hash::{Hash, Hasher};
        let Some(id) = self.wm.find_toplevel(surface) else { return };
        let (key, name, buffers) = smithay::wayland::compositor::with_states(surface, |s| {
            let mut cached = s.cached_state.get::<ToplevelIconCachedState>();
            let cur = cached.current();
            let name = cur.icon_name().map(str::to_owned);
            let buffers: Vec<_> = cur.buffers().iter().map(|(b, _)| b.clone()).collect();
            if name.is_none() && buffers.is_empty() {
                return (0u64, None, buffers);
            }
            let mut h = std::collections::hash_map::DefaultHasher::new();
            name.hash(&mut h);
            for b in &buffers {
                smithay::reexports::wayland_server::Resource::id(b).hash(&mut h);
            }
            (h.finish() | 1, name, buffers)
        });
        if self.wm.get(id).map(|w| w.icon_key) == Some(key) {
            return;
        }
        // The largest picture, BGRA in memory (wl_shm ARGB/XRGB8888, alpha
        // premultiplied) to straight RGBA
        let mut best: Option<(i32, Vec<u8>)> = None;
        for b in &buffers {
            let _ = smithay::wayland::shm::with_buffer_contents(b, |ptr, len, d| {
                let side = d.width.min(d.height);
                if side <= 0 || best.as_ref().is_some_and(|(s, _)| *s >= side) {
                    return;
                }
                let alpha = match d.format {
                    Format::Argb8888 => true,
                    Format::Xrgb8888 => false,
                    _ => return,
                };
                let (w, stride, off) = (side as usize, d.stride as usize, d.offset as usize);
                if off + stride * (w - 1) + w * 4 > len {
                    return;
                }
                let src = unsafe { std::slice::from_raw_parts(ptr, len) };
                let mut out = Vec::with_capacity(w * w * 4);
                for y in 0..w {
                    let row = &src[off + y * stride..off + y * stride + w * 4];
                    for px in row.chunks_exact(4) {
                        let a = if alpha { px[3] } else { 255 };
                        let un = |c: u8| if a == 0 { 0 } else { ((c as u32 * 255 + a as u32 / 2) / a as u32).min(255) as u8 };
                        out.extend_from_slice(&[un(px[2]), un(px[1]), un(px[0]), a]);
                    }
                }
                best = Some((side, out));
            });
        }
        let icon = if name.is_none() && best.is_none() {
            None
        } else {
            let (size, rgba) = best.unwrap_or_default();
            Some(crate::wm::WinIcon { name: name.unwrap_or_default(), rgba, size })
        };
        if let Some(w) = self.wm.get_mut(id) {
            w.icon = icon;
            w.icon_key = key;
        }
        self.plugin_window_icon(id);
    }

    /// A client set the clipboard selection: tell the plugin so it can emit EVENT:CLIPBOARD_OWNER.
    pub fn plugin_clipboard_owner(&mut self, app_id: &str) {
        if !self.plugin.is_loaded() {
            return;
        }
        let s = MsStr::new(app_id);
        self.plugin_call(|m| {
            if let Some(f) = m.clipboard_owner {
                unsafe { f(m.this, s) }
            }
        });
    }

    /// Sets the seat's clipboard selection from the plugin (empty clears it).
    pub fn plugin_clipboard_set(&mut self, items: Vec<(String, Vec<u8>)>) -> bool {
        if items.is_empty() {
            smithay::wayland::selection::data_device::clear_data_device_selection(&self.display_handle, &self.seat);
            return true;
        }
        let mimes: Vec<String> = items.iter().map(|(m, _)| m.clone()).collect();
        smithay::wayland::selection::data_device::set_data_device_selection(&self.display_handle, &self.seat, mimes, items);
        true
    }

    /// A window asks for decorations of its own (server-side): true if the
    /// plugin grants them (it draws them). Without a plugin: no.
    pub fn plugin_decoration(&mut self, id: u64, server_side: bool) -> bool {
        self.plugin_call(|m| m.decoration.map(|f| unsafe { f(m.this, id, server_side as u32) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    /// A window closing, its picture as a node (MS_TAKE_CLOSE): true if the
    /// plugin takes it (it animates and destroys the node).
    pub fn plugin_closing(&mut self, id: u64, node: Handle) -> bool {
        self.plugin_call(|m| m.closing.map(|f| unsafe { f(m.this, id, node) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    /// A question (asks.rs). None: it answers with ms_host.answer. Some: a plugin without `ask`
    /// (or none at all), by the callback of its own the question had.
    pub fn plugin_ask(&mut self, serial: u64, a: &MsAsk) -> Option<bool> {
        if self.plugin_has_ask() {
            self.plugin_call(|m| m.ask.map(|f| unsafe { f(m.this, serial, a) }));
            return None;
        }
        Some(match a.what {
            ASK_MOVE => self.plugin_move_request(a.window),
            ASK_RESIZE => self.plugin_resize_request(a.window, a.arg),
            ASK_DECORATION => self.plugin_decoration(a.window, true),
            ASK_CLOSING => self.plugin_closing(a.window, a.node),
            ASK_ACTIVATION => self.plugin_window_activation(a.window, a.arg, a.token),
            _ => false,
        })
    }

    pub fn plugin_has_ask(&self) -> bool {
        self.plugin.loaded.as_ref().is_some_and(|l| l.module.ask.is_some())
    }

    /// A new luminance grid of the primary output, to the plugin.
    pub fn plugin_luminance(&mut self) {
        let Some(g) = self.luminance.grid.take() else { return };
        self.plugin_call(|m| {
            if let Some(f) = m.luminance {
                unsafe { f(m.this, g.cells.as_ptr(), g.w, g.h, g.out_w, g.out_h) }
            }
        });
    }

    /// What came to rest and where the camera went in the last tick.
    pub fn plugin_animation_events(&mut self) {
        let settled = std::mem::take(&mut self.wm.settled);
        let camera = std::mem::take(&mut self.wm.camera_events);
        if !self.plugin.is_loaded() {
            return;
        }
        for s in settled {
            let h = match s {
                crate::wm::Settled::Surface(id) => self.plugin.handles.object(&id),
                crate::wm::Settled::Node(h) => h,
            };
            self.plugin_call(|m| {
                if let Some(f) = m.settled {
                    unsafe { f(m.this, h) }
                }
            });
        }
        // Only the last report of the tick matters.
        if let Some(rest) = camera.last().copied() {
            let (position, zoom) = (self.wm.camera.value, self.wm.zoom());
            self.plugin_call(|m| {
                if let Some(f) = m.camera {
                    unsafe { f(m.this, position, zoom, rest as u32) }
                }
            });
        }
    }

    /// Input happened (module `activity`), rate-limited to one call per
    /// 200 ms: the first input after a quiet spell always goes through.
    pub fn plugin_activity(&mut self) {
        let now = std::time::Instant::now();
        if self.plugin.last_activity.is_some_and(|t| now.duration_since(t) < std::time::Duration::from_millis(200)) {
            return;
        }
        self.plugin.last_activity = Some(now);
        self.plugin_call(|m| m.activity.map(|f| unsafe { f(m.this) }));
    }

    /// A scroll, before any client (module `axis`): true if the plugin took it.
    pub fn plugin_axis(&mut self, dx: f64, dy: f64, v120_x: i32, v120_y: i32, source: u32) -> bool {
        if !self.plugin.is_loaded() {
            return false;
        }
        self.plugin_now_pointer();
        self.plugin_call(|m| m.axis.map(|f| unsafe { f(m.this, dx, dy, v120_x, v120_y, source) } != 0).unwrap_or(false)).unwrap_or(false)
    }

    /// The overview is the plugin's (MS_TAKE_OVERVIEW).
    pub fn plugin_overview(&self) -> bool {
        self.plugin.is_loaded() && self.wm.takeover & TAKE_OVERVIEW != 0
    }

    /// A key the plugin let through was released (informational: the
    /// client gets the release either way).
    pub fn plugin_key_release(&mut self, keysym: u32, mods: &ModifiersState) {
        self.plugin_key_event(keysym, mods, 0);
    }

    /// ms_module.key_gesture: sticky modifiers held (MS_KEY_LATCHED), a
    /// modifier double-tapped, the Caps Lock key as an action.
    pub fn plugin_key_gesture(&mut self, what: u32, mods: u32) {
        if !self.plugin.is_loaded() {
            return;
        }
        self.plugin_call(|module| {
            if let Some(f) = module.key_gesture {
                unsafe { f(module.this, what, mods) }
            }
        });
    }

    /// A swallowed key was released (the plugin took its press, or a binding did).
    pub fn plugin_key_up(&mut self, keysym: u32, mods: &ModifiersState) {
        if !self.plugin.is_loaded() {
            return;
        }
        let m = self.mod_bits(mods);
        self.plugin_call(|module| {
            if let Some(f) = module.key_up {
                unsafe { f(module.this, keysym, m) }
            }
        });
    }

    pub(crate) fn plugin_key_event(&mut self, keysym: u32, mods: &ModifiersState, pressed: u32) -> bool {
        if !self.plugin.is_loaded() {
            return false;
        }
        let m = self.mod_bits(mods);
        self.plugin_key_raw(keysym, m, pressed)
    }

    /// The ms_mod bits of the modifiers as they are.
    pub(crate) fn mod_bits(&self, mods: &ModifiersState) -> u32 {
        let mut m = 0;
        if mods.shift {
            m |= MOD_SHIFT;
        }
        if mods.ctrl {
            m |= MOD_CTRL;
        }
        if mods.alt {
            m |= MOD_ALT;
        }
        if mods.logo {
            m |= MOD_LOGO;
        }
        if self.main_mod(mods) {
            m |= MOD_MAIN;
        }
        m
    }

    /// The key callback with ms_mod bits as they are (also the PluginKey test request).
    pub fn plugin_key_raw(&mut self, keysym: u32, mods: u32, pressed: u32) -> bool {
        if !self.plugin.is_loaded() {
            return false;
        }
        let miss = pressed == 1 && self.key_rules_miss(keysym, mods);
        let taken = self
            .plugin_call(|module| module.key.map(|f| unsafe { f(module.this, keysym, mods, pressed) } != 0).unwrap_or(false))
            .unwrap_or(false)
            && pressed == 1;
        if taken && miss {
            tracing::error!("key rules: taken, and no rule names it: {keysym:#x} mods {mods:#x}");
        }
        taken
    }

    /// A key one of its rules names (key_rules.rs): it answers with key_answer. False: nobody to ask.
    pub fn plugin_key_ask(&mut self, serial: u64, keysym: u32, mods: u32) -> bool {
        self.plugin_call(|m| m.key_ask.map(|f| unsafe { f(m.this, serial, keysym, mods) }).is_some()).unwrap_or(false)
    }

    /// `myshell-core msg plugin ...`: "reload" and "status" are the
    /// compositor's; anything else goes to the plugin.
    pub fn plugin_command(&mut self, command: &str) -> String {
        match command.trim() {
            "reload" if self.plugin_asks_commands() => self.plugin_command_now("reload"), // the interface behind it
            "reload" => {
                self.plugin_reload_now();
                self.plugin_status()
            }
            "status" if self.plugin_asks_commands() => format!("{}\n{}", self.plugin_status(), self.plugin_command_now("status")),
            "status" => self.plugin_status(),
            cmd => self.plugin_command_now(cmd),
        }
    }

    /// Its commands are answered later (ms_module.command_ask).
    fn plugin_asks_commands(&self) -> bool {
        self.plugin.loaded.as_ref().is_some_and(|l| l.module.command_ask.is_some())
    }

    /// The same for an IPC client. None: the answer comes with `serial` (ipc_command_answer).
    pub fn plugin_command_ask(&mut self, serial: u64, command: &str) -> Option<String> {
        let cmd = command.trim();
        if matches!(cmd, "reload" | "status") || !self.plugin_asks_commands() {
            return Some(self.plugin_command(cmd));
        }
        self.plugin_call(|m| m.command_ask.map(|f| unsafe { f(m.this, serial, MsStr::new(cmd)) }));
        None
    }

    fn plugin_command_now(&mut self, cmd: &str) -> String {
        let mut out = String::new();
        let ptr = &mut out as *mut String as *mut c_void;
        let done = self.plugin_call(|m| {
            if let Some(f) = m.command {
                unsafe { f(m.this, MsStr::new(cmd), Some(collect_reply), ptr) }
            }
        });
        if done.is_none() {
            return "no plugin loaded".into();
        }
        out
    }

    fn plugin_status(&self) -> String {
        let p = &self.plugin;
        format!(
            "plugin: {}\nloaded: {} (generation {})\nglobals: {}\nprotocol objects: {}\nsocket listeners: {}, connections: {}\ntimers: {}\ncanvases: {}, held under a full-screen window: {}{}",
            p.path.as_deref().map_or("(none)".into(), |p| p.display().to_string()),
            p.is_loaded(),
            p.generation,
            p.bridge.globals.keys().cloned().collect::<Vec<_>>().join(", "),
            p.bridge.objects.len(),
            p.sockets.listeners.len(),
            p.sockets.conns.len(),
            p.timers.len(),
            self.wm.nodes.values().filter(|n| n.canvas.is_some()).count(),
            self.wm.nodes.iter().filter(|(h, n)| self.fx.node_covered(**h) && n.canvas.as_ref().is_some_and(|c| c.held())).count(),
            // (Why the desktop was drawn under a full-screen window, since the start: render/cover.rs.)
            self.fx.misses().iter().map(|(why, n)| format!("\nfull screen, not covering ({n} frames): {why}")).collect::<String>(),
        )
    }

    pub fn plugin_surface_info(&mut self, h: Handle) -> Option<MsSurfaceInfo> {
        let id = self.plugin.handles.object_id(h)?;
        if id.interface().name != "wl_surface" {
            return None;
        }
        let surface = WlSurface::from_id(&self.display_handle, id).ok()?;
        let dh = self.display_handle.clone();
        let pid = client_pid_cached(&mut self.plugin.pids, &dh, surface.client().map(|c| c.id()));
        let mut info = MsSurfaceInfo { kind: SURFACE_OTHER, layer: 0, window_id: 0, name_space: MsStr::EMPTY, pid, reserved: 0 };
        if let Some(w) = self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == &surface) {
            info.kind = SURFACE_TOPLEVEL;
            info.window_id = w.id;
            return Some(info);
        }
        for o in &self.outputs {
            let map = layer_map_for_output(o);
            if let Some(l) = map.layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL) {
                info.kind = SURFACE_LAYER;
                info.layer = layer_kind(l.layer());
                let ns = l.namespace().as_bytes().to_vec();
                info.name_space = MsStr::from_bytes(&ns);
                self.plugin.scratch.push(ns);
                return Some(info);
            }
        }
        if self.popups.find_popup(&surface).is_some() {
            info.kind = SURFACE_POPUP;
        }
        Some(info)
    }

    /// A plugin call that may change what shows: a frame only if it did
    /// (`changed`), so the same values set again (each timer tick, each
    /// camera frame) compose nothing. `msg commits` counts the calls per
    /// function ("plugin <what>": calls, and those that changed something).
    pub(crate) fn asked(&mut self, what: &'static str, changed: bool) {
        let c = self.commit_counts.entry(format!("plugin {what}")).or_default();
        c.0 += 1;
        if changed {
            c.1 += 1;
            self.needs_redraw = true;
        }
    }

    /// ms_host.item_set: a plugin's properties for one surface's item.
    /// ms_host.item_set; `exact`: the rect with fractions (item_rect_f), in
    /// place of `item.rect`.
    pub fn plugin_item_set(&mut self, h: Handle, item: &MsItem, exact: Option<[f32; 4]>) -> bool {
        use crate::scene::{ItemProps, Material, Space};
        use stillwater_common::motion::{Curve, RectSpring, Spring};
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let win = self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == &surface).map(|w| w.id);
        let layer_geo = if win.is_none() {
            self.outputs.iter().find_map(|o| {
                let map = layer_map_for_output(o);
                let l = map.layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL)?;
                map.layer_geometry(l)
            })
        } else {
            None
        };
        if win.is_none() && layer_geo.is_none() {
            return false;
        }
        let (set, clear) = (item.set, item.clear);
        // The item as it was: a frame only if this call changed it.
        let before = self.wm.items.get(&id).cloned();
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        props.instant = item.curve == 99;
        props.curve = match item.curve {
            1 => Some(Curve::WindowMorph),
            2 => Some(Curve::WindowResize),
            3 => Some(Curve::WindowOpen),
            4 => Some(Curve::Minimize),
            5 => Some(Curve::Workspace),
            6 => Some(Curve::Overview),
            7 => Some(Curve::Hero),
            8 => Some(Curve::WindowFade),
            _ => props.curve,
        };
        props.firm = item.firm != 0;
        let instant = props.instant || !self.wm.effects.animations;
        let from = props.follow_from.take();
        if (set | clear) & ITEM_RECT != 0 {
            props.follow = None;
        }

        if clear & ITEM_RECT != 0 {
            props.rect = None;
            props.rect_exact = false;
            props.layer_rect = None;
        }
        if clear & ITEM_Z != 0 {
            props.z = None;
        }
        if clear & ITEM_RADIUS != 0 {
            props.radius = None;
        }
        if clear & ITEM_MATERIAL != 0 {
            props.material = None;
        }
        if clear & ITEM_RIM != 0 {
            props.rim = None;
            props.rim_ring = None;
        }
        if clear & ITEM_OPACITY != 0 {
            props.opacity = None;
        }
        if clear & ITEM_CONTENT_OPACITY != 0 {
            props.content_opacity = None;
        }
        if clear & ITEM_SPACE != 0 {
            props.space = None;
        }
        if clear & ITEM_INPUT != 0 {
            props.passthrough = None;
            props.keyless = false;
        }
        if clear & ITEM_CONFIGURE != 0 {
            props.configure = None;
        }
        if clear & ITEM_SHADOW != 0 {
            props.shadow = None;
        }
        if clear & ITEM_ORDER != 0 {
            props.order = None;
        }

        let r = item.rect;
        let rect = match exact {
            Some(e) => [e[0], e[1], e[2].max(1.0), e[3].max(1.0)],
            None => [r.x as f32, r.y as f32, r.w.max(1) as f32, r.h.max(1) as f32],
        };
        let rect = match from {
            Some(from) if set & ITEM_RECT != 0 => {
                props.follow = self.plugin.grabbed.then_some((rect, from));
                moved(rect, from, self.plugin.follow_at(), exact.is_some())
            }
            _ => rect,
        };
        if set & ITEM_RECT != 0 {
            props.rect = Some(rect);
            props.rect_exact = exact.is_some();
            if let Some(g) = layer_geo {
                let spring = props.layer_rect.get_or_insert_with(|| RectSpring::new(crate::wm::rect_f(g)));
                spring.set_target(rect);
                if instant {
                    spring.reset(rect);
                }
            }
        }
        let animate = |s: &mut Option<Spring>, from: f32, to: f32| {
            let sp = s.get_or_insert_with(|| Spring::new(from));
            sp.target = to;
            if instant {
                sp.reset(to);
            }
        };
        if set & ITEM_Z != 0 {
            animate(&mut props.z, item.z, item.z);
        }
        if set & ITEM_OPACITY != 0 {
            animate(&mut props.opacity, 1.0, item.opacity.clamp(0.0, 1.0));
        }
        if set & ITEM_RADIUS != 0 {
            props.radius = Some(item.radius.max(0.0));
        }
        if set & ITEM_MATERIAL != 0 {
            props.material = Some(Material::from_abi(item.material));
        }
        if set & ITEM_RIM != 0 {
            props.rim = Some(item.rim != 0);
            props.rim_ring = Some(item.rim != RIM_BLOOM);
        }
        if set & ITEM_CONTENT_OPACITY != 0 {
            props.content_opacity = Some(item.content_opacity.clamp(0.0, 1.0));
        }
        if set & ITEM_INPUT != 0 {
            props.passthrough = Some(item.input == INPUT_PASSTHROUGH);
            props.keyless = item.input == INPUT_KEYLESS;
        }
        if set & ITEM_CONFIGURE != 0 {
            // (An app makes a picture of the size it is told: no wild one; 0x0 leaves the size to the app.)
            let most = self.outputs.iter().filter_map(|o| o.current_mode()).fold(4096, |m, d| m.max(2 * d.size.w.max(d.size.h)));
            props.configure = if item.configure_w <= 0 || item.configure_h <= 0 {
                Some((0, 0))
            } else {
                Some((item.configure_w.min(most), item.configure_h.min(most)))
            };
        }
        if set & ITEM_SHADOW != 0 {
            props.shadow = Some(item.shadow != 0);
        }
        if set & ITEM_ORDER != 0 {
            props.order = Some(item.order);
        }
        let space = if set & ITEM_SPACE != 0 {
            let sp = crate::scene::Space::from_abi(item.space);
            props.space = Some(sp);
            Some(sp)
        } else if clear & ITEM_SPACE != 0 {
            Some(Space::Workspace(usize::MAX))
        } else {
            None
        };
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }

        if let Some(wid) = win {
            if let Some(sp) = space {
                self.set_window_space(wid, sp);
            }
            if set & (ITEM_RECT | ITEM_CONFIGURE) != 0 || clear & (ITEM_RECT | ITEM_CONFIGURE) != 0 {
                self.wm.relayout();
            }
            self.wm.ipc_dirty = true;
        }
        let changed = self.wm.items.get(&id) != before.as_ref();
        self.asked("item_set", changed);
        true
    }

    /// ms_host.item_shape: the rounded rect inside an item its shadow,
    /// material and rim are drawn in (None: the whole item).
    /// A SNAPSHOT node's picture: the surface (tree) as it is now, cropped
    /// to `crop` (surface-local; default: a window's geometry, else the
    /// whole tree).
    pub fn plugin_node_snapshot(&mut self, node: Handle, h: Handle, crop: Option<smithay::utils::Rectangle<i32, smithay::utils::Logical>>) -> bool {
        if !self.wm.nodes.contains_key(&node) {
            return false;
        }
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id) else { return false };
        let geo = crop.filter(|c| c.size.w > 0 && c.size.h > 0).unwrap_or_else(|| {
            match self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == &surface) {
                Some(w) => w.window.geometry(),
                None => smithay::desktop::utils::bbox_from_surface_tree(&surface, (0, 0)),
            }
        });
        let scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        let Some(renderer) = self.backend.renderer() else { return false };
        let Some(texture) = crate::render::snapshot(renderer, &surface, geo, scale) else { return false };
        let serial = self.wm.next_snapshot_serial();
        let of = self.window_of(&surface);
        if let Some(n) = self.wm.nodes.get_mut(&node) {
            n.picture_win = of;
            n.picture = Some((texture, serial));
        }
        self.needs_redraw = true;
        true
    }

    /// A SNAPSHOT node's picture from the plugin's own pixels (RGBA bytes,
    /// premultiplied, rows top first).
    pub fn plugin_node_pixels(&mut self, node: Handle, w: i32, h: i32, rgba: &[u8]) -> bool {
        use smithay::backend::allocator::Fourcc;
        use smithay::backend::renderer::ImportMem;
        if !self.wm.nodes.contains_key(&node) {
            return false;
        }
        let Some(renderer) = self.backend.renderer() else { return false };
        if !crate::render::blur::room_for(w, h) {
            return false;
        }
        let Ok(texture) = renderer.import_memory(rgba, Fourcc::Abgr8888, (w, h).into(), false) else { return false };
        crate::render::blur::set_clamp(renderer, &texture);
        let serial = self.wm.next_snapshot_serial();
        if let Some(n) = self.wm.nodes.get_mut(&node) {
            n.picture_win = None;
            n.picture = Some((texture, serial));
        }
        self.needs_redraw = true;
        true
    }

    /// The window a surface is part of: its own, a subsurface's or a pop-up's.
    fn window_of(&self, surface: &WlSurface) -> Option<u64> {
        let mut root = crate::state::root_surface(surface);
        if let Some(popup) = self.popups.find_popup(&root) {
            root = smithay::desktop::find_popup_root_surface(&popup).ok()?;
        }
        self.wm.find_toplevel(&root)
    }

    /// window_capture_hide(): a window (and its dialogs) out of every screen
    /// capture, or back in.
    pub fn plugin_window_capture_hide(&mut self, id: u64, on: bool) -> bool {
        match self.wm.set_capture_hidden(id, on) {
            None => return false,
            Some(true) => self.capture_hidden_changed(),
            Some(false) => {}
        }
        true
    }

    /// Wm::capture_hidden changed: the captures that run show it at once.
    pub fn capture_hidden_changed(&mut self) {
        self.screencopy.set_hidden(&self.wm.capture_hidden, self.outputs.iter());
        self.needs_redraw = true;
    }

    /// A window's (or any surface tree's) picture as it is now, read back
    /// into a sealed-size memfd (ABGR8888, premultiplied): CAPTURE_WINDOW.
    pub fn plugin_surface_capture(&mut self, h: Handle) -> Option<crate::plugin::abi::MsCapture> {
        use smithay::backend::allocator::Fourcc;
        use smithay::backend::renderer::{Bind, ExportMem, Texture};
        if self.wm.locked {
            return None;
        }
        let id = self.plugin.handles.object_id(h)?;
        if id.interface().name != "wl_surface" {
            return None;
        }
        let surface = WlSurface::from_id(&self.display_handle, id).ok()?;
        if self.window_of(&surface).is_some_and(|w| self.wm.capture_hidden.contains(&w)) {
            return None;
        }
        let geo = match self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == &surface) {
            Some(w) => w.window.geometry(),
            None => smithay::desktop::utils::bbox_from_surface_tree(&surface, (0, 0)),
        };
        let scale = self.primary_output().map(|o| o.current_scale().fractional_scale()).unwrap_or(1.0);
        let renderer = self.backend.renderer()?;
        let mut tex = crate::render::snapshot(renderer, &surface, geo, scale)?;
        let size = tex.size();
        let mapping = {
            let fb = renderer.bind(&mut tex).ok()?;
            renderer.copy_framebuffer(&fb, smithay::utils::Rectangle::from_size(size), Fourcc::Abgr8888).ok()?
        };
        let px = renderer.map_texture(&mapping).ok()?;
        capture_memfd(px, size.w as usize, size.h as usize, scale)
    }

    /// The primary output and `region` (logical px; None: all of it) in its
    /// physical px, clipped to it; None if nothing is left (output_capture,
    /// record_size, record_start: the same rounding everywhere).
    pub fn capture_region(&self, region: Option<abi::MsRect>) -> Option<(smithay::output::Output, smithay::utils::Rectangle<i32, smithay::utils::Physical>)> {
        let output = self.primary_output().cloned()?;
        let mode = output.current_mode()?;
        let full = output.current_transform().transform_size(mode.size);
        let scale = output.current_scale().fractional_scale();
        let whole = smithay::utils::Rectangle::<i32, smithay::utils::Physical>::from_size(full);
        // What the interface has of it (osk.rs).
        let left = self.wm.inset_of(smithay::utils::Rectangle::from_size(self.output_geometry(&output).size));
        let region = match region {
            None if self.wm.inset != [0; 4] => Some(abi::MsRect { x: 0, y: 0, w: left.size.w, h: left.size.h }),
            r => r,
        };
        let r = match region.map(|r| abi::MsRect { x: r.x + left.loc.x, y: r.y + left.loc.y, ..r }) {
            None => whole,
            Some(r) => {
                let x0 = (r.x as f64 * scale).round() as i32;
                let y0 = (r.y as f64 * scale).round() as i32;
                let x1 = ((r.x + r.w) as f64 * scale).round() as i32;
                let y1 = ((r.y + r.h) as f64 * scale).round() as i32;
                smithay::utils::Rectangle::from_extremities((x0, y0), (x1, y1)).intersection(whole)?
            }
        };
        (r.size.w > 0 && r.size.h > 0).then_some((output, r))
    }

    /// record_start(): `command` spawned with a pipe on its stdin, the region's
    /// frames written to it (record.rs) until record_stop() or it goes away. The
    /// handle is a process handle (process_exit, replayed with `tag`).
    pub fn plugin_record_start(&mut self, region: Option<abi::MsRect>, cursor: bool, fps: u32, command: &str, tag: Vec<u8>) -> Handle {
        let picked = self.plugin.handles.take_picked();
        let h = self.record_start(region, cursor, fps, command, tag, picked);
        // The plugin has its number already: a recording that didn't start is one that ended.
        if let (0, Some(p)) = (h, picked) {
            let uid = self.desk_uid();
            self.loop_handle.insert_idle(move |state| {
                state.on_desk(uid, |s| {
                    s.plugin_call(|m| {
                        if let Some(f) = m.process_exit {
                            unsafe { f(m.this, p, -1) }
                        }
                    })
                });
            });
        }
        h
    }

    fn record_start(&mut self, region: Option<abi::MsRect>, cursor: bool, fps: u32, command: &str, tag: Vec<u8>, picked: Option<Handle>) -> Handle {
        if self.plugin.painting || self.wm.locked || self.desk_away {
            return 0;
        }
        let Some((output, r)) = self.capture_region(region) else { return 0 };
        let Some(mut child) = self.spawn_child_io(command, true) else { return 0 };
        let Some(stdin) = child.stdin.take() else {
            let _ = child.kill();
            return 0;
        };
        let handle = picked.unwrap_or_else(|| self.plugin.handles.fresh());
        self.plugin.processes.insert(handle, Process { child, tag });
        tracing::info!("recording {handle}: {}x{} at {},{} ({fps} fps)", r.size.w, r.size.h, r.loc.x, r.loc.y);
        self.screencopy.recordings.push(crate::record::Recording::start(handle, output, r, cursor, fps, stdin));
        self.needs_redraw = true;
        handle
    }

    /// record_stop(): the last frame again, then the encoder's stdin closes.
    pub fn plugin_record_stop(&mut self, h: Handle) -> bool {
        let Some(r) = self.screencopy.recordings.iter_mut().find(|r| r.handle == h) else { return false };
        r.stop();
        let alive = !r.ended();
        self.screencopy.recordings.retain(|r| r.handle != h);
        alive
    }

    /// A frame a recording is owed (a change came too soon after the last one):
    /// a redraw once its rate allows.
    fn record_wake(&mut self) {
        let now: Duration = self.clock.now().into();
        let mut waits = Vec::new();
        for r in self.screencopy.recordings.iter_mut().filter(|r| r.owed && !r.wake_pending) {
            r.wake_pending = true;
            waits.push((r.handle, r.wait(now)));
        }
        for (h, wait) in waits {
            let _ = self.loop_handle.insert_source(Timer::from_duration(wait.max(Duration::from_millis(1))), move |_, _, state: &mut State| {
                if let Some(r) = state.screencopy.recordings.iter_mut().find(|r| r.handle == h) {
                    r.wake_pending = false;
                    state.needs_redraw = true;
                }
                TimeoutAction::Drop
            });
        }
    }

    /// output_capture(): the primary output's `region` (logical px; None:
    /// all of it), served after its next frame (screencopy.rs).
    pub fn plugin_output_capture(&mut self, region: Option<abi::MsRect>, cursor: bool) -> Handle {
        if self.plugin.painting || self.wm.locked || self.desk_away {
            return 0;
        }
        let Some((output, r)) = self.capture_region(region) else { return 0 };
        let handle = self.plugin.handles.fresh();
        self.screencopy.plugin_pending.push(crate::screencopy::PluginCopy { handle, output, region: r, cursor });
        self.needs_redraw = true;
        handle
    }

    /// Captures served since the last look, to the plugin.
    pub fn plugin_captured(&mut self) {
        if self.screencopy.plugin_done.is_empty() {
            return;
        }
        for (h, cap) in std::mem::take(&mut self.screencopy.plugin_done) {
            let mut delivered = false;
            self.plugin_call(|m| {
                if let Some(f) = m.output_captured {
                    delivered = true;
                    match &cap {
                        Some(c) => unsafe { f(m.this, h, c) },
                        None => unsafe { f(m.this, h, std::ptr::null()) },
                    }
                }
            });
            if let (false, Some(c)) = (delivered, cap) {
                // Safety: nobody took it.
                unsafe { libc::close(c.fd) };
            }
        }
    }

    pub fn plugin_item_shape(&mut self, h: Handle, shape: Option<[f32; 4]>, radius: f32, strength: f32) -> bool {
        use crate::scene::ItemProps;
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let is_window = self.wm.wins.iter().any(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        if !is_window && !is_layer {
            return false;
        }
        // The item as it was: a frame only if this call changed it.
        let before = self.wm.items.get(&id).cloned();
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        props.shape = shape.map(|s| (s, radius));
        props.shadow_strength = Some(strength).filter(|s| (*s - 1.0).abs() > 1e-4);
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        let changed = self.wm.items.get(&id) != before.as_ref();
        self.asked("item_shape", changed);
        true
    }

    /// item_glass_boxes: glass only in these boxes (surface-local; a
    /// window's are moved to its geometry's, as its rect is). None: whole.
    pub fn plugin_item_glass_boxes(&mut self, h: Handle, boxes: Vec<[f32; 4]>) -> bool {
        use crate::scene::ItemProps;
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let window = self.wm.wins.iter().find(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        let (dx, dy) = match window {
            Some(w) => {
                let g = w.window.geometry();
                (g.loc.x as f32, g.loc.y as f32)
            }
            None if is_layer => (0.0, 0.0),
            None => return false,
        };
        // The item as it was: a frame only if this call changed it.
        let before = self.wm.items.get(&id).cloned();
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        props.glass_boxes = (!boxes.is_empty()).then(|| boxes.iter().map(|b| [b[0] - dx, b[1] - dy, b[2], b[3]]).collect());
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        let changed = self.wm.items.get(&id) != before.as_ref();
        self.asked("item_glass_boxes", changed);
        true
    }

    /// item_frame: the plugin's titlebar is `top` px over a window, whose content and glass are cut to a
    /// radius per corner; None: one radius again.
    pub fn plugin_item_frame(&mut self, h: Handle, top: f32, corners: Option<[f32; 4]>) -> bool {
        use crate::scene::ItemProps;
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if !self.wm.wins.iter().any(|w| w.toplevel().wl_surface().id() == id) {
            return false;
        }
        let changed = self.wm.items.get(&id).map_or((0.0, None), |p| (p.frame_top, p.corners)) != (top, corners);
        if changed {
            let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
            props.corners = corners;
            props.frame_top = top;
            if props.is_empty() && !props.animating() {
                self.wm.items.remove(&id);
            }
        }
        self.asked("item_frame", changed);
        true
    }

    /// item_reveal: the item's content cut to a springing box (item-local).
    pub fn plugin_item_reveal(&mut self, h: Handle, spec: Option<crate::scene::RevealSpec>) -> bool {
        use crate::scene::ItemProps;
        // A node (a canvas): its own reveal.
        if self.wm.nodes.contains_key(&h) {
            let instant_all = !self.wm.effects.animations;
            if let Some(n) = self.wm.nodes.get_mut(&h) {
                set_reveal(&mut n.reveal, spec, instant_all);
            }
            self.needs_redraw = true;
            return true;
        }
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let is_window = self.wm.wins.iter().any(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        if !is_window && !is_layer {
            return false;
        }
        let instant_all = !self.wm.effects.animations;
        // The item as it was: a frame only if this call changed it.
        let before = self.wm.items.get(&id).cloned();
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        set_reveal(&mut props.reveal, spec, instant_all);
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        let changed = self.wm.items.get(&id) != before.as_ref();
        self.asked("item_reveal", changed);
        true
    }

    /// item_edge_outline: a window's or layer's declared outline (item px); None clears.
    pub fn plugin_item_edge(&mut self, h: Handle, edge: Option<crate::scene::EdgeOutline>) -> bool {
        use crate::scene::ItemProps;
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let is_window = self.wm.wins.iter().any(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        if !is_window && !is_layer {
            return false;
        }
        let before = self.wm.items.get(&id).map(|p| p.edge.clone());
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        props.edge = edge;
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        let changed = self.wm.items.get(&id).map(|p| p.edge.clone()) != before;
        if changed {
            self.needs_redraw = true;
        }
        true
    }

    /// item_shroud: a window's or layer's cover under adaptive brightness's
    /// shroud; None: the default.
    pub fn plugin_item_shroud(&mut self, h: Handle, cover: Option<f32>) -> bool {
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let is_window = self.wm.wins.iter().any(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        if !is_window && !is_layer {
            return false;
        }
        let props = self.wm.items.entry(id.clone()).or_default();
        props.cover = cover;
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        true
    }

    /// item_fx_opacity: a window's or layer's glass and rim faded to `fx`
    /// on `curve` (from 1 the first time), its shadow and content kept; None: off.
    pub fn plugin_item_fx_opacity(&mut self, h: Handle, fx: Option<f32>, curve: Option<stillwater_common::motion::Curve>, instant: bool) -> bool {
        use crate::scene::ItemProps;
        use stillwater_common::motion::Spring;
        let Some(id) = self.plugin.handles.object_id(h) else { return false };
        if id.interface().name != "wl_surface" {
            return false;
        }
        let Ok(surface) = WlSurface::from_id(&self.display_handle, id.clone()) else { return false };
        let is_window = self.wm.wins.iter().any(|w| w.toplevel().wl_surface() == &surface);
        let is_layer = self.outputs.iter().any(|o| layer_map_for_output(o).layer_for_surface(&surface, WindowSurfaceType::TOPLEVEL).is_some());
        if !is_window && !is_layer {
            return false;
        }
        let instant = instant || !self.wm.effects.animations;
        // The item as it was: a frame only if this call changed it.
        let before = self.wm.items.get(&id).cloned();
        let props = self.wm.items.entry(id.clone()).or_insert_with(ItemProps::default);
        match fx {
            None => props.fx_opacity = None,
            Some(v) => {
                let sp = props.fx_opacity.get_or_insert_with(|| Spring::new(1.0));
                sp.target = v;
                if instant {
                    sp.reset(v);
                }
                props.fx_curve = curve;
            }
        }
        if props.is_empty() && !props.animating() {
            self.wm.items.remove(&id);
        }
        let changed = self.wm.items.get(&id) != before.as_ref();
        self.asked("item_fx_opacity", changed);
        true
    }

    /// A window onto a workspace, or fixed to the screen (out of the tiling).
    /// `Workspace(usize::MAX)`: back to wherever it was, on the camera.
    fn set_window_space(&mut self, id: u64, space: crate::scene::Space) {
        use crate::scene::Space;
        let Some(w) = self.wm.get_mut(id) else { return };
        let (ws, was_output) = (w.ws, w.output);
        match space {
            // A window has no camera space: fixed to the screen. On an
            // extra output: fixed to that one's screen.
            Space::Screen | Space::Camera => self.wm.set_screen_fixed(id, true, 0),
            Space::Output(o) => self.wm.set_screen_fixed(id, true, o),
            Space::Workspace(n) => {
                self.wm.set_screen_fixed(id, false, 0);
                if n != usize::MAX && n != ws {
                    self.wm.move_to_workspace(id, n);
                }
            }
        }
        self.wm.relayout();
        let now_output = self.wm.get(id).map_or(0, |w| w.output);
        if now_output != was_output {
            self.window_output_changed(id);
        }
    }

    pub fn client_pid(&mut self, client: &ClientId) -> u32 {
        let dh = self.display_handle.clone();
        client_pid_cached(&mut self.plugin.pids, &dh, Some(client.clone()))
    }
}

/// The GL state smithay's renderer relies on, back after the plugin's
/// paint (Skia leaves programs, VAOs, samplers, pixel-buffer bindings,
/// enabled vertex arrays and blend modes behind). Smithay sets viewport,
/// scissor and blending at each frame's start and binds its own program,
/// textures and buffers per draw.
pub(crate) unsafe fn reset_gl(gl: &smithay::backend::renderer::gles::ffi::Gles2) {
    use smithay::backend::renderer::gles::ffi;
    // No flush: one context, so smithay's commands run after the plugin's
    // in order (Skia's flushAndSubmit has submitted them anyway).
    gl.BindFramebuffer(ffi::FRAMEBUFFER, 0);
    if gl.BindVertexArray.is_loaded() {
        gl.BindVertexArray(0);
    }
    gl.UseProgram(0);
    gl.BindBuffer(ffi::ARRAY_BUFFER, 0);
    gl.BindBuffer(ffi::ELEMENT_ARRAY_BUFFER, 0);
    gl.BindBuffer(ffi::PIXEL_PACK_BUFFER, 0);
    gl.BindBuffer(ffi::PIXEL_UNPACK_BUFFER, 0);
    gl.BindRenderbuffer(ffi::RENDERBUFFER, 0);
    // Asked once: a query per paint is a round trip into the driver.
    static ATTRIBS: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    let attribs = *ATTRIBS.get_or_init(|| {
        let mut n = 0;
        gl.GetIntegerv(ffi::MAX_VERTEX_ATTRIBS, &mut n);
        n.clamp(0, 32) as u32
    });
    for i in 0..attribs {
        gl.DisableVertexAttribArray(i);
    }
    let sampler = gl.BindSampler.is_loaded();
    for unit in (0..8u32).rev() {
        gl.ActiveTexture(ffi::TEXTURE0 + unit);
        gl.BindTexture(ffi::TEXTURE_2D, 0);
        if sampler {
            gl.BindSampler(unit, 0);
        }
    }
    gl.Disable(ffi::DEPTH_TEST);
    gl.Disable(ffi::STENCIL_TEST);
    gl.Disable(ffi::CULL_FACE);
    gl.Disable(ffi::POLYGON_OFFSET_FILL);
    gl.Disable(ffi::SAMPLE_ALPHA_TO_COVERAGE);
    gl.Disable(ffi::SAMPLE_COVERAGE);
    gl.Disable(ffi::DITHER);
    gl.FrontFace(ffi::CCW);
    gl.ColorMask(ffi::TRUE, ffi::TRUE, ffi::TRUE, ffi::TRUE);
    gl.DepthMask(ffi::TRUE);
    gl.StencilMask(0xffff_ffff);
    gl.PixelStorei(ffi::UNPACK_ALIGNMENT, 4);
    gl.PixelStorei(ffi::PACK_ALIGNMENT, 4);
    gl.PixelStorei(ffi::UNPACK_ROW_LENGTH, 0);
    gl.PixelStorei(ffi::UNPACK_SKIP_ROWS, 0);
    gl.PixelStorei(ffi::UNPACK_SKIP_PIXELS, 0);
    gl.PixelStorei(ffi::PACK_ROW_LENGTH, 0);
    gl.PixelStorei(ffi::PACK_SKIP_ROWS, 0);
    gl.PixelStorei(ffi::PACK_SKIP_PIXELS, 0);
    gl.BlendEquation(ffi::FUNC_ADD);
    gl.BlendFunc(ffi::ONE, ffi::ONE_MINUS_SRC_ALPHA);
    gl.Enable(ffi::BLEND);
}

/// Sets a reveal slot (an item's or a node's) from item_reveal's spec:
/// springs retarget where they are, else it is placed there.
fn set_reveal(slot: &mut Option<crate::scene::Reveal>, spec: Option<crate::scene::RevealSpec>, instant_all: bool) {
    use crate::scene::{OutlineSprings, Reveal};
    use stillwater_common::motion::{Curve, RectSpring, Spring};
    match (spec, slot.as_mut()) {
        (None, _) => *slot = None,
        (Some(sp), Some(rv)) if !sp.instant && !instant_all => {
            if rv.rect.target() != sp.rect || rv.content.target() != sp.content {
                rv.land.moved();
            }
            rv.rect.set_target(sp.rect);
            rv.radius.target = sp.radius;
            rv.content.set_target(sp.content);
            rv.content_radius.target = sp.content_radius;
            rv.fill = sp.fill;
            rv.curve = sp.curve.unwrap_or(Curve::Hero);
            rv.content_own = sp.content_own;
            match (&sp.outline, rv.outline.as_mut()) {
                (Some(o), Some(springs)) => springs.set_target(o),
                (Some(o), None) => rv.outline = Some(OutlineSprings::new(o)),
                (None, _) => rv.outline = None,
            }
        }
        (Some(sp), _) => {
            *slot = Some(Reveal {
                rect: RectSpring::new(sp.rect),
                radius: Spring::new(sp.radius),
                content: RectSpring::new(sp.content),
                content_radius: Spring::new(sp.content_radius),
                fill: sp.fill,
                curve: sp.curve.unwrap_or(Curve::Hero),
                content_own: sp.content_own,
                outline: sp.outline.as_ref().map(OutlineSprings::new),
                land: {
                    let mut l = crate::wm::Land::default();
                    l.placed(sp.instant && sp.exact);
                    l
                },
            });
        }
    }
}


/// Pixels (rows of w*4 bytes, ABGR8888 premultiplied) into a fresh memfd for
/// the plugin (ms_capture); the fd is the caller's.
pub fn capture_memfd(px: &[u8], w: usize, h: usize, scale: f64) -> Option<abi::MsCapture> {
    let stride = w * 4;
    if px.len() < stride * h {
        return None;
    }
    // Safety: memfd_create with a static name; the fd is handed to the plugin.
    let fd = unsafe { libc::memfd_create(c"myshell-capture".as_ptr(), libc::MFD_CLOEXEC) };
    if fd < 0 {
        return None;
    }
    let data = &px[..stride * h];
    // Safety: writing our own buffer to the fresh memfd, then rewinding.
    let ok = unsafe {
        let mut off = 0usize;
        while off < data.len() {
            let n = libc::write(fd, data[off..].as_ptr() as *const libc::c_void, data.len() - off);
            if n <= 0 {
                break;
            }
            off += n as usize;
        }
        off == data.len() && libc::lseek(fd, 0, libc::SEEK_SET) == 0
    };
    if !ok {
        unsafe { libc::close(fd) };
        return None;
    }
    Some(abi::MsCapture { fd, width: w as u32, height: h as u32, stride: stride as u32, format: u32::from_le_bytes(*b"AB24"), scale: scale as f32 })
}

/// An async canvas's GLsync handed with a paint that is out, taken: for
/// deleting with the GL context current.
pub fn canvas_syncs(c: &mut crate::scene::Canvas) -> Vec<u64> {
    let mut v = Vec::new();
    if let Some(f) = c.in_flight.take() {
        if f.wait_sync != 0 {
            v.push(f.wait_sync);
        }
    }
    v
}

#[cfg(test)]
mod sealed_tests {
    use super::*;

    /// The copy the plugin runs from holds the file's bytes and can't be changed.
    #[test]
    fn sealed_image_is_sealed() {
        use std::io::{Read, Seek, Write};
        let path = std::env::current_exe().unwrap();
        let mut file = std::fs::File::from(sealed_image(&path).unwrap());
        let seals = unsafe { libc::fcntl(file.as_raw_fd(), libc::F_GET_SEALS) };
        let want = libc::F_SEAL_WRITE | libc::F_SEAL_GROW | libc::F_SEAL_SHRINK | libc::F_SEAL_SEAL;
        assert_eq!(seals & want, want);
        file.rewind().unwrap();
        assert!(file.write_all(b"x").is_err());
        assert!(file.set_len(0).is_err());
        let mut copy = Vec::new();
        file.rewind().unwrap();
        file.read_to_end(&mut copy).unwrap();
        assert!(copy == std::fs::read(&path).unwrap());
    }
}
