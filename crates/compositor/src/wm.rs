//! Window management: workspaces on a camera strip, dwindle tiling plus
//! floating, maximize/fullscreen/minimize, focus, and every motion the
//! compositor draws — each driven by the motion style's spring for it
//! (motion::Curve), as the original's Window/Server do.

use std::collections::{HashMap, HashSet};

use stillwater_common::ipc::{Effects, Rect, Tuning, WindowInfo};
use stillwater_common::motion::{self, Curve, RectSpring, Spring, Style};
use smithay::backend::renderer::gles::GlesTexture;
use smithay::desktop::Window;
use smithay::reexports::wayland_protocols::xdg::shell::server::xdg_toplevel;
use smithay::reexports::wayland_server::backend::ObjectId;
use smithay::utils::{Logical, Rectangle, Size};
use smithay::wayland::compositor::with_states;
use smithay::wayland::shell::xdg::{ToplevelSurface, XdgToplevelSurfaceData};

use crate::layout::{Dwindle, WinId};

/// The overview's zoom at rest (how small each workspace becomes).
pub const OVERVIEW_ZOOM: f32 = 0.42;
/// How many workspaces insert_workspace() grows to at most.
pub const MAX_WORKSPACES: usize = 32;

/// Something whose animation came to rest (Wm::settled).
pub enum Settled {
    Surface(ObjectId),
    Node(u64),
}
/// Screen px between workspaces on the strip, at rest and in the overview.
const WS_GAP_REST: f32 = 24.0;
const WS_GAP_OVERVIEW: f32 = 56.0;

/// The strip's geometry (a plugin's camera_params, else these).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CameraParams {
    pub gap_rest: f32,
    /// Added at full progress.
    pub gap_out: f32,
    /// The zoom at full progress.
    pub zoom_out: f32,
    /// Where the zoom pivots (output-relative); None: the output's centre.
    pub pivot: Option<(f32, f32)>,
}

impl Default for CameraParams {
    fn default() -> Self {
        CameraParams { gap_rest: WS_GAP_REST, gap_out: WS_GAP_OVERVIEW - WS_GAP_REST, zoom_out: OVERVIEW_ZOOM, pivot: None }
    }
}
/// Window::kSpawnStartScale / Server::kDespawnEndScale.
pub const SPAWN_START_SCALE: f32 = 0.85;
pub const DESPAWN_END_SCALE: f32 = 0.85;
/// A popout's hero box, when no origin was given: grows from this.
pub const HERO_DEFAULT_SCALE: f32 = 0.94;

pub fn rect_f(r: Rectangle<i32, Logical>) -> [f32; 4] {
    [r.loc.x as f32, r.loc.y as f32, r.size.w as f32, r.size.h as f32]
}

pub fn lerp(a: f32, b: f32, t: f32) -> f32 {
    a + (b - a) * t
}

pub fn lerp_rect(a: [f32; 4], b: [f32; 4], t: f32) -> [f32; 4] {
    [lerp(a[0], b[0], t), lerp(a[1], b[1], t), lerp(a[2], b[2], t), lerp(a[3], b[3], t)]
}

pub fn smoothstep(e0: f32, e1: f32, x: f32) -> f32 {
    let t = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// The icon a window set for itself (xdg-toplevel-icon-v1; an X11 app's
/// _NET_WM_ICON comes this way through xwayland-satellite): a theme name,
/// the largest of its pictures as straight RGBA8 (size x size), or both.
#[derive(Default, Clone)]
pub struct WinIcon {
    pub name: String,
    pub rgba: Vec<u8>,
    pub size: i32,
}

pub struct Win {
    pub id: WinId,
    pub window: Window,
    pub ws: usize,
    pub floating: bool,
    pub maximized: bool,
    pub fullscreen: bool,
    /// Its app is told it is full screen while it stays where and as large as it
    /// is (window_page_only): a browser then shows the page alone.
    pub page_only: bool,
    /// A game, as the interface says (window_game): variable refresh goes by it.
    pub game: bool,
    /// An X11 window whose app is told where it is (window_popups_at).
    pub knows_place: bool,
    /// Where it is to float once it is shown (window_float_at).
    pub float_at: Option<smithay::utils::Point<i32, Logical>>,
    pub minimized: bool,
    pub mapped: bool,
    /// Where it floats (output-relative), once placed.
    pub float_geo: Option<Rectangle<i32, Logical>>,
    /// Where the layout puts it (output-relative, its workspace at rest).
    pub target: Rectangle<i32, Logical>,
    /// Where it's drawn: springs toward `target`.
    pub rect: RectSpring,
    /// When its rest is steered onto the pixel grid (see Land).
    pub land: Land,
    pub rect_curve: Curve,
    pub opening: bool,
    pub open_scale: Spring,
    pub open_alpha: Spring,
    /// 0 shown .. 1 tucked into the dock.
    pub mini: Spring,
    pub mini_target: [f32; 4],
    /// Minimized under MS_TAKE_MINIMIZE: still drawn (the plugin animates
    /// and hides it), never flown by the core.
    pub keep_drawn: bool,
    /// Its main surface's last texture and the part of it that is the
    /// window (uv): kept at each commit (a reference, not a copy), for the
    /// close picture of a client that is gone before it can be taken.
    pub last_picture: Option<(smithay::backend::renderer::gles::GlesTexture, [f32; 4])>,
    pub title: String,
    pub app_id: String,
    /// Being moved/resized by the pointer (draws exactly where it is).
    pub grabbed: bool,
    /// The compositor chose a floating size the client hasn't been told.
    pub send_size: bool,
    /// Fixed to the screen (a plugin's MS_SPACE_SCREEN): no camera, on
    /// every workspace, out of the tiling.
    pub screen_fixed: bool,
    /// On an extra output (OutputMeta::id; MS_SPACE_OUTPUT): screen_fixed
    /// too, its rect in that output's local px. 0: the main output.
    pub output: u32,
    /// Server-side decorations granted (xdg-decoration): the plugin draws them.
    pub ssd: bool,
    /// Placed centred by the core (float_spot): a size the client commits
    /// on its own keeps that centre, until the person moves or resizes it.
    pub keep_centred: bool,
    /// Floated after it was tiled (a dialog whose parent came late): the
    /// next configure leaves its size to the client (0x0), not the tile's.
    pub natural_size: bool,
    /// Its own icon (see WinIcon), None when it set none.
    pub icon: Option<WinIcon>,
    /// What the icon was made from (its name and buffers), 0 for none: a
    /// commit with the same one reads nothing again.
    pub icon_key: u64,
}

impl Win {
    pub fn toplevel(&self) -> &ToplevelSurface {
        self.window.toplevel().expect("wayland window")
    }

    /// Its wl_surface: the key of its scene item properties.
    pub fn surface_id(&self) -> ObjectId {
        use smithay::reexports::wayland_server::Resource;
        self.toplevel().wl_surface().id()
    }

    pub fn animating(&self) -> bool {
        self.opening || !self.rect.is_settled() || !self.mini.is_settled(UNIT_SETTLE) || self.land.pending()
    }

    /// The open motion (Window::beginSpawnAnimation): grows from
    /// SPAWN_START_SCALE at its centre while it fades in.
    pub fn begin_open(&mut self) {
        self.opening = true;
        self.open_scale.reset(SPAWN_START_SCALE);
        self.open_scale.target = 1.0;
        self.open_alpha.reset(0.0);
        self.open_alpha.target = 1.0;
    }

    /// Shown at all (not tucked away).
    pub fn visible(&self) -> bool {
        self.mapped && !(self.minimized && !self.keep_drawn && self.mini.is_settled(UNIT_SETTLE))
    }

    pub fn read_title(&mut self) -> bool {
        let (title, app_id) = with_states(self.toplevel().wl_surface(), |states| {
            let data = states.data_map.get::<XdgToplevelSurfaceData>().unwrap().lock().unwrap();
            (data.title.clone().unwrap_or_default(), data.app_id.clone().unwrap_or_default())
        });
        let changed = title != self.title || app_id != self.app_id;
        self.title = title;
        self.app_id = app_id;
        changed
    }

    /// The window's real (geometry) size, as last committed.
    pub fn geo_size(&self) -> Size<i32, Logical> {
        self.window.geometry().size
    }
}

/// Wm::seen_spots(): windows and the shell's nodes, by id.
struct Seen {
    wins: Vec<(WinId, [f32; 4])>,
    nodes: Vec<(u64, [f32; 4])>,
}

/// A window that closed: its last picture, shrinking and fading
/// (Server::DespawnAnimation).
/// Adaptive brightness's hold (host shroud_set): the light that gets
/// through a full shroud (linear, 1 = none) and the cover of items the
/// plugin set none for. An item at cover c is drawn at transmission t^c.
#[derive(Clone, Copy, PartialEq)]
pub struct Shroud {
    pub transmission: f32,
    pub default_cover: f32,
}

impl Default for Shroud {
    fn default() -> Self {
        Shroud { transmission: 1.0, default_cover: 0.0 }
    }
}

impl Shroud {
    /// The multiplier for an item's encoded colours at `cover` (None: the
    /// default): black over it at alpha 1 - gain, as the old shroud nodes.
    pub fn gain(&self, cover: Option<f32>) -> f32 {
        let c = cover.unwrap_or(self.default_cover).clamp(0.0, 1.0);
        if self.transmission >= 0.9999 || c <= 0.0 {
            return 1.0;
        }
        self.transmission.clamp(0.0, 1.0).powf(c / 2.2)
    }
}

pub struct Closing {
    pub texture: GlesTexture,
    pub serial: u64,
    pub ws: usize,
    /// Output-relative, its workspace at rest.
    pub rect: [f32; 4],
    pub scale: Spring,
    pub alpha: Spring,
    pub level: f32,
    pub radius: f32,
    pub fx_key: u64,
    /// Blur behind (it was glass).
    pub blur: bool,
    /// The extra output it was on (Win::output; rect then in its px), 0: the main one.
    pub output: u32,
    /// The window it is of (capture_hidden).
    pub win: WinId,
}

/// A shell popout's hero box (HeroBox): grows from its origin into the
/// surface, and on close shrinks back from a snapshot.
pub struct LayerAnim {
    pub progress: Spring,
    pub origin: Option<[f32; 4]>,
}

pub struct ClosingLayer {
    pub texture: GlesTexture,
    pub serial: u64,
    pub rect: [f32; 4],
    pub origin: Option<[f32; 4]>,
    pub progress: Spring,
    pub style: stillwater_common::ipc::LayerStyle,
    pub fx_key: u64,
}

/// Everything a user who isn't on screen had (users.rs), kept while they're
/// away: their windows with the workspaces, tiling and focus they had, and
/// their shell's layer surfaces. Their clients keep running.
pub struct Parked {
    pub wins: Vec<Win>,
    pub tiles: Vec<Dwindle>,
    pub active_ws: usize,
    pub focus: Option<WinId>,
    pub focus_history: Vec<WinId>,
    /// Where the camera was (a workspace position).
    pub camera: f32,
    pub layers: Vec<(smithay::output::Output, smithay::desktop::LayerSurface)>,
    /// With an interface of their own (desks.rs): all it had made and set.
    pub scene: Option<Box<DeskScene>>,
}

/// What an interface makes of its person's desktop, traded whole with theirs (desks.rs). In C terms: a struct
/// with the members listed, and a function that swaps each of them with Wm's of the same name.
macro_rules! desk_scene {
    ($($field:ident: $t:ty = $init:expr;)*) => {
        pub struct DeskScene { $(pub $field: $t,)* }
        impl DeskScene {
            pub fn new() -> DeskScene { DeskScene { $($field: $init,)* } }
        }
        impl Wm {
            fn swap_scene(&mut self, d: &mut DeskScene) { $(std::mem::swap(&mut self.$field, &mut d.$field);)* }
        }
    };
}
desk_scene! {
    camera: Spring = Spring::new(0.0);
    overview: Spring = Spring::new(0.0);
    overview_on: bool = false;
    camera_params: CameraParams = CameraParams::default();
    slot_before: usize = 0;
    slot: Spring = Spring::new(0.0);
    slot_curve: Curve = Curve::Overview;
    slot_closing_before: usize = 0;
    slot_closing: Spring = Spring::new(0.0);
    camera_shift: Spring = Spring::new(0.0);
    camera_moving: bool = false;
    camera_events: Vec<bool> = Vec::new();
    settled: Vec<Settled> = Vec::new();
    usable: Rectangle<i32, Logical> = Rectangle::from_size((1280, 800).into());
    vertical: bool = true;
    closing: Vec<Closing> = Vec::new();
    layer_anims: HashMap<ObjectId, LayerAnim> = HashMap::new();
    closing_layers: Vec<ClosingLayer> = Vec::new();
    hero_origins: HashMap<String, [f32; 4]> = HashMap::new();
    layer_styles: HashMap<String, stillwater_common::ipc::LayerStyle> = HashMap::new();
    dock_icons: HashMap<String, Rect> = HashMap::new();
    reserved: [i32; 4] = [0; 4];
    inset: [i32; 4] = [0; 4];
    items: HashMap<ObjectId, crate::scene::ItemProps> = HashMap::new();
    nodes: std::collections::BTreeMap<u64, crate::scene::Node> = std::collections::BTreeMap::new();
    takeover: u32 = 0;
    shroud: Shroud = Shroud::default();
    im_pin: Option<Rectangle<i32, Logical>> = None;
    locked: bool = false;
    lock_covered: bool = false;
    lock_surfaces: Vec<(smithay::wayland::session_lock::LockSurface, smithay::output::Output)> = Vec::new();
    lock_leaving: Vec<(smithay::wayland::session_lock::LockSurface, smithay::output::Output)> = Vec::new();
}

impl Parked {
    pub fn new(workspaces: usize) -> Parked {
        Parked {
            wins: Vec::new(),
            tiles: (0..workspaces.max(1)).map(|_| Dwindle::default()).collect(),
            active_ws: 0,
            focus: None,
            focus_history: Vec::new(),
            camera: 0.0,
            layers: Vec::new(),
            scene: None,
        }
    }
}

pub struct Wm {
    /// The account whose windows are on screen (users.rs); everyone
    /// else's are in `parked`.
    pub owner: u32,
    pub parked: HashMap<u32, Parked>,
    /// How many workspaces a user starts with.
    pub initial_workspaces: usize,
    pub wins: Vec<Win>,
    /// Windows left out of every screen capture (window_capture_hide), their
    /// dialogs too. An id stays after its window closed (ids are never used
    /// again): its closing picture is still on screen for a moment.
    pub capture_hidden: HashSet<WinId>,
    pub next_id: WinId,
    pub tiles: Vec<Dwindle>,
    pub active_ws: usize,
    pub camera: Spring,
    pub overview: Spring,
    pub overview_on: bool,
    pub camera_params: CameraParams,
    /// A slot opening in the strip (strip_slot): before this workspace (0:
    /// none), `slot` of a workspace wide, springing on `slot_curve`.
    pub slot_before: usize,
    pub slot: Spring,
    pub slot_curve: Curve,
    /// The slot the plugin moved away from, still shutting (on
    /// `slot_curve`) while the new one opens: before this workspace (0: none).
    pub slot_closing_before: usize,
    pub slot_closing: Spring,
    /// Screen px along the strip camera space is still moved by after a
    /// workspace landed in the slot, springing back to 0.
    pub camera_shift: Spring,
    pub focus: Option<WinId>,
    pub focus_history: Vec<WinId>,
    /// The primary output less `inset`, global logical px (its corner the monitor's).
    pub output: Rectangle<i32, Logical>,
    /// The output's scale: the strip's offset is snapped to whole physical
    /// px with it, so everything a slide carries moves together (at a
    /// fractional scale each element rounding its own place wobbled a
    /// pixel against its neighbours: a window against its rim).
    pub scale: f64,
    /// The output minus the shell's exclusive zones (output-relative).
    pub usable: Rectangle<i32, Logical>,
    pub gaps: i32,
    pub radius: f32,
    pub style: Style,
    pub effects: Effects,
    pub tuning: Tuning,
    /// The workspace strip runs down the screen (the sidebar's column).
    pub vertical: bool,
    /// The camera is following the fingers (three-finger swipe).
    pub free_scroll: bool,
    /// A tiled window being rearranged (tile_drag.rs).
    pub drag: Option<crate::tile_drag::TileDrag>,
    pub closing: Vec<Closing>,
    pub layer_anims: HashMap<ObjectId, LayerAnim>,
    pub closing_layers: Vec<ClosingLayer>,
    pub hero_origins: HashMap<String, [f32; 4]>,
    pub layer_styles: HashMap<String, stillwater_common::ipc::LayerStyle>,
    pub dock_icons: HashMap<String, Rect>,
    /// Kept clear of tiles on top of the exclusive zones: top, right, bottom, left.
    pub reserved: [i32; 4],
    /// Taken off the main monitor for the on-screen keyboard (osk.rs), the same order; `output` is what is left.
    pub inset: [i32; 4],
    /// Something the shell lists changed.
    pub ipc_dirty: bool,
    pub snapshot_serial: u64,
    /// What a plugin set on each surface's scene item (scene.rs).
    pub items: HashMap<ObjectId, crate::scene::ItemProps>,
    /// ext-session-lock: input goes only to the lock surfaces.
    pub locked: bool,
    pub lock_surfaces: Vec<(smithay::wayland::session_lock::LockSurface, smithay::output::Output)>,
    /// The lock covers the screen: only lock surfaces are drawn. Until then
    /// (the lock client closing its reveal hole over the desktop, until its
    /// surfaces are opaque) they are drawn over the desktop.
    pub lock_covered: bool,
    /// An unlocked lock's surfaces, drawn over the desktop until they go
    /// (the client opens its reveal hole after unlock_and_destroy).
    pub lock_leaving: Vec<(smithay::wayland::session_lock::LockSurface, smithay::output::Output)>,
    /// The input method's popups (the autocorrect popout).
    pub im_popups: Vec<smithay::wayland::input_method::PopupSurface>,
    /// Input-method popups pinned at this text-cursor rect (input_popup_pin).
    pub im_pin: Option<Rectangle<i32, Logical>>,
    /// The motions the plugin draws itself (ms_takeover bits).
    pub takeover: u32,
    /// What plugins draw (scene::Node), by handle.
    pub nodes: std::collections::BTreeMap<u64, crate::scene::Node>,
    /// Adaptive brightness's hold on whatever shouldn't get the boost
    /// (host shroud_set / item_shroud).
    pub shroud: Shroud,
    /// Animations that came to rest in the last ticks, for the plugin.
    pub settled: Vec<Settled>,
    /// The camera moved (false) or came to rest (true) in the last ticks.
    pub camera_events: Vec<bool>,
    /// The plugin has heard where the camera is (not since a workspace came or went under it).
    camera_said: bool,
    camera_moving: bool,
    /// Every connected output, the main one first (State::outputs_changed).
    pub outputs: Vec<OutputMeta>,
}

/// A connected output as the window manager sees it.
#[derive(Clone, Debug, PartialEq)]
pub struct OutputMeta {
    /// Stable per connector name for the compositor's life; never 0.
    pub id: u32,
    pub name: String,
    /// In the layout (global logical px; the main output at 0,0).
    pub rect: Rectangle<i32, Logical>,
    pub scale: f64,
    pub refresh_mhz: u32,
    pub primary: bool,
    /// The Settings' tile limit for it (0: unset).
    pub max_windows: u32,
}

pub fn is_dialog_app_id(app_id: &str) -> bool {
    let starts_with = |p: &str| {
        app_id.starts_with(p) && (app_id.len() == p.len() || app_id.as_bytes()[p.len()] == b':')
    };
    starts_with("myshell-files-picker") || starts_with("myshell-dialog")
}

impl Wm {
    pub fn new(workspaces: usize, gaps: i32, radius: f32, style: Style, effects: Effects, tuning: Tuning) -> Wm {
        let mut layer_styles = HashMap::new();
        // Defaults for the preview shell's surfaces; it re-sends its own.
        let island = stillwater_common::ipc::LayerStyle { radius: 22.0, level: 1.0, blur: true, rim: true, hero: false };
        layer_styles.insert("myshell-bar".to_string(), island);
        layer_styles.insert("myshell-dock".to_string(), island);
        layer_styles.insert(
            "myshell-launcher".to_string(),
            stillwater_common::ipc::LayerStyle { radius: 28.0, level: 2.0, blur: true, rim: true, hero: true },
        );
        Wm {
            owner: crate::users::primary_uid(),
            parked: HashMap::new(),
            initial_workspaces: workspaces,
            wins: Vec::new(),
            capture_hidden: HashSet::new(),
            next_id: 1,
            tiles: (0..workspaces).map(|_| Dwindle::default()).collect(),
            active_ws: 0,
            camera: Spring::new(0.0),
            overview: Spring::new(0.0),
            overview_on: false,
            camera_params: CameraParams::default(),
            slot_before: 0,
            slot: Spring::new(0.0),
            slot_curve: Curve::Overview,
            slot_closing_before: 0,
            slot_closing: Spring::new(0.0),
            camera_shift: Spring::new(0.0),
            focus: None,
            focus_history: Vec::new(),
            output: Rectangle::from_size((1280, 800).into()),
            scale: 1.0,
            usable: Rectangle::from_size((1280, 800).into()),
            gaps,
            radius,
            style,
            effects,
            tuning,
            vertical: true,
            free_scroll: false,
            drag: None,
            closing: Vec::new(),
            layer_anims: HashMap::new(),
            closing_layers: Vec::new(),
            reserved: [0; 4],
            inset: [0; 4],
            hero_origins: HashMap::new(),
            layer_styles,
            dock_icons: HashMap::new(),
            ipc_dirty: true,
            snapshot_serial: 1 << 40,
            items: HashMap::new(),
            locked: false,
            lock_surfaces: Vec::new(),
            lock_covered: false,
            lock_leaving: Vec::new(),
            im_popups: Vec::new(),
            im_pin: None,
            takeover: 0,
            nodes: std::collections::BTreeMap::new(),
            shroud: Shroud::default(),
            settled: Vec::new(),
            camera_events: Vec::new(),
            camera_said: true,
            outputs: Vec::new(),
            camera_moving: false,
        }
    }

    pub fn workspace_count(&self) -> usize {
        self.tiles.len()
    }

    /// Every workspace index the core keeps, remapped by `f` (insert/remove).
    fn remap_workspaces(&mut self, f: impl Fn(usize) -> usize) {
        use crate::scene::Space;
        for w in &mut self.wins {
            w.ws = f(w.ws);
        }
        for c in &mut self.closing {
            c.ws = f(c.ws);
        }
        for p in self.items.values_mut() {
            if let Some(Space::Workspace(ws)) = p.space.as_mut() {
                *ws = f(*ws);
            }
        }
        for n in self.nodes.values_mut() {
            if let Space::Workspace(ws) = &mut n.space {
                *ws = f(*ws);
            }
        }
        if let Some(d) = self.drag.as_mut() {
            d.ws = f(d.ws);
            for p in &mut d.phantoms {
                p.ws = f(p.ws);
            }
        }
        self.active_ws = f(self.active_ws);
    }

    /// A new, empty workspace at `at`; those from `at` on move one along, and
    /// so does the camera if it's on them, so nothing on screen jumps.
    pub fn insert_workspace(&mut self, at: usize) -> bool {
        if self.workspace_count() >= MAX_WORKSPACES {
            return false;
        }
        let at = at.min(self.workspace_count());
        // Into the plugin's slot: the new workspace takes its place, the
        // camera moving with the workspaces it had parted so none jumps,
        // camera space where it was (then easing back).
        let slot = if self.slot_before == at { self.slot.value } else { 0.0 };
        let along = self.camera_along();
        let seen = self.seen_spots();
        self.tiles.insert(at, crate::layout::Dwindle::default());
        self.remap_workspaces(|ws| if ws >= at { ws + 1 } else { ws });
        // Where it is and where it goes, each by itself: on its way past the new one, only one of them moves.
        for v in [&mut self.camera.value, &mut self.camera.target] {
            *v += if *v >= at as f32 - 0.5 { 1.0 - slot / 2.0 } else { slot / 2.0 };
        }
        self.camera_said = false;
        // A slot still shutting elsewhere keeps shutting, moved along with
        // its workspaces.
        let closing = (self.slot_closing_before, self.slot_closing);
        self.clear_slot();
        if closing.0 != 0 && closing.0 != at {
            self.slot_closing_before = if closing.0 > at { closing.0 + 1 } else { closing.0 };
            self.slot_closing = closing.1;
        }
        // Camera space where it was (what's left of the slots aside),
        // easing back.
        self.camera_shift.reset(0.0);
        let rest = self.camera_along();
        self.camera_shift.reset(along - rest);
        self.camera_shift.target = 0.0;
        self.back_to_spots(seen);
        self.ipc_dirty = true;
        self.relayout();
        true
    }

    /// Removes the workspace `at` (false if it's the last one); those after it
    /// move back one, the camera with them. The interface asks for this of an empty
    /// one; a window that opened there meanwhile goes to the one before, so that
    /// both sides go on counting the workspaces alike.
    pub fn remove_workspace(&mut self, at: usize) -> bool {
        let count = self.workspace_count();
        if count <= 1 || at >= count {
            return false;
        }
        for w in self.wins.iter_mut().filter(|w| w.ws == at) {
            w.ws = at.saturating_sub(1);
        }
        let on_it = self.active_ws == at;
        let seen = self.seen_spots();
        self.clear_slot();
        self.tiles.remove(at);
        self.remap_workspaces(|ws| if ws > at { ws - 1 } else { ws });
        // Where it is and where it goes, each by itself: on its way past the removed one, only one of them moves.
        // (Seeing the last one it stays there, over nothing now, and glides back: tick().)
        for v in [&mut self.camera.value, &mut self.camera.target] {
            if *v > at as f32 + 0.5 {
                *v -= 1.0;
            }
        }
        self.camera.target = self.camera.target.min((count - 2) as f32);
        self.camera_said = false;
        if on_it {
            self.active_ws = at.min(count - 2);
        }
        self.back_to_spots(seen);
        self.ipc_dirty = true;
        self.relayout();
        true
    }

    /// The per-user half of the state traded with `p` (users.rs).
    pub fn swap_user(&mut self, p: &mut Parked) {
        std::mem::swap(&mut self.wins, &mut p.wins);
        std::mem::swap(&mut self.tiles, &mut p.tiles);
        std::mem::swap(&mut self.active_ws, &mut p.active_ws);
        std::mem::swap(&mut self.focus, &mut p.focus);
        std::mem::swap(&mut self.focus_history, &mut p.focus_history);
        if let Some(d) = p.scene.as_mut() {
            self.swap_scene(d);
        }
    }

    /// How this desk looks (desks.rs), the window manager's part.
    pub fn swap_look(&mut self, l: &mut crate::render::Look) {
        std::mem::swap(&mut self.gaps, &mut l.gaps);
        std::mem::swap(&mut self.radius, &mut l.radius);
        std::mem::swap(&mut self.style, &mut l.style);
        std::mem::swap(&mut self.effects, &mut l.effects);
        std::mem::swap(&mut self.tuning, &mut l.tuning);
        self.tuning.scale = l.tuning.scale; // (the monitor's)
    }

    /// Runs `f` on `uid`'s parked windows as if they were on screen (a
    /// parked client's new window, commit, close), the camera and the
    /// overview untouched.
    pub fn with_parked<R>(&mut self, uid: u32, f: impl FnOnce(&mut Wm) -> R) -> R {
        let mut p = self.parked.remove(&uid).unwrap_or_else(|| Parked::new(self.initial_workspaces));
        let (camera, overview, overview_on, free_scroll, dirty) =
            (self.camera.clone(), self.overview.clone(), self.overview_on, self.free_scroll, self.ipc_dirty);
        self.swap_user(&mut p);
        let r = f(self);
        self.swap_user(&mut p);
        (self.camera, self.overview, self.overview_on, self.free_scroll, self.ipc_dirty) = (camera, overview, overview_on, free_scroll, dirty);
        self.parked.insert(uid, p);
        r
    }

    /// The parked user a toplevel belongs to.
    pub fn parked_toplevel(&self, surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface) -> Option<u32> {
        self.parked.iter().find(|(_, p)| p.wins.iter().any(|w| w.toplevel().wl_surface() == surface)).map(|(u, _)| *u)
    }

    /// A connected extra (not main) output by id.
    pub fn extra_output(&self, id: u32) -> Option<&OutputMeta> {
        if id == 0 {
            return None;
        }
        self.outputs.iter().find(|o| o.id == id && !o.primary)
    }

    /// The extra output a window is drawn on, 0 for the main one (also
    /// when the one it names has gone or became the main one).
    pub fn win_output(&self, w: &Win) -> u32 {
        if w.output != 0 && self.extra_output(w.output).is_some() {
            w.output
        } else {
            0
        }
    }

    pub fn get(&self, id: WinId) -> Option<&Win> {
        self.wins.iter().find(|w| w.id == id)
    }

    /// Hides a window, and the dialogs under it, from screen captures, or
    /// shows them again. None: no such window; else whether anything changed.
    pub fn set_capture_hidden(&mut self, id: WinId, on: bool) -> Option<bool> {
        self.get(id)?;
        let mut family = vec![id];
        let mut i = 0;
        while i < family.len() {
            let Some(surface) = self.get(family[i]).map(|w| w.toplevel().wl_surface().clone()) else { break };
            for w in &self.wins {
                if w.toplevel().parent().as_ref() == Some(&surface) && !family.contains(&w.id) {
                    family.push(w.id);
                }
            }
            i += 1;
        }
        let mut changed = false;
        for f in family {
            changed |= if on { self.capture_hidden.insert(f) } else { self.capture_hidden.remove(&f) };
        }
        Some(changed)
    }

    /// A window got a parent: a hidden window's dialog is hidden too. True
    /// if it just became so.
    pub fn inherit_capture_hidden(&mut self, id: WinId) -> bool {
        let parent = self.get(id).and_then(|w| w.toplevel().parent()).and_then(|p| self.find_toplevel(&p));
        parent.is_some_and(|p| self.capture_hidden.contains(&p)) && self.set_capture_hidden(id, true) == Some(true)
    }

    /// Something hidden from captures may be on screen: a window, or a
    /// picture of one (closing, minimizing, carried).
    pub fn has_capture_hidden(&self) -> bool {
        let hidden = |id: &WinId| self.capture_hidden.contains(id);
        self.nodes.values().any(|n| n.private)
            || !self.capture_hidden.is_empty()
            && (self.wins.iter().any(|w| hidden(&w.id))
                || self.closing.iter().any(|c| hidden(&c.win))
                || self.nodes.values().any(|n| n.picture_win.as_ref().is_some_and(hidden)))
    }

    pub fn get_mut(&mut self, id: WinId) -> Option<&mut Win> {
        self.wins.iter_mut().find(|w| w.id == id)
    }

    pub fn find_toplevel(&self, surface: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface) -> Option<WinId> {
        self.wins.iter().find(|w| w.toplevel().wl_surface() == surface).map(|w| w.id)
    }

    /// In view: on the screen itself, on a workspace any of whose area is on
    /// screen (`visible` is visible_workspaces()), or on its way to one that isn't.
    pub fn in_view(&self, w: &Win, visible: &[usize]) -> bool {
        w.screen_fixed || visible.contains(&w.ws) || (!w.rect.is_settled() && self.in_sight(self.to_screen(w.ws, w.rect.value())))
    }

    /// Drawn on the output right now: shown at all, and in_view(). Only these get frame callbacks, and only
    /// their commits ask for a redraw.
    pub fn on_screen(&self, w: &Win, visible: &[usize]) -> bool {
        w.visible() && !self.tucked_away(w) && self.in_view(w, visible)
    }

    /// Minimized by the plugin (keep_drawn), which has flown it away and made it transparent: nothing of
    /// it is seen, so it gets no frame callbacks and its commits draw nothing.
    fn tucked_away(&self, w: &Win) -> bool {
        let opacity = self.items.get(&w.surface_id()).and_then(|p| p.opacity.as_ref());
        w.minimized && opacity.is_some_and(|o| o.target <= 0.002 && o.is_settled(0.002))
    }

    /// on_screen() for the toplevel whose root wl_surface is `root`; None
    /// when `root` isn't a managed toplevel.
    pub fn surface_on_screen(&self, root: &smithay::reexports::wayland_server::protocol::wl_surface::WlSurface) -> Option<bool> {
        let w = self.wins.iter().find(|w| w.toplevel().wl_surface() == root)?;
        Some(self.on_screen(w, &self.visible_workspaces()))
    }

    // ── The camera strip ────────────────────────────────────────────────

    /// Where what is left of the main monitor begins (osk.rs): added to what goes from the interface's px to the screen's.
    pub fn origin(&self) -> (f32, f32) {
        (self.inset[3] as f32, self.inset[0] as f32)
    }

    /// `r` less the inset.
    pub fn inset_of(&self, r: Rectangle<i32, Logical>) -> Rectangle<i32, Logical> {
        let [t, right, b, l] = self.inset;
        Rectangle::new((r.loc.x + l, r.loc.y + t).into(), ((r.size.w - l - right).max(1), (r.size.h - t - b).max(1)).into())
    }

    /// 0 at rest .. 1 in the overview.
    pub fn overview_progress(&self) -> f32 {
        self.overview.value.max(0.0)
    }

    pub fn zoom(&self) -> f32 {
        lerp(1.0, self.camera_params.zoom_out, self.overview_progress())
    }

    /// The zoom's pivot (output-relative).
    fn pivot(&self) -> (f32, f32) {
        self.camera_params.pivot.unwrap_or((self.output.size.w as f32 / 2.0, self.output.size.h as f32 / 2.0))
    }

    /// What to_screen() goes by, for the plugin's own arithmetic (plugin.h ms_strip_now). Not the
    /// last fraction of a pixel (`land`).
    pub fn strip_now(&self) -> crate::plugin::abi::MsStripNow {
        let (pivot_x, pivot_y) = self.pivot();
        crate::plugin::abi::MsStripNow {
            count: self.workspace_count() as u32,
            horizontal: !self.vertical as u32,
            w: self.output.size.w as f32,
            h: self.output.size.h as f32,
            pivot_x,
            pivot_y,
            zoom: self.zoom(),
            camera: self.camera.value,
            step: self.step_now(),
            slot_before: self.slot_before as u32,
            slot_closing_before: self.slot_closing_before as u32,
            slot: self.slot.value,
            slot_closing: self.slot_closing.value,
        }
    }

    /// Where `r` (output-relative, workspace `ws` at rest) is on screen
    /// (output-relative) right now: the camera's offset, the overview zoom
    /// about the pivot.
    pub fn to_screen(&self, ws: usize, r: [f32; 4]) -> [f32; 4] {
        let along = self.along(ws);
        let [x, y, w, h] = self.shifted(self.zoomed(r));
        if self.vertical {
            [x, y + along, w, h]
        } else {
            [x + along, y, w, h]
        }
    }

    /// Workspace `ws`'s offset along the strip (logical px) now, landing
    /// on the whole physical pixel it rests on (see `land`). Not while the
    /// fingers move the camera: its rest moves with them, and where that
    /// rounds would flip a pixel either way.
    fn along(&self, ws: usize) -> f32 {
        let now = (ws as f32 - self.camera.value) * self.step_now() + self.slot_offset(ws);
        if self.free_scroll {
            return now;
        }
        let rest = (ws as f32 - self.camera.target) * self.step_rest() + self.slot_offset_rest(ws);
        self.land(now, rest)
    }

    /// `now` (logical px) steered onto the whole physical pixel `rest`
    /// rounds to, over a motion's last LAND_PX: unchanged farther away,
    /// all the way there at rest. Drawn wherever the springs put it (not
    /// rounded each frame, which stepped a slide unevenly), and still
    /// ending on the pixel grid, so the sharp 1:1 picture it lands in
    /// doesn't jump a fraction of a pixel when the motion stops.
    pub fn land(&self, now: f32, rest: f32) -> f32 {
        let s = self.scale as f32;
        if s <= 0.0 {
            return now;
        }
        now + ((rest * s).round() / s - rest) * land_weight((now - rest).abs() * s)
    }

    /// `v` (logical px) on the nearest whole physical pixel.
    pub fn snap_px(&self, v: f32) -> f32 {
        let s = self.scale as f32;
        if s <= 0.0 {
            return v;
        }
        (v * s).round() / s
    }

    /// The overview's progress, zoom and step once the springs rest.
    fn rest_progress(&self) -> f32 {
        self.overview.target.max(0.0)
    }

    fn step_rest(&self) -> f32 {
        let c = &self.camera_params;
        let l = (if self.vertical { self.output.size.h } else { self.output.size.w }) as f32;
        let p = self.rest_progress();
        l * lerp(1.0, c.zoom_out, p) + c.gap_rest + c.gap_out * p.min(1.0)
    }

    fn shifted(&self, r: [f32; 4]) -> [f32; 4] {
        let (ox, oy) = self.origin();
        [r[0] + ox, r[1] + oy, r[2], r[3]]
    }

    /// `r` zoomed about the pivot.
    fn zoomed(&self, r: [f32; 4]) -> [f32; 4] {
        let z = self.zoom();
        let (cx, cy) = self.pivot();
        [cx + (r[0] - cx) * z, cy + (r[1] - cy) * z, r[2] * z, r[3] * z]
    }

    /// One workspace step along the strip on screen now, px.
    fn step_now(&self) -> f32 {
        let c = &self.camera_params;
        let l = (if self.vertical { self.output.size.h } else { self.output.size.w }) as f32;
        l * self.zoom() + c.gap_rest + c.gap_out * self.overview_progress().min(1.0)
    }

    /// How far the slot moves workspace `ws` along the strip (screen px):
    /// half the slot either way, so the gap's middle stays put.
    fn slot_offset(&self, ws: usize) -> f32 {
        self.slot_offset_at(ws, self.step_now(), self.slot.value, self.slot_closing.value)
    }

    /// slot_offset() once the springs rest.
    fn slot_offset_rest(&self, ws: usize) -> f32 {
        self.slot_offset_at(ws, self.step_rest(), self.slot.target, self.slot_closing.target)
    }

    fn slot_offset_at(&self, ws: usize, step: f32, slot: f32, closing: f32) -> f32 {
        let part = |before: usize, open: f32| {
            if before == 0 || open == 0.0 {
                return 0.0;
            }
            let half = open * step / 2.0;
            if ws >= before {
                half
            } else {
                -half
            }
        };
        part(self.slot_before, slot) + part(self.slot_closing_before, closing)
    }

    /// How far camera space is moved along the strip (screen px): with the
    /// workspaces either side of the camera (blended between them), and
    /// what's left of a landed slot's move.
    fn camera_along(&self) -> f32 {
        let c = self.camera.value.max(0.0);
        let (lo, t) = (c.floor(), c.fract());
        lerp(self.slot_offset(lo as usize), self.slot_offset(lo as usize + 1), t) + self.camera_shift.value
    }

    /// camera_along() landing on the pixel it rests on (see along()).
    fn camera_along_landed(&self) -> f32 {
        let now = self.camera_along();
        if self.free_scroll {
            return now;
        }
        let c = self.camera.target.max(0.0);
        let (lo, t) = (c.floor(), c.fract());
        let rest = lerp(self.slot_offset_rest(lo as usize), self.slot_offset_rest(lo as usize + 1), t) + self.camera_shift.target;
        self.land(now, rest)
    }

    /// `r` (output-relative) zoomed with the camera about its pivot, not
    /// moved along the strip but by a slot (MS_SPACE_CAMERA).
    pub fn to_camera(&self, r: [f32; 4]) -> [f32; 4] {
        let [x, y, w, h] = self.shifted(self.zoomed(r));
        let a = self.camera_along_landed();
        if self.vertical {
            [x, y + a, w, h]
        } else {
            [x + a, y, w, h]
        }
    }

    /// to_camera() backward: where a screen rect was at zoom 1.
    pub fn from_camera(&self, r: [f32; 4]) -> [f32; 4] {
        let z = self.zoom().max(0.01);
        let (cx, cy) = self.pivot();
        let a = self.camera_along_landed();
        let (ox, oy) = self.origin();
        let (x, y) = if self.vertical { (r[0] - ox, r[1] - oy - a) } else { (r[0] - ox - a, r[1] - oy) };
        [cx + (x - cx) / z, cy + (y - cy) / z, r[2] / z, r[3] / z]
    }

    /// The plugin's slot (strip_slot): `open` of a workspace before
    /// workspace `before` (0: none). Moved to another gap, it starts shut.
    pub fn set_slot(&mut self, before: usize, open: f32, curve: Curve, instant: bool) {
        let before = if (1..=self.workspace_count()).contains(&before) { before } else { 0 };
        if before == 0 {
            self.clear_slot();
            return;
        }
        if before != self.slot_before {
            // The old slot shuts from where it is while the new one opens
            // (taking over from where it was, if it's the one still shutting).
            let (old_before, old) = (self.slot_before, self.slot);
            if before == self.slot_closing_before {
                self.slot = self.slot_closing;
            } else {
                self.slot.reset(0.0);
            }
            self.slot_before = before;
            if old_before != 0 && old.value != 0.0 {
                self.slot_closing_before = old_before;
                self.slot_closing = old;
                self.slot_closing.target = 0.0;
            } else if before == self.slot_closing_before {
                self.slot_closing_before = 0;
                self.slot_closing.reset(0.0);
            }
        }
        self.slot.target = open.clamp(0.0, 1.0);
        self.slot_curve = curve;
        if instant || !self.effects.animations {
            self.slot.reset(self.slot.target);
        }
    }

    fn clear_slot(&mut self) {
        self.slot_before = 0;
        self.slot.reset(0.0);
        self.slot_closing_before = 0;
        self.slot_closing.reset(0.0);
    }

    /// A rect in `space` on screen now (output-relative).
    pub fn map_space(&self, space: crate::scene::Space, r: [f32; 4]) -> [f32; 4] {
        use crate::scene::Space;
        match space {
            Space::Screen => self.shifted(r),
            Space::Output(_) => r,
            Space::Workspace(ws) => self.to_screen(ws, r),
            Space::Camera => self.to_camera(r),
        }
    }

    /// map_space() the other way: what is at `r` on the screen, in `space`'s px.
    fn unmap_space(&self, space: crate::scene::Space, r: [f32; 4]) -> [f32; 4] {
        use crate::scene::Space;
        if matches!(space, Space::Output(_)) {
            return r;
        }
        // (Each is a scale and a shift.)
        let ([ox, oy, _, _], z) = (self.map_space(space, [0.0; 4]), self.space_zoom(space).max(0.01));
        [(r[0] - ox) / z, (r[1] - oy) / z, r[2] / z, r[3] / z]
    }

    /// What goes from one space to another stays where it is drawn, and goes on from there: `r` in `to`'s px, with the
    /// speed it had on the screen. The one rule for every such change (a window to another workspace, onto the screen
    /// itself and back, its titlebar with it), so nobody has to work out where something is to start from.
    /// What can't be seen has no such place: it keeps the one it has in its space, or it would come flying in from
    /// far off the screen.
    pub fn keep_spot(&self, r: &mut RectSpring, from: crate::scene::Space, to: crate::scene::Space) {
        use crate::scene::Space;
        if from == to || matches!(from, Space::Output(_)) || matches!(to, Space::Output(_)) || !self.in_sight(self.map_space(from, r.value())) {
            return;
        }
        let (v, t) = (self.unmap_space(to, self.map_space(from, r.value())), self.unmap_space(to, self.map_space(from, r.target())));
        // A workspace goes by at the camera's speed.
        let rides = |s: Space| if matches!(s, Space::Workspace(_)) { self.camera.velocity * self.step_now() / self.zoom().max(0.01) } else { 0.0 };
        let along = if self.vertical { &mut r.y } else { &mut r.x };
        along.velocity += rides(to) - rides(from);
        for (s, i) in [(&mut r.x, 0), (&mut r.y, 1), (&mut r.w, 2), (&mut r.h, 3)] {
            (s.value, s.target) = (v[i], t[i]);
        }
    }

    /// Where what is seen of the workspaces is on the screen, before they are counted anew.
    fn seen_spots(&self) -> Seen {
        let at = |space, r: &RectSpring| Some(self.map_space(space, r.value())).filter(|r| self.in_sight(*r));
        let ws = |w: &Win| crate::scene::Space::Workspace(w.ws);
        Seen {
            wins: self.wins.iter().filter(|w| w.mapped && !w.screen_fixed && !w.minimized).filter_map(|w| Some((w.id, at(ws(w), &w.rect)?))).collect(),
            nodes: self.nodes.iter().filter(|(_, n)| n.in_workspace()).filter_map(|(h, n)| Some((*h, at(n.space, &n.rect)?))).collect(),
        }
    }

    /// And there it still is (keep_spot's rule): with the camera between two of them, or a window on its way from one to
    /// another, the new count alone would put some of it a whole screen away. It goes on to its place from there.
    fn back_to_spots(&mut self, seen: Seen) {
        let back = |wm: &Wm, space, r: &RectSpring, was: [f32; 4]| {
            let now = wm.map_space(space, r.value());
            let off = (now[0] - was[0]).abs().max((now[1] - was[1]).abs()) > 1.0;
            let v = wm.unmap_space(space, was);
            off.then_some((v[0], v[1]))
        };
        for (id, was) in seen.wins {
            let to = self.get(id).and_then(|w| back(self, crate::scene::Space::Workspace(w.ws), &w.rect, was));
            if let (Some((x, y)), Some(w)) = (to, self.get_mut(id)) {
                (w.rect.x.value, w.rect.y.value) = (x, y);
                w.rect_curve = Curve::Workspace;
            }
        }
        for (h, was) in seen.nodes {
            let to = self.nodes.get(&h).and_then(|n| back(self, n.space, &n.rect, was));
            if let (Some((x, y)), Some(n)) = (to, self.nodes.get_mut(&h)) {
                (n.rect.x.value, n.rect.y.value) = (x, y);
                n.curve = Curve::Workspace;
            }
        }
    }

    /// On its way in a workspace, and all of that way out of sight: there at once, so nothing of a move nobody saw is
    /// left to be seen when the camera comes. (One that gets larger grows there: its app has yet to draw
    /// that size.)
    fn arrive_unseen(&mut self) {
        use crate::scene::Space;
        let unseen = |wm: &Wm, space: Space, r: &RectSpring| {
            let ([ax, ay, aw, ah], [bx, by, bw, bh]) = (wm.map_space(space, r.value()), wm.map_space(space, r.target()));
            let (x, y) = (ax.min(bx), ay.min(by));
            !r.is_settled() && !wm.in_sight([x, y, (ax + aw).max(bx + bw) - x, (ay + ah).max(by + bh) - y])
        };
        let arrive = |r: &mut RectSpring| {
            for (s, place) in [(&mut r.x, true), (&mut r.y, true), (&mut r.w, false), (&mut r.h, false)] {
                if place || s.target < s.value {
                    s.reset(s.target);
                }
            }
        };
        let wins: Vec<WinId> = self
            .wins
            .iter()
            .filter(|w| w.mapped && !w.screen_fixed && !w.minimized && !w.grabbed && unseen(self, Space::Workspace(w.ws), &w.rect))
            .map(|w| w.id)
            .collect();
        for w in self.wins.iter_mut().filter(|w| wins.contains(&w.id)) {
            arrive(&mut w.rect);
        }
        let nodes: Vec<u64> = self.nodes.iter().filter(|(_, n)| n.in_workspace() && unseen(self, n.space, &n.rect)).map(|(h, _)| *h).collect();
        for h in nodes {
            if let Some(n) = self.nodes.get_mut(&h) {
                arrive(&mut n.rect);
            }
        }
    }

    /// Any of it on the main output.
    fn in_sight(&self, r: [f32; 4]) -> bool {
        let (w, h) = (self.output.size.w as f32, self.output.size.h as f32);
        let [x, y, _, _] = self.shifted([0.0; 4]);
        r[0] < x + w - 1.0 && r[0] + r[2] > x + 1.0 && r[1] < y + h - 1.0 && r[1] + r[3] > y + 1.0
    }

    /// Window `id` in another space (keep_spot).
    fn window_keep_spot(&mut self, id: WinId, from: crate::scene::Space, to: crate::scene::Space) {
        let Some(w) = self.get(id).filter(|w| w.mapped && !w.minimized) else { return };
        let mut r = w.rect;
        self.keep_spot(&mut r, from, to);
        if let Some(w) = self.get_mut(id) {
            if w.rect.value() != r.value() {
                w.rect = r;
                // The layout's target with it: relayout() only aims a window anew whose target changed, and one landing
                // in a box the same as the one it left would stay parked where it is.
                let t = r.target();
                w.target.loc = (t[0].round() as i32, t[1].round() as i32).into();
            }
        }
    }

    /// Onto the screen itself (`output`: an extra one's), out of the tiling; or back into its workspace.
    pub fn set_screen_fixed(&mut self, id: WinId, on: bool, output: u32) {
        use crate::scene::Space;
        let place = |w: &Win| match (w.screen_fixed, w.output) {
            (_, o) if o != 0 => Space::Output(o),
            (true, _) => Space::Screen,
            _ => Space::Workspace(w.ws),
        };
        let Some(w) = self.get_mut(id) else { return };
        let (from, was, ws, tiled) = (place(w), w.screen_fixed, w.ws, !w.floating && !w.minimized);
        w.screen_fixed = on;
        w.output = output;
        let to = place(w);
        if on && !was {
            self.tiles[ws].remove(id);
        } else if was && !on && tiled {
            self.tiles[ws].insert(id, None);
        }
        self.window_keep_spot(id, from, to);
    }

    /// How much `space` is scaled on screen now.
    pub fn space_zoom(&self, space: crate::scene::Space) -> f32 {
        if matches!(space, crate::scene::Space::Screen | crate::scene::Space::Output(_)) { 1.0 } else { self.zoom() }
    }

    /// One workspace step along the strip at 1:1, px.
    pub fn pitch(&self) -> f32 {
        (if self.vertical { self.output.size.h } else { self.output.size.w }) as f32 + self.camera_params.gap_rest
    }

    /// Moves the camera with the fingers (camera px along the strip): the
    /// target follows them, the spring follows firmly (no bounce).
    #[allow(dead_code)]
    pub fn scroll_by(&mut self, px: f32) {
        self.free_scroll = true;
        let max = (self.workspace_count() - 1) as f32;
        // A little give past either end, as far as a third of a step.
        self.camera.target = (self.camera.target + px / self.pitch()).clamp(-0.33, max + 0.33);
        if !self.effects.animations {
            self.camera.reset(self.camera.target);
        }
    }

    /// A plugin's camera: centred on `position` (fractional between spaces)
    /// at `zoom` (1 at rest, the overview's zoom fully out). `follow`
    /// tracks a moving target without overshoot (fingers).
    pub fn set_camera(&mut self, position: f32, zoom: f32, follow: bool) {
        let max = (self.workspace_count() - 1) as f32;
        self.free_scroll = follow;
        self.camera.target = position.clamp(-0.33, max + 0.33);
        let p = ((1.0 - zoom.clamp(0.1, 1.0)) / (1.0 - self.camera_params.zoom_out).max(0.01)).max(0.0);
        self.overview.target = p;
        self.overview_on = p > 0.001;
        let ws = position.round().clamp(0.0, max) as usize;
        if !follow && ws != self.active_ws {
            self.active_ws = ws;
        }
        if !self.effects.animations {
            self.camera.reset(self.camera.target);
            self.overview.reset(p);
        }
        self.ipc_dirty = true;
    }

    /// The fingers lifted: settles on the nearest workspace.
    pub fn commit_scroll(&mut self) -> usize {
        let max = self.workspace_count() - 1;
        let idx = (self.camera.target.round().max(0.0) as usize).min(max);
        self.free_scroll = false;
        self.set_workspace(idx);
        idx
    }

    /// The workspaces any of whose area is on screen.
    pub fn visible_workspaces(&self) -> Vec<usize> {
        let (w, h) = (self.output.size.w as f32, self.output.size.h as f32);
        (0..self.workspace_count())
            .filter(|&ws| {
                let r = self.to_screen(ws, [0.0, 0.0, w, h]);
                let (x, y) = (r[0] - self.origin().0, r[1] - self.origin().1);
                x < w && x + r[2] > 0.0 && y < h && y + r[3] > 0.0
            })
            .collect()
    }

    pub fn set_workspace(&mut self, ws: usize) {
        let ws = ws.min(self.workspace_count() - 1);
        self.free_scroll = false;
        if ws != self.active_ws {
            self.active_ws = ws;
            self.ipc_dirty = true;
        }
        self.camera.target = ws as f32;
        if !self.effects.animations {
            self.camera.reset(ws as f32);
        }
    }

    /// Leaves the overview onto the workspace the camera is centred on,
    /// wherever the click landed.
    pub fn close_overview_centered(&mut self) {
        let max = self.workspace_count() - 1;
        let ws = (self.camera.target.round().max(0.0) as usize).min(max);
        self.set_workspace(ws);
        self.set_overview(false);
        self.refocus_active_workspace();
    }

    pub fn set_overview(&mut self, on: bool) {
        self.overview_on = on;
        self.overview.target = if on { 1.0 } else { 0.0 };
        if !self.effects.animations {
            self.overview.reset(self.overview.target);
        }
        self.ipc_dirty = true;
    }

    // ── Layout ──────────────────────────────────────────────────────────

    fn tile_area(&self) -> Rectangle<i32, Logical> {
        let g = self.gaps;
        let u = self.usable;
        Rectangle::new((u.loc.x + g, u.loc.y + g).into(), ((u.size.w - 2 * g).max(1), (u.size.h - 2 * g).max(1)).into())
    }

    /// Works out every window's target and sends the clients their sizes.
    pub fn relayout(&mut self) {
        let area = self.tile_area();
        let full = Rectangle::from_size(self.output.size);
        let mut targets: HashMap<WinId, Rectangle<i32, Logical>> = HashMap::new();
        for tiles in &self.tiles {
            for (id, r) in tiles.layout(area, self.gaps) {
                targets.insert(id, r);
            }
        }
        let focus = self.focus;
        let anim_on = self.effects.animations;
        for w in &mut self.wins {
            let props = self.items.get(&w.surface_id());
            let plugin_rect = props.and_then(|p| p.rect);
            let exact = props.is_some_and(|p| p.rect_exact);
            let configure = props.and_then(|p| p.configure);
            let instant = props.is_some_and(|p| p.instant);
            if let Some(c) = props.and_then(|p| p.curve) {
                w.rect_curve = c;
            }
            let target = if let Some(r) = plugin_rect {
                // configure(0, 0): once mapped, keep the client's committed natural size.
                let g = (configure == Some((0, 0)) && w.mapped && !w.fullscreen && !w.maximized)
                    .then(|| w.geo_size())
                    .filter(|s| s.w > 0 && s.h > 0);
                Rectangle::new(
                    (r[0].round() as i32, r[1].round() as i32).into(),
                    g.unwrap_or_else(|| ((r[2].round() as i32).max(1), (r[3].round() as i32).max(1)).into()),
                )
            } else if w.fullscreen {
                full
            } else if w.maximized {
                area
            } else if w.floating {
                match w.float_geo {
                    Some(g) => g,
                    None => {
                        let size = w.geo_size();
                        let size = if size.w > 0 && size.h > 0 {
                            size
                        } else {
                            ((area.size.w * 3 / 5).max(320), (area.size.h * 3 / 5).max(240)).into()
                        };
                        Rectangle::new(
                            (area.loc.x + (area.size.w - size.w) / 2, area.loc.y + (area.size.h - size.h) / 2).into(),
                            size,
                        )
                    }
                }
            } else if let Some(t) = targets.get(&w.id) {
                *t
            } else {
                w.target
            };
            // The spring heads for the plugin's rect as given, fractions
            // and all (item_rect_f); the client is asked for whole px.
            let target_f = match plugin_rect {
                Some(r) if exact => [r[0], r[1], r[2].max(1.0), r[3].max(1.0)],
                _ => rect_f(target),
            };
            let moved = target != w.target || (exact && w.rect.target() != target_f);
            w.target = target;
            // An instant placement lands even on the target it's already
            // springing toward (a plugin taking over a window mid-move).
            // While it opens too (its scale is about whatever the rect is): `target` is the new one
            // from here on, so a move left out now would never be made up for.
            if (moved || instant) && w.mapped {
                let was = w.rect.target();
                w.rect.set_target(target_f);
                if !anim_on || w.grabbed || instant {
                    w.rect.reset(target_f);
                    w.land.placed(instant && exact);
                } else if was != target_f {
                    w.land.moved();
                }
            }
            // Ask the client for the size.
            let tl = w.toplevel().clone();
            let activated = focus == Some(w.id) || w.knows_place;
            let (fs, mx, told) = (w.fullscreen, w.maximized, w.fullscreen || w.page_only);
            let floating = w.floating;
            let send_size = std::mem::take(&mut w.send_size) || plugin_rect.is_some();
            // Once, and only when nothing else names a size.
            let natural = w.natural_size && configure.is_none() && !send_size && w.floating && !fs && !mx;
            if natural {
                w.natural_size = false;
            }
            tl.with_pending_state(|s| {
                if let Some((cw, ch)) = configure {
                    s.size = (cw > 0 && ch > 0).then(|| (cw, ch).into());
                } else if !floating || mx || fs || send_size {
                    s.size = Some(target.size);
                } else if natural {
                    s.size = None;
                }
                set_state(&mut s.states, xdg_toplevel::State::Fullscreen, told);
                set_state(&mut s.states, xdg_toplevel::State::Maximized, mx);
                set_state(&mut s.states, xdg_toplevel::State::Activated, activated);
                // Never the tiled states (as the original: window.cpp sends
                // no edges): apps draw a tiled window as a maximized one —
                // square corners, no shadow, the restore glyph.
                for st in [
                    xdg_toplevel::State::TiledLeft,
                    xdg_toplevel::State::TiledRight,
                    xdg_toplevel::State::TiledTop,
                    xdg_toplevel::State::TiledBottom,
                ] {
                    set_state(&mut s.states, st, false);
                }
            });
            if tl.is_initial_configure_sent() {
                tl.send_pending_configure();
            }
        }
    }

    // ── Windows coming and going ────────────────────────────────────────

    /// A new toplevel: placed (not yet mapped) on the active workspace.
    pub fn add_window(&mut self, window: Window) -> WinId {
        let id = self.next_id;
        self.next_id += 1;
        let tl = window.toplevel().unwrap().clone();
        let ws = self.active_ws;
        let mut win = Win {
            id,
            window,
            ws,
            floating: false,
            maximized: false,
            fullscreen: false,
            page_only: false,
            game: false,
            knows_place: false,
            float_at: None,
            minimized: false,
            mapped: false,
            float_geo: None,
            target: Rectangle::default(),
            rect: RectSpring::default(),
            land: Land::default(),
            rect_curve: Curve::WindowResize,
            opening: false,
            open_scale: Spring::new(1.0),
            open_alpha: Spring::new(1.0),
            mini: Spring::new(0.0),
            keep_drawn: false,
            last_picture: None,
            mini_target: [0.0; 4],
            title: String::new(),
            app_id: String::new(),
            grabbed: false,
            send_size: false,
            screen_fixed: false,
            output: 0,
            ssd: false,
            keep_centred: false,
            natural_size: false,
            icon: None,
            icon_key: 0,
        };
        win.read_title();
        let floating = tl.parent().is_some() || is_dialog_app_id(&win.app_id);
        win.floating = floating;
        if !floating {
            let next_to = self.focus.filter(|f| self.get(*f).is_some_and(|w| w.ws == ws && !w.floating));
            self.tiles[ws].insert(id, next_to);
        }
        self.wins.push(win);
        self.relayout();
        self.ipc_dirty = true;
        id
    }

    /// First buffer: the window appears, growing from kSpawnStartScale.
    /// Fixed-size windows (dialogs, splash screens, installers) or explicit picker/dialog
    /// helpers: they float.
    pub fn wants_float(&self, id: WinId) -> bool {
        self.get(id).is_some_and(|w| {
            is_dialog_app_id(&w.app_id)
                || with_states(w.toplevel().wl_surface(), |states| {
                    let mut c = states.cached_state.get::<smithay::wayland::shell::xdg::SurfaceCachedState>();
                    let cur = c.current();
                    cur.min_size.w > 0 && cur.min_size == cur.max_size
                })
        })
    }

    /// The smallest size its client says it can take (xdg_toplevel.set_min_size), 0 where it says none.
    pub fn min_size(&self, id: WinId) -> Option<Size<i32, Logical>> {
        self.get(id).map(|w| {
            with_states(w.toplevel().wl_surface(), |states| {
                states.cached_state.get::<smithay::wayland::shell::xdg::SurfaceCachedState>().current().min_size
            })
        })
    }

    /// The first commit (no buffer yet, its min/max size known): a fixed-size window floats
    /// now, before the plugin sees it, so it is never tiled first and floated as it maps (its
    /// neighbours shrinking for it and growing back).
    pub fn float_if_fixed(&mut self, id: WinId) {
        let free = self.get(id).is_some_and(|w| !w.floating && !w.fullscreen && !w.maximized && !w.screen_fixed);
        if free && self.wants_float(id) {
            self.set_floating(id, true);
        }
    }

    /// `quiet`: it doesn't take the focus.
    pub fn map_window(&mut self, id: WinId, quiet: bool) {
        let fixed = self.wants_float(id);
        // Floated only now: any rect the plugin gave it was a tile's (it saw
        // a tiled window), so the core's spot wins until the plugin says again.
        let mut floated_now = false;
        if fixed {
            if let Some(w) = self.get_mut(id) {
                if !w.floating {
                    w.floating = true;
                    w.natural_size = true;
                    floated_now = true;
                    let ws = w.ws;
                    self.tiles[ws].remove(id);
                }
            }
        }
        self.relayout();
        let spot = self.get(id).filter(|w| w.floating && w.float_geo.is_none()).and_then(|_| self.float_spot(id));
        let (plugin_rect, natural_cfg) = self
            .get(id)
            .and_then(|w| self.items.get(&w.surface_id()))
            .map_or((false, false), |p| (p.rect.is_some(), p.configure == Some((0, 0))));
        let anim = self.effects.animations && self.takeover & crate::plugin::abi::TAKE_SPAWN == 0;
        if let Some(w) = self.get_mut(id) {
            w.mapped = true;
            if let Some(s) = spot {
                // Its own size, centred over its parent or the work area
                // (never the tile rect a plugin placed it in before it floated).
                w.float_geo = Some(s);
                w.keep_centred = w.float_at.is_none();
                if !plugin_rect || floated_now {
                    w.target = s;
                }
            } else if natural_cfg && !w.floating && !w.fullscreen && !w.maximized {
                let s = w.geo_size();
                if s.w > 0 && s.h > 0 {
                    w.target.size = s;
                }
            }
            w.rect.reset(rect_f(w.target));
            if anim {
                w.begin_open();
            }
            w.read_title();
        }
        // A window the plugin placed on a workspace other than the one shown (an offscreen
        // launch, a launch's later window joining its first, a dialog over its app's window
        // there) doesn't take focus: focusing would switch the view there. The plugin's follow
        // (workspace_activate) focuses it when wanted.
        let elsewhere = self
            .get(id)
            .is_some_and(|w| !w.screen_fixed && w.output == 0 && w.ws != self.active_ws && w.ws != 0);
        if !elsewhere && !quiet && !self.keyless(id) {
            self.focus_window(Some(id));
        }
        self.ipc_dirty = true;
    }

    /// Removes the window (its close animation, if any, is the caller's).
    pub fn remove_window(&mut self, id: WinId) -> Option<Win> {
        let idx = self.wins.iter().position(|w| w.id == id)?;
        let w = self.wins.remove(idx);
        self.items.remove(&w.surface_id());
        for t in &mut self.tiles {
            t.remove(id);
        }
        self.focus_history.retain(|f| *f != id);
        if self.focus == Some(id) {
            self.focus = None;
            let next = self.focus_candidate(self.active_ws);
            self.focus_window(next);
        }
        self.relayout();
        self.ipc_dirty = true;
        Some(w)
    }

    /// Doesn't take the keyboard by opening or a click (MS_INPUT_KEYLESS: a video over the
    /// person's work); in full screen it is a window like any other.
    pub fn keyless(&self, id: WinId) -> bool {
        self.get(id).is_some_and(|w| !w.fullscreen && self.items.get(&w.surface_id()).is_some_and(|p| p.keyless))
    }

    /// The window to focus on `ws` when the focused one goes: the most
    /// recently focused there, else the topmost.
    fn focus_candidate(&self, ws: usize) -> Option<WinId> {
        let ok = |id: &WinId| self.get(*id).is_some_and(|w| (w.ws == ws || w.screen_fixed) && w.mapped && !w.minimized) && !self.keyless(*id);
        self.focus_history.iter().rev().find(|id| ok(id)).copied().or_else(|| {
            self.wins.iter().rev().find(|w| w.ws == ws && w.mapped && !w.minimized && !self.keyless(w.id)).map(|w| w.id)
        })
    }

    pub fn focus_window(&mut self, id: Option<WinId>) {
        let id = id.filter(|i| self.get(*i).is_some_and(|w| w.mapped));
        if let Some(i) = id {
            let ws = self.get(i).map(|w| w.ws).unwrap_or(self.active_ws);
            let fixed = self.get(i).is_some_and(|w| w.screen_fixed);
            if ws != self.active_ws && !fixed {
                self.set_workspace(ws);
            }
            // Raise floating windows to the top of the stack.
            if let Some(pos) = self.wins.iter().position(|w| w.id == i) {
                let w = self.wins.remove(pos);
                self.wins.push(w);
            }
            self.focus_history.retain(|f| *f != i);
            self.focus_history.push(i);
        }
        if self.focus != id {
            self.focus = id;
            self.ipc_dirty = true;
            for w in &self.wins {
                let act = Some(w.id) == id || w.knows_place;
                let tl = w.toplevel();
                tl.with_pending_state(|s| set_state(&mut s.states, xdg_toplevel::State::Activated, act));
                if tl.is_initial_configure_sent() {
                    tl.send_pending_configure();
                }
            }
        }
    }

    /// After the workspace changed: focus follows to what's there.
    pub fn refocus_active_workspace(&mut self) {
        let ok = self.focus.and_then(|f| self.get(f)).is_some_and(|w| w.ws == self.active_ws && !w.minimized);
        if !ok {
            let next = self.focus_candidate(self.active_ws);
            self.focus = None;
            self.focus_window(next);
            if next.is_none() {
                self.ipc_dirty = true;
            }
        }
    }

    // ── Commands ────────────────────────────────────────────────────────

    pub fn toggle_maximize(&mut self, id: WinId) {
        if let Some(w) = self.get_mut(id) {
            w.maximized = !w.maximized;
            w.rect_curve = Curve::WindowMorph;
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    pub fn set_fullscreen(&mut self, id: WinId, on: bool) {
        if let Some(w) = self.get_mut(id) {
            if w.fullscreen == on {
                return;
            }
            w.fullscreen = on;
            w.rect_curve = Curve::WindowMorph;
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    /// window_page_only. False: no such window.
    pub fn set_page_only(&mut self, id: WinId, on: bool) -> bool {
        let Some(w) = self.get_mut(id) else { return false };
        if w.page_only != on {
            w.page_only = on;
            self.relayout();
        }
        true
    }

    pub fn toggle_floating(&mut self, id: WinId) {
        let Some(w) = self.get_mut(id) else { return };
        w.floating = !w.floating;
        w.rect_curve = Curve::WindowMorph;
        let (ws, floating, target, mapped) = (w.ws, w.floating, w.target, w.mapped);
        if floating && !mapped {
            // Not shown yet: placed when it maps (map_window), its own size
            // (not the tile size add_window's layout left pending).
            w.float_geo = None;
            w.natural_size = true;
            self.tiles[ws].remove(id);
        } else if floating {
            // Float where it is, a little smaller.
            let inset = Rectangle::new(
                (target.loc.x + target.size.w / 10, target.loc.y + target.size.h / 10).into(),
                ((target.size.w * 4 / 5).max(240), (target.size.h * 4 / 5).max(180)).into(),
            );
            w.float_geo = Some(inset);
            w.send_size = true;
            self.tiles[ws].remove(id);
        } else {
            let next_to = self.focus_history.iter().rev().copied().find(|f| {
                *f != id && self.get(*f).is_some_and(|o| o.ws == ws && !o.floating && !o.minimized)
            });
            self.tiles[ws].insert(id, next_to);
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    pub fn set_floating(&mut self, id: WinId, floating: bool) {
        let Some(w) = self.get(id) else { return };
        if w.floating == floating {
            return;
        }
        self.toggle_floating(id);
    }

    /// Where a floating window opens: its own size, centred over its parent
    /// (the xdg parent, if mapped, shown and on the same output: any
    /// workspace, they all share one frame) or else over the tile area, and
    /// kept inside that area.
    pub fn float_spot(&self, id: WinId) -> Option<Rectangle<i32, Logical>> {
        let w = self.get(id)?;
        let area = self.tile_area();
        let size = w.geo_size();
        let size: Size<i32, Logical> = if size.w > 0 && size.h > 0 {
            size
        } else {
            ((area.size.w * 3 / 5).max(320), (area.size.h * 3 / 5).max(240)).into()
        };
        let over = w
            .toplevel()
            .parent()
            .and_then(|p| self.find_toplevel(&p))
            .filter(|p| *p != id)
            .and_then(|p| self.get(p))
            .filter(|p| p.mapped && !p.minimized && p.output == w.output)
            .map(|p| p.target)
            .unwrap_or(area);
        let fit = |c: i32, lo: i32, span: i32, len: i32| c.min(lo + span - len).max(lo);
        if let Some(at) = w.float_at {
            return Some(Rectangle::new(at, size));
        }
        let x = fit(over.loc.x + (over.size.w - size.w) / 2, area.loc.x, area.size.w, size.w);
        let y = fit(over.loc.y + (over.size.h - size.h) / 2, area.loc.y, area.size.h, size.h);
        Some(Rectangle::new((x, y).into(), size))
    }

    /// Where a floating window goes (window_float_at): one that is shown at once.
    pub fn float_at(&mut self, id: WinId, at: smithay::utils::Point<i32, Logical>) {
        let Some(w) = self.get_mut(id) else { return };
        w.float_at = Some(at);
        if w.mapped && w.floating && !w.grabbed {
            let size = w.float_geo.map_or(w.target.size, |g| g.size);
            w.float_geo = Some(Rectangle::new(at, size));
            w.keep_centred = false;
            self.relayout();
        }
    }

    /// The window has a parent now (xdg_toplevel.set_parent, or
    /// xdg-foreign's set_parent_of, both after the toplevel exists): it is a
    /// dialog and floats. Shown already: out of its tile and centred over
    /// the parent, its size the client's own again.
    pub fn float_as_dialog(&mut self, id: WinId) {
        let Some(w) = self.get(id) else { return };
        if w.fullscreen || w.maximized || w.screen_fixed {
            return;
        }
        let (ws, mapped, was_tiled) = (w.ws, w.mapped, !w.floating);
        let spot = if mapped { self.float_spot(id) } else { None };
        let Some(w) = self.get_mut(id) else { return };
        w.floating = true;
        if !mapped {
            // Placed when it maps (map_window: over the parent it has now).
            // add_window's layout left a tile's size pending: its first
            // configure leaves the size to the client (0x0) instead.
            w.float_geo = None;
            w.natural_size = true;
        } else {
            w.float_geo = spot;
            w.keep_centred = true;
            w.rect_curve = Curve::WindowMorph;
            w.natural_size |= was_tiled;
        }
        if was_tiled {
            self.tiles[ws].remove(id);
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    /// Tucks the window into its dock icon (or brings it back out).
    pub fn set_minimized(&mut self, id: WinId, on: bool) {
        let fallback = [self.output.size.w as f32 - 40.0, self.output.size.h as f32 / 2.0 - 20.0, 40.0, 40.0];
        let icon = self.get(id).and_then(|w| self.dock_icons.get(&w.app_id)).copied();
        let anim = self.effects.animations;
        let taken = self.takeover & crate::plugin::abi::TAKE_MINIMIZE != 0;
        let origin = self.origin();
        let Some(w) = self.get_mut(id) else { return };
        if w.minimized == on {
            return;
        }
        w.minimized = on;
        w.mini_target = icon
            .map(|r| [r.x as f32 + origin.0, r.y as f32 + origin.1, r.w as f32, r.h as f32])
            .unwrap_or(fallback);
        w.mini.target = if on { 1.0 } else { 0.0 };
        if !anim {
            w.mini.reset(w.mini.target);
        }
        // The plugin flies it (and hides it at the end).
        if taken {
            w.mini.reset(0.0);
            w.keep_drawn = on;
        } else {
            w.keep_drawn = false;
        }
        let (ws, floating) = (w.ws, w.floating);
        if on {
            self.tiles[ws].remove(id);
            if self.focus == Some(id) {
                self.focus_history.retain(|f| *f != id);
                let next = self.focus_candidate(ws);
                self.focus = None;
                self.focus_window(next);
            }
        } else {
            if !floating {
                let next_to = self.focus_history.iter().rev().copied().find(|f| {
                    *f != id && self.get(*f).is_some_and(|o| o.ws == ws && !o.floating && !o.minimized)
                });
                self.tiles[ws].insert(id, next_to);
            }
            self.set_workspace(ws);
            self.focus_window(Some(id));
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    pub fn move_to_workspace(&mut self, id: WinId, ws: usize) {
        let ws = ws.min(self.workspace_count() - 1);
        let Some(w) = self.get_mut(id) else { return };
        if w.ws == ws {
            return;
        }
        let (old, floating, minimized, fixed) = (w.ws, w.floating, w.minimized, w.screen_fixed);
        w.ws = ws;
        w.rect_curve = Curve::Workspace;
        // It glides from where it is seen. (One on the screen itself is on no workspace: it stays as it is.)
        if !fixed {
            self.window_keep_spot(id, crate::scene::Space::Workspace(old), crate::scene::Space::Workspace(ws));
        }
        self.tiles[old].remove(id);
        if !floating && !minimized {
            self.tiles[ws].insert(id, None);
        }
        if self.focus == Some(id) {
            self.focus = None;
            let next = self.focus_candidate(old);
            self.focus_window(next);
        }
        self.relayout();
        self.ipc_dirty = true;
    }

    /// Focus the neighbour in a direction (on screen, active workspace).
    pub fn focus_direction(&mut self, dx: i32, dy: i32) {
        let Some(cur) = self.focus.and_then(|f| self.get(f)) else {
            let c = self.focus_candidate(self.active_ws);
            self.focus_window(c);
            return;
        };
        let c = cur.target;
        let (cx, cy) = (c.loc.x + c.size.w / 2, c.loc.y + c.size.h / 2);
        let best = self
            .wins
            .iter()
            .filter(|w| w.id != cur.id && w.ws == self.active_ws && w.mapped && !w.minimized)
            .filter_map(|w| {
                let (x, y) = (w.target.loc.x + w.target.size.w / 2, w.target.loc.y + w.target.size.h / 2);
                let (ddx, ddy) = (x - cx, y - cy);
                let along = ddx * dx + ddy * dy;
                (along > 0).then(|| (w.id, along + (ddx * dy).abs() + (ddy * dx).abs() * 2))
            })
            .min_by_key(|(_, d)| *d)
            .map(|(id, _)| id);
        if best.is_some() {
            self.focus_window(best);
        }
    }

    /// Swap the focused tile with its neighbour in a direction.
    pub fn swap_direction(&mut self, dx: i32, dy: i32) {
        let Some(cur) = self.focus else { return };
        let before = self.focus;
        self.focus_direction(dx, dy);
        let other = self.focus;
        if let (Some(o), Some(ws)) = (other, self.get(cur).map(|w| w.ws)) {
            if Some(o) != before {
                self.tiles[ws].swap(cur, o);
                self.focus_window(Some(cur));
                self.relayout();
            }
        }
    }

    pub fn resize_tile(&mut self, delta: f32, horizontal: bool) {
        let Some(id) = self.focus else { return };
        let Some(ws) = self.get(id).map(|w| w.ws) else { return };
        let area = self.tile_area();
        self.tiles[ws].resize(id, delta, horizontal, area);
        self.relayout();
    }

    pub fn cycle_focus(&mut self, backwards: bool) {
        let list: Vec<WinId> = self
            .wins
            .iter()
            .filter(|w| w.ws == self.active_ws && w.mapped && !w.minimized)
            .map(|w| w.id)
            .collect();
        if list.is_empty() {
            return;
        }
        let mut sorted = list.clone();
        sorted.sort();
        let pos = self.focus.and_then(|f| sorted.iter().position(|x| *x == f)).unwrap_or(0);
        let n = sorted.len();
        let next = if backwards { sorted[(pos + n - 1) % n] } else { sorted[(pos + 1) % n] };
        self.focus_window(Some(next));
    }

    // ── Animation ───────────────────────────────────────────────────────

    /// Steps every spring by `dt`; true while anything still moves.
    pub fn tick(&mut self, dt: f32) -> bool {
        // What's moving before this step: whatever stops during it is
        // reported (`settled`) to the plugin.
        let item_moving = |items: &HashMap<ObjectId, crate::scene::ItemProps>, id: &ObjectId| items.get(id).is_some_and(|p| p.animating());
        let mut was: Vec<ObjectId> = self.wins.iter().filter(|w| w.animating() || item_moving(&self.items, &w.surface_id())).map(|w| w.surface_id()).collect();
        let extra: Vec<ObjectId> = self.items.iter().filter(|(id, p)| p.animating() && !was.contains(id)).map(|(id, _)| id.clone()).collect();
        was.extend(extra);
        let was_nodes: Vec<u64> = self.nodes.iter().filter(|(_, n)| n.animating()).map(|(h, _)| *h).collect();
        let style = self.style;
        let anim = self.effects.animations;
        let mut moving = false;
        let step = |s: &mut Spring, curve: motion::Spec, eps: f32| {
            if anim {
                s.update(dt, curve, eps);
            } else {
                s.reset(s.target);
            }
        };

        self.arrive_unseen(); // (as it was seen last: before anything goes on)
        let cam_before = (self.camera.value, self.overview.value);
        // A step rides the style's Workspace curve (and may overshoot);
        // free scroll is the fingers' own motion, followed without bounce.
        let cam = if self.free_scroll { motion::firm(Curve::Workspace, style) } else { motion::spec(Curve::Workspace, style) };
        let from = self.camera.value;
        step(&mut self.camera, cam, UNIT_SETTLE);
        // Retargeted while moving fast, a spring carries past the new
        // target — fine between workspaces, but past either end there's
        // nothing to show: stop dead there. (One that is past the end already, its workspace gone, comes back from
        // where it is.)
        let max = (self.workspace_count() - 1) as f32;
        if !self.free_scroll {
            if from > max {
                self.camera.velocity = self.camera.velocity.min(0.0);
            } else if self.camera.value > max && self.camera.target <= max {
                self.camera.value = max;
                self.camera.velocity = self.camera.velocity.min(0.0);
            } else if self.camera.value < 0.0 && self.camera.target >= 0.0 {
                self.camera.value = 0.0;
                self.camera.velocity = self.camera.velocity.max(0.0);
            }
        }
        // The overview may bounce opening but not closing.
        let ov = if self.overview_on { motion::spec(Curve::Overview, style) } else { motion::firm(Curve::Overview, style) };
        step(&mut self.overview, ov, UNIT_SETTLE);
        if (self.camera.value, self.overview.value) != cam_before {
            moving = true;
        }
        if self.slot_before != 0 && !self.slot.is_settled(UNIT_SETTLE) {
            step(&mut self.slot, motion::spec(self.slot_curve, style), UNIT_SETTLE);
            moving = true;
        }
        if self.slot_closing_before != 0 {
            step(&mut self.slot_closing, motion::spec(self.slot_curve, style), UNIT_SETTLE);
            moving = true;
            if self.slot_closing.is_settled(UNIT_SETTLE) {
                self.slot_closing_before = 0;
                self.slot_closing.reset(0.0);
            }
        }
        if self.slot_before != 0 && self.slot.target == 0.0 && self.slot.is_settled(UNIT_SETTLE) {
            self.slot_before = 0;
            self.slot.reset(0.0);
        }
        if !self.camera_shift.is_settled(0.05) {
            step(&mut self.camera_shift, motion::spec(Curve::Workspace, style), 0.05);
            moving = true;
        }

        for w in &mut self.wins {
            if w.opening {
                step(&mut w.open_scale, motion::spec(Curve::WindowOpen, style), UNIT_SETTLE);
                step(&mut w.open_alpha, motion::firm(Curve::WindowOpen, style), 0.004);
                if w.open_scale.is_settled(UNIT_SETTLE) && w.open_alpha.is_settled(0.004) {
                    w.opening = false;
                }
                moving = true;
            }
            if w.land.pending() {
                w.land.tick(dt);
                moving = true;
            }
            if !w.rect.is_settled() {
                if anim && !w.grabbed {
                    w.rect.update(dt, motion::spec(w.rect_curve, style));
                } else {
                    w.rect.reset(w.rect.target());
                }
                moving = true;
                if w.rect.is_settled() {
                    w.rect_curve = Curve::WindowResize;
                }
            }
            if !w.mini.is_settled(UNIT_SETTLE) {
                let curve = if w.minimized { motion::firm(Curve::Minimize, style) } else { motion::spec(Curve::Minimize, style) };
                step(&mut w.mini, curve, UNIT_SETTLE);
                moving = true;
            }
        }

        for p in self.items.values_mut() {
            let curve = p.curve.unwrap_or(Curve::WindowResize);
            let spec = if p.firm { motion::firm(curve, style) } else { motion::spec(curve, style) };
            if let Some(z) = p.z.as_mut() {
                if !z.is_settled(0.0005) {
                    step(z, spec, 0.0005);
                    moving = true;
                }
            }
            if let Some(o) = p.opacity.as_mut() {
                if !o.is_settled(0.002) {
                    step(o, motion::firm(curve, style), 0.002);
                    moving = true;
                }
            }
            if let Some(o) = p.fx_opacity.as_mut() {
                if !o.is_settled(0.002) {
                    step(o, motion::firm(p.fx_curve.unwrap_or(Curve::WindowFade), style), 0.002);
                    moving = true;
                }
            }
            if let Some(r) = p.layer_rect.as_mut() {
                if !r.is_settled() {
                    if anim {
                        r.update(dt, spec);
                    } else {
                        r.reset(r.target());
                    }
                    moving = true;
                }
            }
            if let Some(rv) = p.reveal.as_mut() {
                if rv.animating() {
                    // Its own curve, firm: an edge going past its end shows
                    // what isn't there yet.
                    let spec = motion::firm(rv.curve, style);
                    rv.land.tick(dt);
                    if anim {
                        rv.rect.update(dt, spec);
                        rv.radius.update(dt, spec, 0.05);
                        rv.content.update(dt, spec);
                        rv.content_radius.update(dt, spec, 0.05);
                        if let Some(o) = rv.outline.as_mut() {
                            o.update(dt, spec);
                        }
                    } else {
                        rv.rect.reset(rv.rect.target());
                        rv.radius.reset(rv.radius.target);
                        rv.content.reset(rv.content.target());
                        rv.content_radius.reset(rv.content_radius.target);
                        if let Some(o) = rv.outline.as_mut() {
                            o.reset();
                        }
                    }
                    moving = true;
                }
            }
        }

        for n in self.nodes.values_mut() {
            if !n.animating() {
                continue;
            }
            let spec = if n.firm { motion::firm(n.curve, style) } else { motion::spec(n.curve, style) };
            n.land.tick(dt);
            if anim {
                n.rect.update(dt, spec);
                n.z.update(dt, spec, 0.0005);
                n.opacity.update(dt, motion::firm(n.curve, style), 0.002);
            } else {
                n.rect.reset(n.rect.target());
                n.z.reset(n.z.target);
                n.opacity.reset(n.opacity.target);
            }
            if let Some(f) = n.fx_opacity.as_mut() {
                if anim {
                    f.update(dt, motion::firm(n.fx_curve.unwrap_or(Curve::WindowFade), style), 0.002);
                } else {
                    f.reset(f.target);
                }
            }
            if let Some(b) = n.bloom.as_mut() {
                let spec = motion::firm(b.curve, style);
                if anim {
                    b.strength.update(dt, spec, 0.005);
                    b.reach.update(dt, spec, 0.05);
                } else {
                    b.strength.reset(b.strength.target);
                    b.reach.reset(b.reach.target);
                }
            }
            if let Some(rv) = n.reveal.as_mut() {
                let spec = motion::firm(rv.curve, style);
                rv.land.tick(dt);
                if anim {
                    rv.rect.update(dt, spec);
                    rv.radius.update(dt, spec, 0.05);
                    rv.content.update(dt, spec);
                    rv.content_radius.update(dt, spec, 0.05);
                    if let Some(o) = rv.outline.as_mut() {
                        o.update(dt, spec);
                    }
                } else {
                    rv.rect.reset(rv.rect.target());
                    rv.radius.reset(rv.radius.target);
                    rv.content.reset(rv.content.target());
                    rv.content_radius.reset(rv.content_radius.target);
                    if let Some(o) = rv.outline.as_mut() {
                        o.reset();
                    }
                }
            }
            if let Some(p) = n.placement.as_mut() {
                // An edge going past its end shows what isn't there: firm.
                let spec = motion::firm(p.curve, style);
                if anim {
                    p.clip.update(dt, spec);
                    p.clip_radius.update(dt, spec, 0.05);
                } else {
                    p.clip.reset(p.clip.target());
                    p.clip_radius.reset(p.clip_radius.target);
                }
            }
            moving = true;
        }

        for c in &mut self.closing {
            step(&mut c.scale, motion::firm(Curve::WindowOpen, style), 0.002);
            step(&mut c.alpha, motion::firm(Curve::WindowOpen, style), 0.004);
        }
        let before = self.closing.len();
        self.closing.retain(|c| !c.alpha.is_settled(0.004));
        moving |= before > 0;

        for a in self.layer_anims.values_mut() {
            if !a.progress.is_settled(0.001) {
                step(&mut a.progress, motion::spec(Curve::Hero, style), 0.001);
                moving = true;
            }
        }
        for c in &mut self.closing_layers {
            step(&mut c.progress, motion::spec(Curve::Hero, style), 0.002);
        }
        let before = self.closing_layers.len();
        self.closing_layers.retain(|c| !c.progress.is_settled(0.002));
        moving |= before > 0;

        for id in was {
            let win = self.wins.iter().find(|w| w.surface_id() == id);
            let exists = win.is_some() || self.items.contains_key(&id);
            if exists && !win.is_some_and(|w| w.animating()) && !item_moving(&self.items, &id) {
                self.settled.push(Settled::Surface(id));
            }
        }
        for h in was_nodes {
            if self.nodes.get(&h).is_some_and(|n| !n.animating()) {
                self.settled.push(Settled::Node(h));
            }
        }
        let cam_now = (self.camera.value, self.overview.value);
        if cam_now != cam_before {
            self.camera_moving = true;
            self.camera_events.push(false);
        } else if self.camera_moving || !self.camera_said {
            // (Also when it was moved along with the workspaces, at rest: the interface's own count of that may be behind.)
            self.camera_moving = false;
            self.camera_events.push(true);
        }
        self.camera_said = true;

        moving
    }

    /// Anything still moving: a window, item, node or closing motion, the
    /// camera or the overview zoom.
    pub fn is_moving(&self) -> bool {
        self.animating_count() > 0 || self.overview.value != self.overview.target || self.camera.value != self.camera.target
    }

    /// Only the lock is drawn: the session is locked and its surfaces cover
    /// the screen (before that, and while an unlock's surfaces leave, they
    /// are drawn over the desktop).
    pub fn lock_hides_desktop(&self) -> bool {
        self.locked && self.lock_covered
    }

    pub fn animating_count(&self) -> u32 {
        self.drag.is_some() as u32
            + self.wins.iter().filter(|w| w.animating()).count() as u32
            + self.closing.len() as u32
            + self.closing_layers.len() as u32
            + self.nodes.values().filter(|n| n.animating()).count() as u32
            + self.items.values().filter(|p| p.animating()).count() as u32
    }

    pub fn window_infos(&self) -> Vec<WindowInfo> {
        self.wins
            .iter()
            .filter(|w| w.mapped)
            .map(|w| WindowInfo {
                id: w.id,
                title: w.title.clone(),
                app_id: w.app_id.clone(),
                workspace: w.ws,
                focused: self.focus == Some(w.id),
                minimized: w.minimized,
                floating: w.floating,
                maximized: w.maximized,
                fullscreen: w.fullscreen,
            })
            .collect()
    }

    pub fn occupied(&self) -> Vec<bool> {
        // An extra output's windows are on none of them.
        (0..self.workspace_count()).map(|ws| self.wins.iter().any(|w| w.ws == ws && w.mapped && self.win_output(w) == 0)).collect()
    }

    pub fn next_snapshot_serial(&mut self) -> u64 {
        self.snapshot_serial += 1;
        self.snapshot_serial
    }

    /// A full-screen window's place in its whole screen `t`: all of it, but for one whose picture has another
    /// shape (a 4:3 game): as large as it fits, black beside it (render::cover). Not before it has drawn for
    /// full screen: until then its last picture is stretched over the motion.
    pub fn full_screen_rect(&self, w: &Win, t: [f32; 4]) -> [f32; 4] {
        let s = w.geo_size();
        if s.w <= 0 || s.h <= 0 || !w.toplevel().current_state().states.contains(xdg_toplevel::State::Fullscreen) {
            return t;
        }
        let k = (t[2] / s.w as f32).min(t[3] / s.h as f32);
        let (fw, fh) = (s.w as f32 * k, s.h as f32 * k);
        if t[2] - fw < 2.0 && t[3] - fh < 2.0 {
            return t;
        }
        let (x0, y0) = (self.snap_px(t[0] + (t[2] - fw) / 2.0), self.snap_px(t[1] + (t[3] - fh) / 2.0));
        [x0, y0, self.snap_px(x0 + fw) - x0, self.snap_px(y0 + fh) - y0]
    }

    /// Where a window is drawn this frame (screen, output-relative) and its
    /// opacity — or None while tucked away.
    pub fn window_screen_rect(&self, w: &Win) -> Option<([f32; 4], f32)> {
        if !w.mapped {
            return None;
        }
        let m = w.mini.value.clamp(0.0, 1.0);
        if w.minimized && m >= 0.999 {
            return None;
        }
        let t = w.rect.target();
        // At rest: the window's real size, not a stretched picture, its
        // corner on a whole physical pixel (drawn 1:1 there).
        let mut rest = t;
        if !w.fullscreen {
            let s = w.geo_size();
            if s.w > 0 && s.h > 0 {
                rest[2] = (s.w as f32).min(t[2].max(1.0)).max(1.0);
                rest[3] = (s.h as f32).min(t[3].max(1.0)).max(1.0);
                if w.floating {
                    rest[2] = s.w as f32;
                    rest[3] = s.h as f32;
                }
            }
        }
        // Onto the grid as far as its landing allows (Land): a rect placed
        // outright with fractions stays where it was put.
        let lw = w.land.weight();
        rest[0] += (self.snap_px(rest[0]) - rest[0]) * lw;
        rest[1] += (self.snap_px(rest[1]) - rest[1]) * lw;
        let r = if w.rect.is_settled() {
            if w.fullscreen { self.full_screen_rect(w, rest) } else { rest }
        } else {
            // Moving: steered onto that rest over the last LAND_PX, so the
            // motion ends there instead of jumping to it when it settles
            // (a size only when it's within a pixel or two of the
            // window's own; farther, it changes as it lands, as before).
            let v = w.rect.value();
            let s = self.scale.max(0.5) as f32;
            let d = (0..4).map(|i| (v[i] - t[i]).abs()).fold(0.0f32, f32::max) * s;
            let k = land_weight(d);
            let mut r = v;
            r[0] += (rest[0] - t[0]) * k;
            r[1] += (rest[1] - t[1]) * k;
            for i in 2..4 {
                if (rest[i] - t[i]).abs() * s < 2.0 {
                    r[i] += (rest[i] - t[i]) * k;
                }
            }
            r
        };
        let mut screen = match (w.output, w.screen_fixed) {
            (o, true) if self.extra_output(o).is_some() => r,
            (_, true) => self.shifted(r),
            _ => self.to_screen(w.ws, r),
        };
        let mut alpha = 1.0;
        if w.opening {
            let s = w.open_scale.value;
            let (cx, cy) = (screen[0] + screen[2] / 2.0, screen[1] + screen[3] / 2.0);
            screen = [cx - screen[2] * s / 2.0, cy - screen[3] * s / 2.0, screen[2] * s, screen[3] * s];
            alpha = w.open_alpha.value.clamp(0.0, 1.0);
        }
        if m > 0.0 {
            screen = lerp_rect(screen, w.mini_target, m);
            alpha *= 1.0 - smoothstep(0.55, 1.0, m);
        }
        Some((screen, alpha))
    }
}

/// Close enough to land, for springs over a unit (a workspace step, the
/// overview's progress, a window's open scale, a minimize's flight): about
/// a twentieth of a physical pixel across a screen. The old thousandths
/// left most of a pixel to jump when the motion stopped.
pub const UNIT_SETTLE: f32 = 3e-5;

/// The last stretch of a motion (physical px) over which it is steered onto
/// the whole pixel it rests on (Wm::land).
const LAND_PX: f32 = 6.0;

/// How much of the landing correction applies `d_px` physical px from
/// rest: none past LAND_PX, all of it at rest, eased between.
pub fn land_weight(d_px: f32) -> f32 {
    let x = (1.0 - d_px / LAND_PX).clamp(0.0, 1.0);
    x * x * (3.0 - 2.0 * x)
}

/// How long (s) a spring's target holds still before its rest is steered
/// onto the pixel grid in full (Land).
pub const LAND_HOLD: f32 = 0.12;

/// Whether a spring's rest (a window's, a node's, a reveal's) may be steered
/// onto the whole physical pixel it rounds to. Rounding is a step: a rest
/// that keeps moving and is rounded each frame moves a whole pixel at a
/// time, which at scale 1 is a visible jitter. So:
/// - a target a spring heads for lands once it has held still for
///   LAND_HOLD, the correction fading in over that time (a card chasing the
///   pointer on a spring, retargeted every event, is drawn between pixels
///   until it stops);
/// - a fractional target placed outright (MS_CURVE_INSTANT through the
///   ms_frect calls: the pointer, a plugin's own progress) is drawn exactly
///   where it is put, never on the grid;
/// - anything else (whole-px targets placed outright, the default) lands at
///   once, as before.
/// Bookkeeping only: never a change of its owner (PartialEq is always true).
#[derive(Clone, Copy, Debug)]
pub struct Land {
    still: f32,
    exact: bool,
}

impl Default for Land {
    fn default() -> Self {
        Land { still: LAND_HOLD, exact: false }
    }
}

impl PartialEq for Land {
    fn eq(&self, _: &Self) -> bool {
        true
    }
}

impl Land {
    /// A spring's target changed: it lands once that holds still.
    pub fn moved(&mut self) {
        self.still = 0.0;
        self.exact = false;
    }

    /// Put there outright: exactly there (`exact`), or on the grid at once.
    pub fn placed(&mut self, exact: bool) {
        self.still = LAND_HOLD;
        self.exact = exact;
    }

    pub fn tick(&mut self, dt: f32) {
        self.still = (self.still + dt.max(0.0)).min(LAND_HOLD);
    }

    /// Still fading in: frames are needed until it has.
    pub fn pending(&self) -> bool {
        !self.exact && self.still < LAND_HOLD
    }

    /// How much of the correction onto the grid applies now (0..1).
    pub fn weight(&self) -> f32 {
        if self.exact {
            0.0
        } else {
            smoothstep(0.0, LAND_HOLD, self.still)
        }
    }
}

fn set_state(states: &mut smithay::wayland::shell::xdg::ToplevelStateSet, st: xdg_toplevel::State, on: bool) {
    if on {
        states.set(st);
    } else {
        states.unset(st);
    }
}

#[cfg(test)]
mod slot_tests {
    use super::*;

    fn wm() -> Wm {
        let mut wm = Wm::new(4, 10, 12.0, Style::default(), Effects::default(), Tuning::default());
        wm.output = Rectangle::new((0, 0).into(), (1000, 600).into());
        wm
    }

    fn settle(wm: &mut Wm) {
        for _ in 0..2000 {
            wm.tick(1.0 / 120.0);
        }
    }

    /// Moving the slot to another gap: the old one shuts from where it is
    /// (no jump) while the new one opens.
    #[test]
    fn moved_slot_shuts_while_the_new_one_opens() {
        let mut wm = wm();
        wm.set_slot(2, 1.0, Curve::Overview, false);
        settle(&mut wm);
        let before = wm.slot_offset(2);
        assert!(before > 0.0);
        wm.set_slot(3, 1.0, Curve::Overview, false);
        assert_eq!(wm.slot_closing_before, 2);
        assert_eq!(wm.slot_offset(2), before, "the old slot doesn't jump shut");
        wm.tick(1.0 / 120.0);
        assert!(wm.slot.value > 0.0 && wm.slot_closing.value < 1.0);
        settle(&mut wm);
        assert_eq!(wm.slot_closing_before, 0);
        assert!((wm.slot.value - 1.0).abs() < 0.01);
    }

    /// Back to the gap still shutting: it opens again from where it is.
    #[test]
    fn back_to_the_shutting_slot_takes_it_over() {
        let mut wm = wm();
        wm.set_slot(2, 1.0, Curve::Overview, false);
        settle(&mut wm);
        wm.set_slot(3, 1.0, Curve::Overview, false);
        for _ in 0..5 {
            wm.tick(1.0 / 120.0);
        }
        let shutting = wm.slot_closing.value;
        wm.set_slot(2, 1.0, Curve::Overview, false);
        assert_eq!(wm.slot_before, 2);
        assert_eq!(wm.slot.value, shutting);
        assert_eq!(wm.slot_closing_before, 3);
    }
}

#[cfg(test)]
mod landing_tests {
    use super::*;

    /// A fractional scale: most places on the strip fall between pixels.
    fn wm() -> Wm {
        let mut wm = Wm::new(4, 10, 12.0, Style::default(), Effects::default(), Tuning::default());
        wm.output = Rectangle::new((0, 0).into(), (1000, 600).into());
        wm.scale = 1.25;
        wm
    }

    /// Steps until the camera rests, where workspace `ws`'s corner is
    /// along the strip (physical px) each frame.
    fn run(wm: &mut Wm, ws: usize) -> Vec<f32> {
        let mut xs = Vec::new();
        for _ in 0..2000 {
            wm.tick(1.0 / 120.0);
            let r = wm.to_screen(ws, [0.0, 0.0, 0.0, 0.0]);
            xs.push(if wm.vertical { r[1] } else { r[0] } * 1.25);
            if wm.camera.value == wm.camera.target && wm.overview.value == wm.overview.target {
                break;
            }
        }
        xs
    }

    /// A workspace removed while the camera is on its way past it: it still arrives where it was sent.
    #[test]
    fn camera_past_a_removed_workspace() {
        for (from, to, removed, lands) in [(0, 2, 1, 1), (2, 0, 1, 0), (0, 3, 1, 2), (3, 2, 1, 1), (1, 1, 2, 1)] {
            let mut wm = wm();
            wm.insert_workspace(1);
            wm.insert_workspace(1);
            wm.insert_workspace(1);
            wm.set_workspace(from);
            wm.camera.reset(from as f32);
            wm.set_workspace(to);
            assert!(wm.remove_workspace(removed));
            run(&mut wm, lands);
            assert_eq!((wm.active_ws, wm.camera.value), (lands, lands as f32), "{from} to {to}, {removed} removed");
        }
    }

    /// And one put in while it is on its way past it.
    #[test]
    fn camera_past_a_new_workspace() {
        for (from, at, to, new, lands) in [(0.0, 1.2, 2, 1, 3), (0.0, 0.3, 2, 2, 3), (2.0, 1.8, 0, 1, 0), (2.0, 0.4, 1, 3, 1)] {
            let mut wm = wm();
            wm.insert_workspace(1);
            wm.insert_workspace(1);
            wm.camera.reset(from);
            wm.set_workspace(to);
            wm.camera.value = at;
            assert!(wm.insert_workspace(new));
            run(&mut wm, lands);
            assert_eq!((wm.active_ws, wm.camera.value), (lands, lands as f32), "{at} to {to}, one put in at {new}");
        }
    }

    /// The last workspace goes with the camera on it: it glides off, no jump.
    #[test]
    fn camera_on_the_last_removed_workspace() {
        let mut wm = wm();
        wm.insert_workspace(1);
        let last = wm.workspace_count() - 1;
        wm.set_workspace(last);
        wm.camera.reset(last as f32);
        let was = wm.to_screen(last - 1, [0.0; 4])[wm.vertical as usize];
        assert!(wm.remove_workspace(last));
        let xs = run(&mut wm, last - 1);
        assert!((xs[0] / 1.25 - was).abs() < 100.0, "jumped from {was} to {}", xs[0] / 1.25);
        assert_eq!((wm.active_ws, wm.camera.value), (last - 1, (last - 1) as f32));
    }

    /// A workspace put in or taken out while the camera is between others: what of the shell's is seen in them stays there.
    #[test]
    fn a_new_count_moves_nothing_seen() {
        use crate::scene::{Node, Space};
        for (put_in, at) in [(true, 1), (true, 2), (true, 3), (false, 0), (false, 3)] {
            let mut wm = wm();
            for _ in 0..3 {
                wm.insert_workspace(1);
            }
            wm.camera.reset(1.4);
            wm.camera.target = 3.0;
            for ws in [1, 2] {
                let mut n = Node::new(0);
                n.placed = true;
                n.space = Space::Workspace(ws);
                n.rect.reset([20.0, 30.0, 700.0, 500.0]);
                wm.nodes.insert(ws as u64, n);
            }
            let spots = |wm: &Wm| [1u64, 2].map(|h| wm.map_space(wm.nodes[&h].space, wm.nodes[&h].rect.value()));
            let was = spots(&wm);
            assert!(if put_in { wm.insert_workspace(at) } else { wm.remove_workspace(at) });
            for (a, b) in was.iter().zip(spots(&wm)) {
                assert!(a.iter().zip(b).all(|(p, q)| (p - q).abs() < 1.1), "{put_in} {at}: {a:?} -> {b:?}");
            }
            assert_eq!(wm.nodes[&1].rect.target(), [20.0, 30.0, 700.0, 500.0]);
        }
    }

    /// What is seen keeps its place on the screen and its speed there from space to space; what isn't, its own.
    #[test]
    fn a_spot_is_kept() {
        use crate::scene::Space;
        for vertical in [false, true] {
            let mut wm = wm();
            wm.vertical = vertical;
            wm.insert_workspace(1);
            wm.insert_workspace(1);
            wm.camera.reset(1.0);
            wm.camera.target = 2.0;
            wm.tick(1.0 / 30.0);
            let (a, b) = (Space::Workspace(1), Space::Workspace(0));
            let mut r = RectSpring::new([20.0, 30.0, 400.0, 300.0]);
            let was = wm.map_space(a, r.value());
            let near = |x: [f32; 4], y: [f32; 4]| x.iter().zip(y).all(|(p, q)| (p - q).abs() < 0.01);
            wm.keep_spot(&mut r, a, Space::Screen);
            assert!(near(wm.map_space(Space::Screen, r.value()), was));
            assert!(if vertical { r.y.velocity } else { r.x.velocity } < 0.0, "it was going with the camera");
            wm.keep_spot(&mut r, Space::Screen, b);
            assert!(near(wm.map_space(b, r.value()), was));
            wm.keep_spot(&mut r, b, a);
            assert!(near(r.value(), [20.0, 30.0, 400.0, 300.0]) && r.x.velocity.abs() + r.y.velocity.abs() < 0.1);
            let mut far = RectSpring::new([20.0, 30.0, 400.0, 300.0]);
            wm.keep_spot(&mut far, Space::Workspace(0), a);
            assert!(wm.camera.value > 1.0 && near(far.value(), [20.0, 30.0, 400.0, 300.0]));
        }
    }

    fn on_pixel(v: f32) -> bool {
        (v - v.round()).abs() < 0.01
    }

    /// A step's last frames move less and less, and the settle itself
    /// moves less than a twentieth of a pixel: no jump at the end.
    fn settles_smoothly(xs: &[f32]) {
        let d: Vec<f32> = xs.windows(2).map(|p| (p[1] - p[0]).abs()).collect();
        let settle = *d.last().unwrap();
        assert!(settle < 0.05, "the settle jumps {settle} px");
        // No frame steps much farther than both of its neighbours (a
        // spring's step changes smoothly; a hitch is a spike).
        for i in 1..d.len().saturating_sub(1) {
            assert!(d[i] <= d[i - 1].max(d[i + 1]) * 1.5 + 0.05, "frame {i} hitches: {:?}", &d[i - 1..=i + 1]);
        }
    }

    /// settles_smoothly(), resting on a whole physical pixel.
    fn lands_smoothly(xs: &[f32]) {
        let last = *xs.last().unwrap();
        assert!(on_pixel(last), "rests at {last}, between pixels");
        settles_smoothly(xs);
    }

    #[test]
    fn a_workspace_step_lands_on_a_pixel() {
        let mut wm = wm();
        wm.set_workspace(1);
        let xs = run(&mut wm, 2);
        lands_smoothly(&xs);
        // In between it isn't held to whole pixels.
        assert!(xs.iter().any(|x| !on_pixel(*x)));
    }

    #[test]
    fn the_overview_settles_out_and_lands_back() {
        // Zoomed out it rests wherever the zoom puts it (everything is
        // resampled there anyway); back at 1:1, on a pixel.
        let mut wm = wm();
        let step = wm.pitch();
        wm.set_camera(0.0, wm.camera_params.zoom_out, false);
        settles_smoothly(&run(&mut wm, 1));
        wm.set_camera(0.0, 1.0, false);
        let xs = run(&mut wm, 1);
        lands_smoothly(&xs);
        assert!((xs.last().unwrap() - step * 1.25).abs() < 1.0, "rests at {} not {}", xs.last().unwrap(), step * 1.25);
    }

    #[test]
    fn the_landing_correction_is_continuous() {
        // Approaching rest from far away, the drawn value never moves
        // backward or skips: the correction fades in over LAND_PX.
        let wm = wm();
        let rest = 3.3_f32; // 4.125 physical: rounds to 4
        let mut last = wm.land(rest + 20.0, rest);
        for i in 1..=2000 {
            let now = rest + 20.0 * (1.0 - i as f32 / 2000.0);
            let v = wm.land(now, rest);
            assert!(v <= last + 1e-4 && last - v < 0.05, "{last} -> {v}");
            last = v;
        }
        assert!(on_pixel(last * 1.25));
    }
}
