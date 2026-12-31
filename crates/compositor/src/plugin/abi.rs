//! The Rust side of plugin/include/myshell/plugin.h: the same structs,
//! field for field, and the host functions behind `ms_host`. Keep the two
//! in step (sizes are asserted in the tests).

use std::ffi::{c_char, c_int, c_void};

pub const ABI_VERSION: u32 = 1;
pub const INIT_SYMBOL: &[u8] = b"myshell_module_init\0";

pub type Handle = u64;
/// The plugin's own handles are above this (plugin.h MS_HANDLE_PICKED).
pub const PICKED: Handle = 1 << 52;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsStr {
    pub ptr: *const c_char,
    pub len: usize,
}

impl MsStr {
    pub fn new(s: &str) -> MsStr {
        MsStr { ptr: s.as_ptr() as *const c_char, len: s.len() }
    }
    pub fn from_bytes(s: &[u8]) -> MsStr {
        MsStr { ptr: s.as_ptr() as *const c_char, len: s.len() }
    }
    pub const EMPTY: MsStr = MsStr { ptr: c"".as_ptr(), len: 0 };
    /// # Safety
    /// `ptr` must point at `len` readable bytes (or be null).
    pub unsafe fn bytes<'a>(self) -> &'a [u8] {
        if self.ptr.is_null() || self.len == 0 {
            &[]
        } else {
            std::slice::from_raw_parts(self.ptr as *const u8, self.len)
        }
    }
    /// Text: it ends at a NUL, as C's does (what takes a CString panics on one inside).
    /// # Safety
    /// As `bytes`.
    pub unsafe fn string(self) -> String {
        let b = self.bytes();
        String::from_utf8_lossy(&b[..b.iter().position(|&c| c == 0).unwrap_or(b.len())]).into_owned()
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct MsRect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

pub const ADDED: u32 = 1;
pub const CHANGED: u32 = 2;
pub const REMOVED: u32 = 3;

pub const WIN_FOCUSED: u32 = 1 << 0;
pub const WIN_MINIMIZED: u32 = 1 << 1;
pub const WIN_FLOATING: u32 = 1 << 2;
pub const WIN_MAXIMIZED: u32 = 1 << 3;
pub const WIN_FULLSCREEN: u32 = 1 << 4;
pub const WIN_MAPPED: u32 = 1 << 5;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsWindow {
    pub id: u64,
    pub surface: Handle,
    pub title: MsStr,
    pub app_id: MsStr,
    pub workspace: u32,
    pub flags: u32,
    pub rect: MsRect,
    pub pid: u32,
    /// The extra output it is on (MsOutputInfo::id), 0: the main one's workspaces.
    pub output: u32,
    pub parent: u64,
    pub sandbox: MsStr,
    pub identifier: MsStr,
    pub min_w: i32,
    pub min_h: i32,
}

pub const ASK_MOVE: u32 = 1;
pub const ASK_RESIZE: u32 = 2;
pub const ASK_DECORATION: u32 = 3;
pub const ASK_CLOSING: u32 = 4;
pub const ASK_ACTIVATION: u32 = 5;
pub const ASK_AXIS: u32 = 6;
pub const ASK_MONITOR: u32 = 7;
pub const ASK_TOUCH: u32 = 8;

/// plugin.h ms_ask: a question the core doesn't wait about (crate::asks).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsAsk {
    pub what: u32,
    pub arg: u32,
    pub window: u64,
    pub node: Handle,
    pub token: MsStr,
    pub dx: f64,
    pub dy: f64,
    pub v120_x: i32,
    pub v120_y: i32,
    pub source: u32,
    pub reserved: u32,
}

impl Default for MsAsk {
    fn default() -> MsAsk {
        // Safety: integers, floats and a null string: all valid as zero.
        unsafe { std::mem::zeroed() }
    }
}

/// plugin.h ms_key_rule: a key the interface may want (crate::key_rules).
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct MsKeyRule {
    pub sym: u32,
    pub mods: u32,
    pub mask: u32,
    pub reserved: u32,
}

/// plugin.h ms_strip_now: the strip as it is drawn this moment (Wm::strip_now).
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsStripNow {
    pub count: u32,
    pub horizontal: u32,
    pub w: f32,
    pub h: f32,
    pub pivot_x: f32,
    pub pivot_y: f32,
    pub zoom: f32,
    pub camera: f32,
    pub step: f32,
    pub slot_before: u32,
    pub slot_closing_before: u32,
    pub slot: f32,
    pub slot_closing: f32,
}

/// plugin.h ms_now: what holds now, for the plugin to read instead of asking (State::plugin_now).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsNow {
    pub size: u32,
    pub locked: u32,
    pub idle_inhibited: u32,
    pub test_input: u32,
    pub dnd_active: u32,
    pub owner: u32,
    pub repeat_rate: i32,
    pub repeat_delay: i32,
    pub remote_input: u32,
    pub key_char: u32,
    pub pointer_focus: Handle,
    pub pointer_node: Handle,
    pub client_pid: u32,
    pub region_count: u32,
    pub region: Handle,
    pub region_rects: *const MsRect,
    pub output_px_w: i32,
    pub output_px_h: i32,
    pub output_scale: f64,
    pub popups_of: u64,
    pub popups: u32,
    pub strip: MsStripNow,
    pub core_pid: u32,
    pub apart: u32,
    pub desk: u32,
    pub glass_sigma: f32,
    pub cursor: u32,
    pub input: u32,
}

/// ms_posture.
pub const MS_POSTURE_FOLDS: u32 = 1;
pub const MS_POSTURE_TABLET: u32 = 2;
pub const MS_POSTURE_TOUCH: u32 = 4;

/// ms_now.input.
pub const MS_INPUT_APART: u32 = 1;
pub const MS_INPUT_POINTER_HELD: u32 = 2;
pub const MS_INPUT_TOUCHED: u32 = 4;
pub const MS_INPUT_CLICKED: u32 = 8;
pub const MS_INPUT_TOUCH_ONLY: u32 = 16;

/// ms_field.
pub const MS_FIELD_ON: u32 = 1;
pub const MS_FIELD_TOUCHED: u32 = 2;
pub const MS_FIELD_CLICKED: u32 = 4;
pub const MS_FIELD_SECRET: u32 = 8;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsLayer {
    pub surface: Handle,
    pub name_space: MsStr,
    pub layer: u32,
    pub pid: u32,
    pub rect: MsRect,
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq)]
pub struct MsWorkspaces {
    pub active: u32,
    pub count: u32,
    pub overview: u32,
    pub reserved: u32,
    pub occupied: u64,
}

/// ms_output_info: one connected output (module outputs()).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsOutputInfo {
    pub id: u32,
    pub primary: u32,
    pub name: MsStr,
    pub rect: MsRect,
    pub scale: f64,
    pub refresh_mhz: u32,
    pub max_windows: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq)]
pub struct MsOutput {
    pub rect: MsRect,
    pub usable: MsRect,
    pub scale: f64,
    pub refresh_mhz: u32,
    pub reserved: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsLayerStyle {
    pub radius: f32,
    pub level: f32,
    pub blur: u32,
    pub rim: u32,
    pub hero: u32,
    pub reserved: u32,
}

pub const MOD_SHIFT: u32 = 1 << 0;
pub const MOD_CTRL: u32 = 1 << 1;
pub const MOD_ALT: u32 = 1 << 2;
pub const MOD_LOGO: u32 = 1 << 3;
pub const MOD_MAIN: u32 = 1 << 4;

pub const ARG_INT: u32 = 1;
pub const ARG_UINT: u32 = 2;
pub const ARG_FIXED: u32 = 3;
pub const ARG_STRING: u32 = 4;
pub const ARG_OBJECT: u32 = 5;
pub const ARG_NEW_ID: u32 = 6;
pub const ARG_ARRAY: u32 = 7;
pub const ARG_FD: u32 = 8;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsArg {
    pub ty: u32,
    pub i: i32,
    pub u: u32,
    pub reserved: u32,
    pub f: f64,
    pub object: Handle,
    pub data: *const c_char,
    pub len: usize,
}

impl Default for MsArg {
    fn default() -> Self {
        MsArg { ty: 0, i: 0, u: 0, reserved: 0, f: 0.0, object: 0, data: std::ptr::null(), len: 0 }
    }
}

#[allow(dead_code)] // the header's, never produced: unknown handles get 0 from surface_info
pub const SURFACE_UNKNOWN: u32 = 0;
pub const SURFACE_TOPLEVEL: u32 = 1;
pub const SURFACE_LAYER: u32 = 2;
pub const SURFACE_POPUP: u32 = 3;
pub const SURFACE_OTHER: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsSurfaceInfo {
    pub kind: u32,
    pub layer: u32,
    pub window_id: u64,
    pub name_space: MsStr,
    pub pid: u32,
    pub reserved: u32,
}

pub const ITEM_RECT: u32 = 1 << 0;
pub const ITEM_Z: u32 = 1 << 1;
pub const ITEM_RADIUS: u32 = 1 << 2;
pub const ITEM_MATERIAL: u32 = 1 << 3;
pub const ITEM_RIM: u32 = 1 << 4;
pub const ITEM_OPACITY: u32 = 1 << 5;
pub const ITEM_CONTENT_OPACITY: u32 = 1 << 6;
pub const ITEM_SPACE: u32 = 1 << 7;
pub const ITEM_INPUT: u32 = 1 << 8;
pub const ITEM_CONFIGURE: u32 = 1 << 9;
pub const ITEM_SHADOW: u32 = 1 << 10;
pub const ITEM_ORDER: u32 = 1 << 11;

pub const INPUT_PASSTHROUGH: u32 = 1;
pub const INPUT_KEYLESS: u32 = 2;

pub const SPACE_SCREEN: u32 = 0xffff_ffff;
pub const SPACE_CAMERA: u32 = 0xffff_fffe;
/// MS_SPACE_OUTPUT(id) = SPACE_OUTPUT_BASE + id (1..0xfffd).
pub const SPACE_OUTPUT_BASE: u32 = 0xffff_0000;

/// ms_item: properties a plugin sets on a scene item.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsItem {
    pub set: u32,
    pub clear: u32,
    pub rect: MsRect,
    pub z: f32,
    pub radius: f32,
    pub material: u32,
    pub rim: u32,
    pub opacity: f32,
    pub content_opacity: f32,
    pub space: u32,
    pub input: u32,
    pub configure_w: i32,
    pub configure_h: i32,
    pub shadow: u32,
    pub curve: u32,
    pub firm: u32,
    pub order: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsShadowParams {
    pub blur_per_z: f32,
    pub offset_per_z: f32,
    pub alpha: f32,
    pub ambient: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsRimParams {
    pub specular: f32,
    pub shininess: f32,
    pub back_light: f32,
    pub focus_tint: f32,
    pub lift: f32,
    pub focus_color: [f32; 3],
    pub bloom_strength: f32,
    pub bloom_px: f32,
    pub bloom_tail: f32,
    pub bloom_back: f32,
    pub bloom_reflect: f32,
    pub bloom_all_sides: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsLightParams {
    pub to_light_x: f32,
    pub to_light_y: f32,
    pub spread: f32,
    pub reserved: u32,
}

/// ms_camera_params.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsCameraParams {
    pub gap_rest: f32,
    pub gap_out: f32,
    pub zoom_out: f32,
    pub pivot_x: f32,
    pub pivot_y: f32,
    pub reserved: u32,
}

/// ms_lens_params.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsLensParams {
    pub band: f32,
    pub bend: f32,
    pub curve: f32,
    pub rgb_split: u32,
}

/// ms_glass_look.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsGlassLook {
    pub band: f32,
    pub bend: f32,
    pub curve: f32,
    pub split: f32,
    pub light: f32,
    pub blur: f32,
    pub brightness: f32,
    pub saturation: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsBlurParams {
    pub radius: f32,
    pub passes: u32,
    pub noise: f32,
    pub brightness: f32,
    pub contrast: f32,
    pub saturation: f32,
}

/// ms_input_config: libinput settings for every mouse and touchpad.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsInputConfig {
    pub mouse_speed: f32,
    pub mouse_scroll: f32,
    pub touchpad_speed: f32,
    pub touchpad_scroll: f32,
    pub touchpad_swipe: f32,
    pub mouse_accel: u32,
    pub mouse_natural: u32,
    pub tap_to_click: u32,
    pub touchpad_natural: u32,
    pub sentence_gestures: u32,
    pub mouse_debounce_ms: u32,
    pub wheel_debounce_ms: u32,
    pub pen_button: u32,
    pub pen_button2: u32,
    pub pen_eraser: u32,
    pub pen_pressure: f32,
}

/// ms_key_modes: sticky modifiers, double taps, the Caps Lock key.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsKeyModes {
    pub sticky: u32,
    pub sticky_ms: u32,
    pub double_ms: u32,
    pub shift_caps: u32,
    pub caps_key: u32,
    /// Game mode: the plugin's keys, then the client; no core bindings but VT switching.
    pub game: u32,
    /// Per-key debounce window in ms (0 = off).
    pub debounce_ms: u32,
    pub reserved: [u32; 1],
}

/// ms_keymap: runtime XKB layout/variant/options or custom keymap string.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsKeymap {
    pub layout: MsStr,
    pub variant: MsStr,
    pub options: MsStr,
    pub keymap: MsStr,
}

/// ms_remote_input: one event of a remote desktop session (remote_input.rs).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct MsRemoteInput {
    pub kind: u32,
    pub code: u32,
    pub pressed: u32,
    pub reserved: u32,
    pub x: f64,
    pub y: f64,
}

/// ms_remote_kind.
pub const MS_REMOTE_RELEASE_ALL: u32 = 0;
pub const MS_REMOTE_MOTION: u32 = 1;
pub const MS_REMOTE_MOTION_ABS: u32 = 2;
pub const MS_REMOTE_BUTTON: u32 = 3;
pub const MS_REMOTE_SCROLL: u32 = 4;
pub const MS_REMOTE_WHEEL: u32 = 5;
pub const MS_REMOTE_KEY: u32 = 6;
pub const MS_REMOTE_KEYSYM: u32 = 7;
pub const MS_REMOTE_OWN_KEY: u32 = 8;

/// ms_capture_source (capture_grant) and ms_capture_protocol (capture_frame).
pub const MS_CAPTURE_SRC_OUTPUT: u32 = 0;
pub const MS_CAPTURE_SRC_WINDOW: u32 = 1;
pub const MS_CAPTURE_PROTO_SCREENCOPY: u32 = 0;
pub const MS_CAPTURE_PROTO_EXT_OUTPUT: u32 = 1;
pub const MS_CAPTURE_PROTO_EXT_WINDOW: u32 = 2;

pub const MS_CAPS_LOCK: u32 = 0;
pub const MS_CAPS_ACTION: u32 = 1;
pub const MS_CAPS_ESCAPE: u32 = 2;
pub const MS_CAPS_BACKSPACE: u32 = 3;
pub const MS_CAPS_CTRL: u32 = 4;
pub const MS_CAPS_SUPER: u32 = 5;
pub const MS_CAPS_OFF: u32 = 6;

pub const MS_KEY_LATCHED: u32 = 1;
pub const MS_KEY_DOUBLE_TAP: u32 = 2;
pub const MS_KEY_CAPS: u32 = 3;

/// ms_capture: a window's picture read back into a memfd.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsCapture {
    pub fd: i32,
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub format: u32,
    pub scale: f32,
}

/// ms_texture: a SNAPSHOT node's picture as the core's GL texture (node_texture).
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsTexture {
    pub texture: u32,
    pub format: u32,
    pub width: i32,
    pub height: i32,
    pub reserved: [u32; 2],
}

/// ms_camera_follow: how the camera goes with a swipe's fingers.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct MsCameraFollow {
    pub x: f64,
    pub y: f64,
    pub position_x: f32,
    pub position_y: f32,
    pub position_min: f32,
    pub position_max: f32,
    pub zoom_x: f32,
    pub zoom_y: f32,
    pub zoom_min: f32,
    pub zoom_max: f32,
}

/// ms_shared_texture: that picture for another process (node_share).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsSharedTexture {
    pub fourcc: u32,
    pub planes: u32,
    pub width: i32,
    pub height: i32,
    pub modifier: u64,
    pub fd: [i32; 4],
    pub stride: [u32; 4],
    pub offset: [u32; 4],
    pub fence: i32,
    pub reserved: u32,
}

pub const NODE_RECT: u32 = 1;
pub const NODE_OUTLINE: u32 = 2;
pub const NODE_ICON: u32 = 3;
pub const NODE_DIM: u32 = 4;
#[allow(dead_code)] // the header's; nothing in the core branches on it
pub const NODE_CASTER: u32 = 5;
pub const NODE_SNAPSHOT: u32 = 6;
pub const NODE_CANVAS: u32 = 7;
pub const NODE_VIEW: u32 = 8;

/// canvas_size flags: the plugin covers every pixel at alpha 1.
pub const CANVAS_OPAQUE: u32 = 1;

/// ms_canvas_target reserved flags.
#[allow(dead_code)]
pub const CANVAS_BATCH_MORE: u32 = 1 << 0;

/// A compose canvas's canvas_paint: record, don't draw.
pub const CANVAS_RECORD: u32 = 1 << 1;
pub const CANVAS_ASYNC: u32 = 1 << 2;

/// ms_canvas_backdrop: what is under a compose canvas (canvas_compose).
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsCanvasBackdrop {
    pub texture: MsTexture,
    pub rect: MsRect,
    pub used_w: i32,
    pub used_h: i32,
    pub changed: u32,
    pub reserved: u32,
}

/// ms_canvas_target.
#[repr(C)]
pub struct MsCanvasTarget {
    pub fbo: u32,
    pub texture: u32,
    pub format: u32,
    pub fresh: u32,
    pub width: i32,
    pub height: i32,
    pub ndamage: u32,
    pub reserved: u32,
    pub damage: *const MsRect,
    pub wait_sync: u64,
}

pub const NODE_SET_RECT: u32 = 1 << 0;
pub const NODE_SET_Z: u32 = 1 << 1;
pub const NODE_SET_RADIUS: u32 = 1 << 2;
pub const NODE_SET_COLOR: u32 = 1 << 3;
pub const NODE_SET_COLOR2: u32 = 1 << 4;
pub const NODE_SET_OPACITY: u32 = 1 << 5;
pub const NODE_SET_SPACE: u32 = 1 << 6;
pub const NODE_SET_MATERIAL: u32 = 1 << 7;
pub const NODE_SET_RIM: u32 = 1 << 8;
pub const NODE_SET_SHADOW: u32 = 1 << 9;
pub const NODE_SET_RING: u32 = 1 << 10;
pub const NODE_SET_HOLES: u32 = 1 << 11;
pub const NODE_SET_ICON: u32 = 1 << 12;
pub const NODE_SET_CATCH: u32 = 1 << 13;
pub const NODE_SET_PASS: u32 = 1 << 14;
pub const NODE_SET_CATCH_RECTS: u32 = 1 << 15;
pub const NODE_SET_SHAPES: u32 = 1 << 16;
pub const NODE_SET_ORDER: u32 = 1 << 17;
pub const NODE_SET_DESKTOP: u32 = 1 << 18;
pub const NODE_SET_PRIVATE: u32 = 1 << 19;
pub const WIN_SSD: u32 = 1 << 6;
pub const WIN_KEYS_INHIBIT: u32 = 1 << 7;
pub const WIN_POINTER_LOCKED: u32 = 1 << 8;
pub const WIN_CAPTURE_HIDDEN: u32 = 1 << 9;
pub const WIN_PAGE_ONLY: u32 = 1 << 10;

/// ms_node: a plugin-drawn item's properties.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsNode {
    pub set: u32,
    pub curve: u32,
    pub rect: MsRect,
    pub z: f32,
    pub radius: f32,
    pub color: [f32; 4],
    pub color2: [f32; 4],
    pub opacity: f32,
    pub space: u32,
    pub material: u32,
    pub rim: u32,
    pub shadow: u32,
    pub ring_px: f32,
    pub nholes: u32,
    pub hole_radius: f32,
    pub holes: [MsRect; 4],
    pub icon: MsStr,
    pub firm: u32,
    pub desktop: u32,
    pub catch_rects: *const MsRect,
    pub ncatch: u32,
    pub reserved2: u32,
    pub shapes: *const MsShape,
    pub nshapes: u32,
    pub reserved3: u32,
    pub order: f32,
    pub reserved4: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsShape {
    pub rect: MsRect,
    pub radius: f32,
    pub reserved: u32,
}

pub const GESTURE_SWIPE: u32 = 1;
pub const GESTURE_PINCH: u32 = 2;
pub const GESTURE_HOLD: u32 = 3;
pub const GESTURE_EDGE: u32 = 4;

/// ms_side
pub const MS_SIDE_LEFT: u32 = 1;
pub const MS_SIDE_TOP: u32 = 2;
pub const MS_SIDE_RIGHT: u32 = 3;
pub const MS_SIDE_BOTTOM: u32 = 4;
pub const GESTURE_BEGIN: u32 = 1;
pub const GESTURE_UPDATE: u32 = 2;
pub const GESTURE_END: u32 = 3;
pub const GESTURE_CANCEL: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct MsGesture {
    pub kind: u32,
    pub phase: u32,
    pub fingers: u32,
    pub reserved: u32,
    pub dx: f64,
    pub dy: f64,
    pub scale: f64,
    pub rotation: f64,
}

pub type ReplyFn = unsafe extern "C" fn(user: *mut c_void, text: MsStr);

type Ctx = *mut c_void;

/// ms_fused_span: past side `side` (1 left, 2 top, 3 right, 4 bottom),
/// between `from` and `to` along it (node px), another surface carries on,
/// joined through a fillet of `fillet` px.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct MsFusedSpan {
    pub side: u32,
    pub from: f32,
    pub to: f32,
    pub fillet: f32,
}

#[repr(C)]
pub struct MsHost {
    pub abi_version: u32,
    pub size: u32,
    pub ctx: Ctx,

    pub log: unsafe extern "C" fn(Ctx, c_int, MsStr),
    pub stash: unsafe extern "C" fn(Ctx, *const c_void, usize),
    pub time_ms: unsafe extern "C" fn(Ctx) -> u64,
    pub timer_start: unsafe extern "C" fn(Ctx, u32, u32) -> Handle,
    pub timer_cancel: unsafe extern "C" fn(Ctx, Handle),
    pub spawn: unsafe extern "C" fn(Ctx, MsStr) -> u32,
    pub request_reload: unsafe extern "C" fn(Ctx),

    pub window_activate: unsafe extern "C" fn(Ctx, u64),
    pub window_close: unsafe extern "C" fn(Ctx, u64),
    pub window_set_minimized: unsafe extern "C" fn(Ctx, u64, u32),
    pub window_set_maximized: unsafe extern "C" fn(Ctx, u64, u32),
    pub window_set_fullscreen: unsafe extern "C" fn(Ctx, u64, u32),
    pub window_set_floating: unsafe extern "C" fn(Ctx, u64, u32),
    pub window_move_to_workspace: unsafe extern "C" fn(Ctx, u64, u32),
    pub workspace_activate: unsafe extern "C" fn(Ctx, u32),
    pub overview_set: unsafe extern "C" fn(Ctx, u32),
    pub action: unsafe extern "C" fn(Ctx, MsStr, i32, i32) -> c_int,
    pub reserve_area: unsafe extern "C" fn(Ctx, i32, i32, i32, i32),

    pub layer_style: unsafe extern "C" fn(Ctx, MsStr, *const MsLayerStyle),
    pub hero_origin: unsafe extern "C" fn(Ctx, MsStr, MsRect),
    pub dock_icon: unsafe extern "C" fn(Ctx, MsStr, MsRect),
    pub app_icon: unsafe extern "C" fn(Ctx, MsStr, MsStr),

    pub request_json: unsafe extern "C" fn(Ctx, MsStr, Option<ReplyFn>, *mut c_void) -> c_int,

    pub socket_listen: unsafe extern "C" fn(Ctx, MsStr) -> Handle,
    pub socket_send: unsafe extern "C" fn(Ctx, Handle, *const c_void, usize) -> c_int,
    pub socket_close: unsafe extern "C" fn(Ctx, Handle),
    pub socket_set_tag: unsafe extern "C" fn(Ctx, Handle, MsStr),

    pub proto_global: unsafe extern "C" fn(Ctx, MsStr, MsStr, u32) -> Handle,
    pub proto_send: unsafe extern "C" fn(Ctx, Handle, u32, *const MsArg, u32) -> c_int,
    pub proto_create: unsafe extern "C" fn(Ctx, Handle, MsStr, u32) -> Handle,
    pub proto_destroy: unsafe extern "C" fn(Ctx, Handle),
    pub proto_error: unsafe extern "C" fn(Ctx, Handle, u32, MsStr),
    pub proto_set_tag: unsafe extern "C" fn(Ctx, Handle, MsStr),

    pub surface_info: unsafe extern "C" fn(Ctx, Handle, *mut MsSurfaceInfo) -> c_int,
    pub client_pid: unsafe extern "C" fn(Ctx, Handle) -> u32,

    pub item_set: unsafe extern "C" fn(Ctx, Handle, *const MsItem) -> c_int,
    pub shadow_params: unsafe extern "C" fn(Ctx, *const MsShadowParams),
    pub rim_params: unsafe extern "C" fn(Ctx, *const MsRimParams),
    pub blur_params: unsafe extern "C" fn(Ctx, *const MsBlurParams),
    pub light_params: unsafe extern "C" fn(Ctx, *const MsLightParams),

    pub process_spawn: unsafe extern "C" fn(Ctx, MsStr, MsStr) -> Handle,
    pub process_signal: unsafe extern "C" fn(Ctx, Handle, c_int) -> c_int,
    pub camera_set: unsafe extern "C" fn(Ctx, f32, f32, u32, u32),
    pub node_create: unsafe extern "C" fn(Ctx, u32) -> Handle,
    pub node_set: unsafe extern "C" fn(Ctx, Handle, *const MsNode) -> c_int,
    pub node_destroy: unsafe extern "C" fn(Ctx, Handle),
    pub item_shape: unsafe extern "C" fn(Ctx, Handle, *const MsRect, f32, f32) -> c_int,
    pub pointer_grab_end: unsafe extern "C" fn(Ctx),
    pub node_snapshot: unsafe extern "C" fn(Ctx, Handle, Handle, *const MsRect) -> c_int,
    pub space_at: unsafe extern "C" fn(Ctx, f64, f64, *mut u32, *mut f64, *mut f64) -> c_int,
    pub process_pid: unsafe extern "C" fn(Ctx, Handle) -> u32,
    pub workspace_insert: unsafe extern "C" fn(Ctx, u32) -> c_int,
    pub workspace_remove: unsafe extern "C" fn(Ctx, u32) -> c_int,
    pub input_config: unsafe extern "C" fn(Ctx, *const MsInputConfig),
    pub proto_global_allow: unsafe extern "C" fn(Ctx, Handle, u32, MsStr) -> c_int,
    pub capture_blank: unsafe extern "C" fn(Ctx, u32, u32),
    pub luminance_watch: unsafe extern "C" fn(Ctx, u32),
    pub surface_capture: unsafe extern "C" fn(Ctx, Handle, *mut MsCapture) -> c_int,
    pub socket_send_fd: unsafe extern "C" fn(Ctx, Handle, *const c_void, usize, c_int) -> c_int,
    pub input_popup_pin: unsafe extern "C" fn(Ctx, u32),
    pub pointer_grab_begin: unsafe extern "C" fn(Ctx) -> c_int,
    pub item_reveal: unsafe extern "C" fn(Ctx, Handle, *const MsReveal) -> c_int,
    pub node_picture: unsafe extern "C" fn(Ctx, Handle, *const MsRect, *const MsRect, f32, u32) -> c_int,
    pub motion_takeover: unsafe extern "C" fn(Ctx, u32),
    pub workspace_axis: unsafe extern "C" fn(Ctx, u32),
    pub overview_scrub: unsafe extern "C" fn(Ctx, f32, u32),
    pub pid_uid: unsafe extern "C" fn(Ctx, u32) -> u32,
    pub owner_set: unsafe extern "C" fn(Ctx, u32),
    pub owner_get: unsafe extern "C" fn(Ctx) -> u32,
    pub wayland_listen_fd: unsafe extern "C" fn(Ctx, c_int) -> c_int,
    pub socket_listen_fd: unsafe extern "C" fn(Ctx, c_int) -> Handle,
    pub item_reveal_outline: unsafe extern "C" fn(Ctx, Handle, *const MsReveal, *const MsOutline) -> c_int,
    pub idle_inhibit: unsafe extern "C" fn(Ctx, u32),
    pub key_hold: unsafe extern "C" fn(Ctx),
    pub key_hold_end: unsafe extern "C" fn(Ctx, u32),
    pub window_open: unsafe extern "C" fn(Ctx, u64) -> c_int,
    pub camera_params: unsafe extern "C" fn(Ctx, *const MsCameraParams),
    pub pointer_focus: unsafe extern "C" fn(Ctx) -> Handle,
    pub node_pixels: unsafe extern "C" fn(Ctx, Handle, i32, i32, *const u8) -> c_int,
    pub strip_slot: unsafe extern "C" fn(Ctx, u32, f32, u32),
    pub item_fx_opacity: unsafe extern "C" fn(Ctx, Handle, f32, u32) -> c_int,
    pub node_attach: unsafe extern "C" fn(Ctx, Handle, Handle) -> c_int,
    pub output_gamma: unsafe extern "C" fn(Ctx, *const u16, u32) -> c_int,
    pub shroud_set: unsafe extern "C" fn(Ctx, f32, f32),
    pub item_shroud: unsafe extern "C" fn(Ctx, Handle, f32) -> c_int,
    pub idle_inhibited: unsafe extern "C" fn(Ctx) -> u32,
    pub session_locked: unsafe extern "C" fn(Ctx) -> u32,
    pub canvas_size: unsafe extern "C" fn(Ctx, Handle, i32, i32, u32) -> c_int,
    pub canvas_damage: unsafe extern "C" fn(Ctx, Handle, *const MsRect) -> c_int,
    pub gl_proc: unsafe extern "C" fn(Ctx, *const std::ffi::c_char) -> *mut c_void,
    pub gl_make_current: unsafe extern "C" fn(Ctx) -> c_int,
    pub fd_watch: unsafe extern "C" fn(Ctx, c_int, u32) -> Handle,
    pub fd_unwatch: unsafe extern "C" fn(Ctx, Handle),
    pub icon_rgba: unsafe extern "C" fn(Ctx, MsStr, i32, *mut u8) -> c_int,
    pub node_view: unsafe extern "C" fn(Ctx, Handle, Handle, *const MsRect) -> c_int,
    pub node_bloom: unsafe extern "C" fn(Ctx, Handle, f32, f32, u32) -> c_int,
    pub key_repeat: unsafe extern "C" fn(Ctx, *mut i32, *mut i32),
    pub dnd_start: unsafe extern "C" fn(Ctx, *const MsDndItem, u32, u32) -> c_int,
    pub node_drop: unsafe extern "C" fn(Ctx, Handle, u32) -> c_int,
    pub output_capture: unsafe extern "C" fn(Ctx, *const MsRect, u32) -> Handle,
    pub record_size: unsafe extern "C" fn(Ctx, *const MsRect, *mut i32, *mut i32) -> c_int,
    pub record_start: unsafe extern "C" fn(Ctx, *const MsRect, u32, u32, MsStr, MsStr) -> Handle,
    pub record_stop: unsafe extern "C" fn(Ctx, Handle) -> c_int,
    pub key_char: unsafe extern "C" fn(Ctx) -> u32,
    pub wallpaper_set: unsafe extern "C" fn(Ctx, MsStr),
    pub pointer_node: unsafe extern "C" fn(Ctx) -> Handle,
    pub cursor_hide: unsafe extern "C" fn(Ctx, u32),
    pub node_texture: unsafe extern "C" fn(Ctx, Handle, *mut MsTexture) -> c_int,
    pub clipboard_set: unsafe extern "C" fn(Ctx, *const MsDndItem, u32) -> c_int,
    pub canvas_backdrop: unsafe extern "C" fn(Ctx, Handle, *const MsRect, i32) -> c_int,
    pub lens_params: unsafe extern "C" fn(Ctx, *const MsLensParams),
    pub region_rects: unsafe extern "C" fn(Ctx, Handle, *mut MsRect, u32) -> u32,
    pub item_glass_boxes: unsafe extern "C" fn(Ctx, Handle, *const MsRect, u32) -> c_int,
    pub key_tap: unsafe extern "C" fn(Ctx, u32, u32) -> c_int,
    pub shadow_heights: unsafe extern "C" fn(Ctx, f32, f32),
    pub window_ping: unsafe extern "C" fn(Ctx, u64) -> i64,
    pub gl_worker_context: unsafe extern "C" fn(Ctx) -> u64,
    pub gl_worker_bind: unsafe extern "C" fn(Ctx, u64) -> c_int,
    pub gl_worker_destroy: unsafe extern "C" fn(Ctx, u64),
    pub canvas_async: unsafe extern "C" fn(Ctx, Handle, u32) -> c_int,
    pub canvas_ready: unsafe extern "C" fn(Ctx, Handle, u32, u64) -> c_int,
    pub cursor_named: unsafe extern "C" fn(Ctx, MsStr),
    pub paper_grain: unsafe extern "C" fn(Ctx, u32, u32, u32),
    pub node_reveal_size: unsafe extern "C" fn(Ctx, Handle, f32, f32) -> c_int,
    pub node_fused_edges: unsafe extern "C" fn(Ctx, Handle, *const MsFusedSpan, u32) -> c_int,
    pub cursor_config: unsafe extern "C" fn(Ctx, MsStr, u32),
    pub node_span: unsafe extern "C" fn(Ctx, Handle, u32) -> c_int,
    pub item_rect_f: unsafe extern "C" fn(Ctx, Handle, *const MsFRect, u32, u32) -> c_int,
    pub node_rect_f: unsafe extern "C" fn(Ctx, Handle, *const MsFRect, u32, u32) -> c_int,
    pub node_shapes_f: unsafe extern "C" fn(Ctx, Handle, *const MsFShape, u32) -> c_int,
    pub item_reveal_f: unsafe extern "C" fn(Ctx, Handle, *const MsFReveal, *const MsFOutline) -> c_int,
    pub node_picture_f: unsafe extern "C" fn(Ctx, Handle, *const MsFRect, *const MsFRect, f32, u32) -> c_int,
    pub activation_token_new: unsafe extern "C" fn(Ctx, MsStr, *mut c_char, u32) -> u32,
    pub window_sandbox: unsafe extern "C" fn(Ctx, u64, *mut c_char, u32) -> u32,
    pub proto_global_sandboxed: unsafe extern "C" fn(Ctx, Handle, u32) -> c_int,
    pub node_edge_outline: unsafe extern "C" fn(Ctx, Handle, *const MsOutlinePiece, u32, *const MsFShape, *const MsFRect, f32, u32) -> c_int,
    pub frame_request: unsafe extern "C" fn(Ctx),
    pub item_edge_outline: unsafe extern "C" fn(Ctx, Handle, *const MsOutlinePiece, u32, *const MsFShape, *const MsFRect, f32, u32) -> c_int,
    pub key_modes: unsafe extern "C" fn(Ctx, *const MsKeyModes),
    pub capture_clients: unsafe extern "C" fn(Ctx, *const c_char),
    pub capture_grant: unsafe extern "C" fn(Ctx, u32, u32, u64, u32),
    pub window_identifier: unsafe extern "C" fn(Ctx, u64, *mut c_char, u32) -> u32,
    pub set_keymap: unsafe extern "C" fn(Ctx, *const MsKeymap) -> c_int,
    pub remote_input: unsafe extern "C" fn(Ctx, *const MsRemoteInput) -> c_int,
    pub remote_input_now: unsafe extern "C" fn(Ctx) -> u32,
    pub pointer_warp: unsafe extern "C" fn(Ctx, f64, f64) -> c_int,
    pub window_damage: unsafe extern "C" fn(Ctx, u64, *mut MsRect, c_int) -> c_int,
    pub window_read: unsafe extern "C" fn(Ctx, u64, f64, *mut u8, usize, *mut i32, *mut i32) -> c_int,
    pub window_scroll: unsafe extern "C" fn(Ctx, u64, f64, f64, f64, f64, u32) -> c_int,
    pub window_capture_hide: unsafe extern "C" fn(Ctx, u64, u32) -> c_int,
    pub secure_input: unsafe extern "C" fn(Ctx, u32),
    pub test_input: unsafe extern "C" fn(Ctx) -> c_int,
    pub window_min_size: unsafe extern "C" fn(Ctx, u64, *mut i32, *mut i32) -> c_int,
    pub window_popups_dismiss: unsafe extern "C" fn(Ctx, u64) -> c_int,
    pub dnd_active: unsafe extern "C" fn(Ctx) -> c_int,
    pub glass_view: unsafe extern "C" fn(Ctx, Handle, u32, Handle, f32) -> f32,
    pub handle_next: unsafe extern "C" fn(Ctx, Handle),
    pub now: unsafe extern "C" fn(Ctx) -> *const MsNow,
    pub key_rules: unsafe extern "C" fn(Ctx, *const MsKeyRule, u32),
    pub key_answer: unsafe extern "C" fn(Ctx, u64, u32),
    pub input_rules: unsafe extern "C" fn(Ctx, u32, u32),
    pub answer: unsafe extern "C" fn(Ctx, u64, u32),
    pub dnd_accept: unsafe extern "C" fn(Ctx, Handle, u32, u32),
    pub replay: unsafe extern "C" fn(Ctx),
    pub window_hold: unsafe extern "C" fn(Ctx, u32),
    pub window_placed: unsafe extern "C" fn(Ctx, u64),
    pub command_answer: unsafe extern "C" fn(Ctx, u64, MsStr),
    pub canvas_device: unsafe extern "C" fn(Ctx, *mut std::ffi::c_char, u32, *mut u64, u32) -> u32,
    pub canvas_buffer: unsafe extern "C" fn(Ctx, Handle, u32, c_int, u32, u32, u64) -> c_int,
    pub canvas_show: unsafe extern "C" fn(Ctx, Handle, u32, *const MsRect, u32) -> c_int,
    pub node_share: unsafe extern "C" fn(Ctx, Handle, *mut MsSharedTexture) -> c_int,
    pub node_follow: unsafe extern "C" fn(Ctx, Handle, f64, f64) -> c_int,
    pub camera_follow: unsafe extern "C" fn(Ctx, *const MsCameraFollow),
    pub gpu_time: unsafe extern "C" fn(Ctx) -> u64,
    pub person_set: unsafe extern "C" fn(Ctx, u32),
    pub client_add: unsafe extern "C" fn(Ctx, u32, c_int, MsStr) -> c_int,
    pub desk_add: unsafe extern "C" fn(Ctx, u32, *const c_void, usize) -> c_int,
    pub desk_remove: unsafe extern "C" fn(Ctx, u32) -> c_int,
    pub desk_say: unsafe extern "C" fn(Ctx, u32, MsStr) -> c_int,
    pub node_desk: unsafe extern "C" fn(Ctx, Handle, u32) -> c_int,
    pub glass_from: unsafe extern "C" fn(Ctx, Handle, Handle),
    pub item_frame: unsafe extern "C" fn(Ctx, Handle, f32, f32, f32, f32, f32) -> c_int,
    pub place_share: unsafe extern "C" fn(Ctx, Handle, u32, Handle, *const MsFRect),
    pub window_input: unsafe extern "C" fn(Ctx, u64, *const MsWindowInput) -> c_int,
    pub node_glass: unsafe extern "C" fn(Ctx, Handle, *const MsGlassLook) -> c_int,
    pub window_read_open: unsafe extern "C" fn(Ctx, u64, f64, *mut u8, usize, *mut MsRect) -> c_int,
    pub window_page_only: unsafe extern "C" fn(Ctx, u64, u32) -> c_int,
    pub screen_inset: unsafe extern "C" fn(Ctx, i32, i32, i32, i32),
    pub node_fingers: unsafe extern "C" fn(Ctx, Handle, u32),
    pub window_game: unsafe extern "C" fn(Ctx, u64, u32),
    pub window_popups_at: unsafe extern "C" fn(Ctx, u64, u32, i32, i32),
    pub window_float_at: unsafe extern "C" fn(Ctx, u64, i32, i32),
    pub touch_edges: unsafe extern "C" fn(Ctx, u32),
}

/// ms_finger_phase.
pub const FINGER_DOWN: u32 = 0;
pub const FINGER_MOVED: u32 = 1;
pub const FINGER_UP: u32 = 2;
pub const FINGER_CANCEL: u32 = 3;

/// ms_window_input: input for one window (window_input.rs).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct MsWindowInput {
    pub kind: u32,
    pub code: u32,
    pub mods: u32,
    pub flags: u32,
    pub x: f64,
    pub y: f64,
}

/// ms_window_input.flags.
pub const MS_WINDOW_INPUT_APART: u32 = 1;
pub const MS_WINDOW_INPUT_POPUPS: u32 = 2;

/// ms_window_input_kind.
pub const MS_WINDOW_INPUT_LEAVE: u32 = 0;
pub const MS_WINDOW_INPUT_POINT: u32 = 1;
pub const MS_WINDOW_INPUT_CLICK: u32 = 2;
pub const MS_WINDOW_INPUT_KEY: u32 = 3;

/// ms_cursor_kind (ms_now.cursor).
pub const MS_CURSOR_OTHER: u32 = 0;
pub const MS_CURSOR_DEFAULT: u32 = 1;
pub const MS_CURSOR_HAND: u32 = 2;
pub const MS_CURSOR_TEXT: u32 = 3;
pub const MS_CURSOR_BUSY: u32 = 4;

pub const MS_SCROLL_END: u32 = 1;
pub const MS_SCROLL_HOLD: u32 = 2;
pub const MS_SCROLL_APART: u32 = 4;

/// ms_outline_piece: one piece of a declared outline (a segment, side 0, or
/// an arc of (cx, cy, r) on its left/right half, side -1/+1, doubled when concave).
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MsOutlinePiece {
    pub ax: f32,
    pub ay: f32,
    pub bx: f32,
    pub by: f32,
    pub cx: f32,
    pub cy: f32,
    pub r: f32,
    pub side: f32,
}
pub const MS_OUTLINE_PIECES_MAX: usize = 32;
pub const MS_EDGE_COVER: u32 = 1 << 0;
pub const MS_EDGE_RECT_PX: u32 = 1 << 1;

/// ms_dnd_item: one type of a drag's data.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsDndItem {
    pub mime: MsStr,
    pub data: *const c_void,
    pub len: usize,
}

/// ms_reveal.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct MsReveal {
    pub rect: MsRect,
    pub radius: f32,
    pub content: MsRect,
    pub content_radius: f32,
    pub fill: [f32; 4],
    pub curve: u32,
    pub flags: u32,
}
/// ms_outline.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct MsOutline {
    pub corners: [f32; 4],
    pub join: MsRect,
    pub fillet: f32,
    pub flags: u32,
}
/// ms_frect: an MsRect with fractions kept (logical px).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct MsFRect {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}
/// ms_fshape.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsFShape {
    pub rect: MsFRect,
    pub radius: f32,
    pub reserved: u32,
}
/// ms_freveal.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsFReveal {
    pub rect: MsFRect,
    pub radius: f32,
    pub content: MsFRect,
    pub content_radius: f32,
    pub fill: [f32; 4],
    pub curve: u32,
    pub flags: u32,
}
/// ms_foutline.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsFOutline {
    pub corners: [f32; 4],
    pub join: MsFRect,
    pub fillet: f32,
    pub flags: u32,
}
pub const OUTLINE_JOIN: u32 = 1;
pub const OUTLINE_CUT: u32 = 2;
/// ms_item.rim: the edge bloom only, no ring (the client draws its own edge).
pub const RIM_BLOOM: u32 = 2;
pub const REVEAL_CONTENT: u32 = 1;
pub const TAKE_SPAWN: u32 = 1;
pub const TAKE_MINIMIZE: u32 = 2;
pub const TAKE_CLOSE: u32 = 4;
pub const TAKE_OVERVIEW: u32 = 8;

/// Filled in by the plugin; every callback may be null.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MsModule {
    pub abi_version: u32,
    pub size: u32,
    pub this: *mut c_void,

    pub unload: Option<unsafe extern "C" fn(*mut c_void)>,
    pub window: Option<unsafe extern "C" fn(*mut c_void, u32, *const MsWindow)>,
    pub layer: Option<unsafe extern "C" fn(*mut c_void, u32, *const MsLayer)>,
    pub workspaces: Option<unsafe extern "C" fn(*mut c_void, *const MsWorkspaces)>,
    pub output: Option<unsafe extern "C" fn(*mut c_void, *const MsOutput)>,
    pub key: Option<unsafe extern "C" fn(*mut c_void, u32, u32, u32) -> c_int>,
    pub socket_open: Option<unsafe extern "C" fn(*mut c_void, Handle, Handle, u32, MsStr)>,
    pub socket_data: Option<unsafe extern "C" fn(*mut c_void, Handle, *const c_char, usize)>,
    pub socket_closed: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub proto_object: Option<unsafe extern "C" fn(*mut c_void, Handle, MsStr, u32, Handle, MsStr)>,
    pub proto_request: Option<unsafe extern "C" fn(*mut c_void, Handle, u32, *const MsArg, u32)>,
    pub proto_destroyed: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub timer: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub command: Option<unsafe extern "C" fn(*mut c_void, MsStr, Option<ReplyFn>, *mut c_void)>,
    pub surface_commit: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub gesture: Option<unsafe extern "C" fn(*mut c_void, *const MsGesture) -> c_int>,
    pub pointer: Option<unsafe extern "C" fn(*mut c_void, f64, f64)>,
    pub process_open: Option<unsafe extern "C" fn(*mut c_void, Handle, u32, MsStr)>,
    pub process_exit: Option<unsafe extern "C" fn(*mut c_void, Handle, i32)>,
    pub settled: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub camera: Option<unsafe extern "C" fn(*mut c_void, f32, f32, u32)>,
    pub move_request: Option<unsafe extern "C" fn(*mut c_void, u64) -> c_int>,
    pub button: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
    pub grab_end: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    pub capture_frame: Option<unsafe extern "C" fn(*mut c_void, Handle, u32, u32, Handle, u32)>,
    pub luminance: Option<unsafe extern "C" fn(*mut c_void, *const f32, u32, u32, u32, u32)>,
    pub decoration: Option<unsafe extern "C" fn(*mut c_void, u64, u32) -> c_int>,
    pub closing: Option<unsafe extern "C" fn(*mut c_void, u64, Handle) -> c_int>,
    pub resize_request: Option<unsafe extern "C" fn(*mut c_void, u64, u32) -> c_int>,
    pub activity: Option<unsafe extern "C" fn(*mut c_void)>,
    pub axis: Option<unsafe extern "C" fn(*mut c_void, f64, f64, i32, i32, u32) -> c_int>,
    pub canvas_paint: Option<unsafe extern "C" fn(*mut c_void, Handle, *const MsCanvasTarget)>,
    pub fd_ready: Option<unsafe extern "C" fn(*mut c_void, Handle, u32)>,
    pub key_up: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
    pub dnd_over: Option<unsafe extern "C" fn(*mut c_void, Handle, f64, f64, *const MsStr, u32, u32, u32, *mut u32) -> u32>,
    pub dnd_leave: Option<unsafe extern "C" fn(*mut c_void, Handle)>,
    pub dnd_drop: Option<unsafe extern "C" fn(*mut c_void, Handle, f64, f64, MsStr, *const c_void, usize, u32, u32)>,
    pub dnd_end: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
    pub output_captured: Option<unsafe extern "C" fn(*mut c_void, Handle, *const MsCapture)>,
    pub clipboard_owner: Option<unsafe extern "C" fn(*mut c_void, MsStr)>,
    pub blur_texture: Option<unsafe extern "C" fn(*mut c_void, u32, u32, i32, i32, f32) -> c_int>,
    pub canvas_compose: Option<unsafe extern "C" fn(*mut c_void, Handle, *const MsCanvasTarget, *const MsCanvasBackdrop) -> c_int>,
    pub outputs: Option<unsafe extern "C" fn(*mut c_void, *const MsOutputInfo, u32)>,
    pub window_icon: Option<unsafe extern "C" fn(*mut c_void, u64, MsStr, *const u8, i32)>,
    pub window_activation: Option<unsafe extern "C" fn(*mut c_void, u64, u32, MsStr) -> c_int>,
    pub frame: Option<unsafe extern "C" fn(*mut c_void, u64)>,
    pub key_gesture: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
    pub window_content: Option<unsafe extern "C" fn(*mut c_void, u64)>,
    pub dnd_changed: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    pub window_pinged: Option<unsafe extern "C" fn(*mut c_void, u64, i64)>,
    pub key_ask: Option<unsafe extern "C" fn(*mut c_void, u64, u32, u32)>,
    pub ask: Option<unsafe extern "C" fn(*mut c_void, u64, *const MsAsk)>,
    pub dnd_at: Option<unsafe extern "C" fn(*mut c_void, Handle, f64, f64, *const MsStr, u32, u32, u32)>,
    pub command_ask: Option<unsafe extern "C" fn(*mut c_void, u64, MsStr)>,
    pub canvas_shown: Option<unsafe extern "C" fn(*mut c_void, Handle, u32, u32, c_int)>,
    pub desk_shown: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    pub desk_said: Option<unsafe extern "C" fn(*mut c_void, u32, MsStr)>,
    pub finger: Option<unsafe extern "C" fn(*mut c_void, Handle, u32, u32, f64, f64)>,
    pub keymap: Option<unsafe extern "C" fn(*mut c_void, MsStr)>,
    pub posture: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    pub text_field: Option<unsafe extern "C" fn(*mut c_void, u32)>,
}

pub const MS_ACTIVATION_INPUT: u32 = 0;
pub const MS_ACTIVATION_LAUNCH: u32 = 1;

impl MsModule {
    pub fn zeroed() -> MsModule {
        // Safety: every field is an integer, a pointer or an Option<fn>, all
        // of which are valid as zero.
        unsafe { std::mem::zeroed() }
    }

    /// The callbacks a plugin built against an older (shorter) header
    /// doesn't know about are cleared, not read past its struct.
    pub fn truncate_to(&mut self, size: usize) {
        let full = std::mem::size_of::<MsModule>();
        if size < full {
            let base = self as *mut MsModule as *mut u8;
            // Safety: zeroing the tail of our own struct; all-zero is valid.
            unsafe { std::ptr::write_bytes(base.add(size), 0, full - size) };
        }
    }
}

pub type InitFn = unsafe extern "C" fn(*const MsHost, *const c_void, usize, *mut MsModule) -> c_int;

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::size_of;

    // The C layout on x86_64/aarch64 Linux (LP64): sizeof/offsetof from gcc on plugin.h.
    #[test]
    fn sizes_match_the_header() {
        assert_eq!(size_of::<MsStr>(), 16);
        assert_eq!(size_of::<MsRect>(), 16);
        assert_eq!(std::mem::offset_of!(MsWindow, parent), 80);
        assert_eq!(size_of::<MsLayer>(), 8 + 16 + 4 + 4 + 16);
        assert_eq!(size_of::<MsWorkspaces>(), 24);
        assert_eq!(size_of::<MsOutput>(), 16 + 16 + 8 + 4 + 4);
        assert_eq!(size_of::<MsLayerStyle>(), 24);
        assert_eq!(size_of::<MsArg>(), 4 * 4 + 8 + 8 + 8 + 8);
        assert_eq!(size_of::<MsSurfaceInfo>(), 4 + 4 + 8 + 16 + 4 + 4);
        assert_eq!(size_of::<MsHost>(), 1560);
        assert_eq!(std::mem::offset_of!(MsHost, touch_edges), 1552);
        assert_eq!(std::mem::offset_of!(MsHost, window_game), 1528);
        assert_eq!(std::mem::offset_of!(MsHost, window_float_at), 1544);
        assert_eq!(std::mem::offset_of!(MsHost, node_fingers), 1520);
        assert_eq!(std::mem::offset_of!(MsModule, finger), 472);
        assert_eq!(size_of::<MsModule>(), 504);
        assert_eq!(std::mem::offset_of!(MsHost, window_page_only), 1504);
        assert_eq!(std::mem::offset_of!(MsHost, window_read_open), 1496);
        assert_eq!(std::mem::offset_of!(MsHost, window_input), 1480);
        assert_eq!(std::mem::offset_of!(MsHost, node_glass), 1488);
        assert_eq!(size_of::<MsGlassLook>(), 32);
        assert_eq!(size_of::<MsWindowInput>(), 32);
        assert_eq!(std::mem::offset_of!(MsWindowInput, x), 16);
        assert_eq!(std::mem::offset_of!(MsNow, cursor), 176);
        assert_eq!(std::mem::offset_of!(MsHost, place_share), 1472);
        assert_eq!(std::mem::offset_of!(MsHost, item_frame), 1464);
        assert_eq!(std::mem::offset_of!(MsHost, glass_from), 1456);
        assert_eq!(std::mem::offset_of!(MsNow, glass_sigma), 172);
        assert_eq!(std::mem::offset_of!(MsHost, desk_add), 1424);
        assert_eq!(std::mem::offset_of!(MsHost, node_desk), 1448);
        assert_eq!(std::mem::offset_of!(MsModule, desk_shown), 456);
        assert_eq!(std::mem::offset_of!(MsNow, desk), 168);
        assert_eq!(std::mem::offset_of!(MsHost, camera_follow), 1392);
        assert_eq!(std::mem::offset_of!(MsHost, gpu_time), 1400);
        assert_eq!(std::mem::offset_of!(MsHost, client_add), 1416);
        assert_eq!(size_of::<MsCameraFollow>(), 48);
        assert_eq!(std::mem::offset_of!(MsHost, node_follow), 1384);
        assert_eq!(size_of::<MsSharedTexture>(), 80);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_device), 1352);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_buffer), 1360);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_show), 1368);
        assert_eq!(std::mem::offset_of!(MsHost, node_share), 1376);
        assert_eq!(std::mem::offset_of!(MsHost, replay), 1320);
        assert_eq!(std::mem::offset_of!(MsHost, command_answer), 1344);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_show), 1368);
        assert_eq!(std::mem::offset_of!(MsHost, node_share), 1376);
        assert_eq!(std::mem::offset_of!(MsModule, canvas_shown), 448);
        assert_eq!(std::mem::offset_of!(MsModule, command_ask), 440);
        assert_eq!(std::mem::offset_of!(MsHost, input_rules), 1296);
        assert_eq!(std::mem::offset_of!(MsHost, answer), 1304);
        assert_eq!(std::mem::offset_of!(MsHost, dnd_accept), 1312);
        assert_eq!(std::mem::offset_of!(MsModule, ask), 424);
        assert_eq!(std::mem::offset_of!(MsModule, dnd_at), 432);
        assert_eq!(size_of::<MsAsk>(), 72);
        assert_eq!(std::mem::offset_of!(MsAsk, dx), 40);
        assert_eq!(std::mem::offset_of!(MsHost, key_rules), 1280);
        assert_eq!(std::mem::offset_of!(MsHost, key_answer), 1288);
        assert_eq!(std::mem::offset_of!(MsModule, key_ask), 416);
        assert_eq!(size_of::<MsKeyRule>(), 16);
        assert_eq!(std::mem::offset_of!(MsHost, glass_view), 1256);
        assert_eq!(std::mem::offset_of!(MsHost, handle_next), 1264);
        assert_eq!(std::mem::offset_of!(MsHost, now), 1272);
        assert_eq!(std::mem::offset_of!(MsModule, window_pinged), 408);
        assert_eq!(size_of::<MsWindow>(), 128);
        assert_eq!(std::mem::offset_of!(MsWindow, identifier), 104);
        assert_eq!(size_of::<MsStripNow>(), 52);
        assert_eq!(size_of::<MsNow>(), 184);
        assert_eq!(std::mem::offset_of!(MsNow, core_pid), 160);
        assert_eq!(std::mem::offset_of!(MsNow, apart), 164);
        assert_eq!(std::mem::offset_of!(MsNow, region), 64);
        assert_eq!(std::mem::offset_of!(MsNow, strip), 108);
        assert_eq!(std::mem::offset_of!(MsHost, dnd_active), 1248);
        assert_eq!(std::mem::offset_of!(MsHost, window_popups_dismiss), 1240);
        assert_eq!(std::mem::offset_of!(MsHost, window_min_size), 1232);
        assert_eq!(std::mem::offset_of!(MsHost, secure_input), 1216);
        assert_eq!(std::mem::offset_of!(MsHost, test_input), 1224);
        assert_eq!(std::mem::offset_of!(MsHost, window_capture_hide), 1208);
        assert_eq!(std::mem::offset_of!(MsHost, window_damage), 1184);
        assert_eq!(std::mem::offset_of!(MsHost, window_read), 1192);
        assert_eq!(std::mem::offset_of!(MsHost, window_scroll), 1200);
        assert_eq!(std::mem::offset_of!(MsHost, pointer_warp), 1176);
        assert_eq!(std::mem::offset_of!(MsHost, remote_input), 1160);
        assert_eq!(std::mem::offset_of!(MsHost, remote_input_now), 1168);
        assert_eq!(size_of::<MsRemoteInput>(), 32);
        assert_eq!(std::mem::offset_of!(MsRemoteInput, x), 16);
        assert_eq!(std::mem::offset_of!(MsHost, key_modes), 1120);
        assert_eq!(std::mem::offset_of!(MsHost, capture_clients), 1128);
        assert_eq!(std::mem::offset_of!(MsHost, capture_grant), 1136);
        assert_eq!(std::mem::offset_of!(MsHost, window_identifier), 1144);
        assert_eq!(std::mem::offset_of!(MsHost, set_keymap), 1152);
        assert_eq!(size_of::<MsKeymap>(), 64);
        assert_eq!(size_of::<MsKeyModes>(), 32);
        assert_eq!(std::mem::offset_of!(MsHost, node_edge_outline), 1096);
        assert_eq!(std::mem::offset_of!(MsHost, frame_request), 1104);
        assert_eq!(std::mem::offset_of!(MsHost, item_edge_outline), 1112);
        assert_eq!(size_of::<MsOutlinePiece>(), 32);
        assert_eq!(std::mem::offset_of!(MsHost, node_span), 1024);
        assert_eq!(std::mem::offset_of!(MsHost, item_rect_f), 1032);
        assert_eq!(std::mem::offset_of!(MsHost, node_rect_f), 1040);
        assert_eq!(std::mem::offset_of!(MsHost, node_shapes_f), 1048);
        assert_eq!(std::mem::offset_of!(MsHost, item_reveal_f), 1056);
        assert_eq!(std::mem::offset_of!(MsHost, node_picture_f), 1064);
        assert_eq!(std::mem::offset_of!(MsHost, activation_token_new), 1072);
        assert_eq!(std::mem::offset_of!(MsHost, window_sandbox), 1080);
        assert_eq!(std::mem::offset_of!(MsHost, proto_global_sandboxed), 1088);
        assert_eq!(size_of::<MsFRect>(), 16);
        assert_eq!(size_of::<MsFShape>(), 24);
        assert_eq!(size_of::<MsFReveal>(), 64);
        assert_eq!(size_of::<MsFOutline>(), 40);
        assert_eq!(size_of::<MsOutputInfo>(), 56);
        assert_eq!(std::mem::offset_of!(MsOutputInfo, rect), 24);
        assert_eq!(std::mem::offset_of!(MsOutputInfo, scale), 40);
        assert_eq!(std::mem::offset_of!(MsWindow, output), 76);
        assert_eq!(std::mem::offset_of!(MsHost, cursor_config), 1016);
        assert_eq!(std::mem::offset_of!(MsHost, node_fused_edges), 1008);
        assert_eq!(size_of::<MsFusedSpan>(), 16);
        assert_eq!(std::mem::offset_of!(MsHost, node_reveal_size), 1000);
        assert_eq!(std::mem::offset_of!(MsHost, paper_grain), 992);
        assert_eq!(std::mem::offset_of!(MsHost, gl_worker_context), 944);
        assert_eq!(std::mem::offset_of!(MsHost, gl_worker_bind), 952);
        assert_eq!(std::mem::offset_of!(MsHost, gl_worker_destroy), 960);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_async), 968);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_ready), 976);
        assert_eq!(std::mem::offset_of!(MsHost, cursor_named), 984);
        assert_eq!(std::mem::offset_of!(MsHost, window_ping), 936);
        assert_eq!(std::mem::offset_of!(MsHost, shadow_heights), 928);
        assert_eq!(std::mem::offset_of!(MsHost, lens_params), 896);
        assert_eq!(std::mem::offset_of!(MsHost, region_rects), 904);
        assert_eq!(std::mem::offset_of!(MsHost, item_glass_boxes), 912);
        assert_eq!(std::mem::offset_of!(MsHost, key_tap), 920);
        assert_eq!(size_of::<MsLensParams>(), 16);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_backdrop), 888);
        assert_eq!(std::mem::offset_of!(MsModule, canvas_compose), 344);
        assert_eq!(size_of::<MsCanvasBackdrop>(), 56);
        assert_eq!(std::mem::offset_of!(MsCanvasBackdrop, rect), 24);
        assert_eq!(std::mem::offset_of!(MsCanvasBackdrop, used_w), 40);
        assert_eq!(std::mem::offset_of!(MsCanvasBackdrop, changed), 48);
        assert_eq!(std::mem::offset_of!(MsHost, node_texture), 872);
        assert_eq!(std::mem::offset_of!(MsHost, clipboard_set), 880);
        assert_eq!(size_of::<MsTexture>(), 24);
        assert_eq!(std::mem::offset_of!(MsHost, wallpaper_set), 848);
        assert_eq!(std::mem::offset_of!(MsHost, pointer_node), 856);
        assert_eq!(std::mem::offset_of!(MsHost, cursor_hide), 864);
        assert_eq!(std::mem::offset_of!(MsHost, key_char), 840);
        assert_eq!(std::mem::offset_of!(MsHost, output_capture), 808);
        assert_eq!(std::mem::offset_of!(MsHost, record_size), 816);
        assert_eq!(std::mem::offset_of!(MsHost, record_start), 824);
        assert_eq!(std::mem::offset_of!(MsHost, record_stop), 832);
        assert_eq!(size_of::<MsModule>(), 504);
        assert_eq!(std::mem::offset_of!(MsModule, dnd_changed), 400);
        assert_eq!(std::mem::offset_of!(MsModule, window_activation), 368);
        assert_eq!(std::mem::offset_of!(MsModule, frame), 376);
        assert_eq!(std::mem::offset_of!(MsModule, key_gesture), 384);
        assert_eq!(std::mem::offset_of!(MsModule, window_content), 392);
        assert_eq!(std::mem::offset_of!(MsModule, outputs), 352);
        assert_eq!(std::mem::offset_of!(MsModule, window_icon), 360);
        assert_eq!(std::mem::offset_of!(MsModule, window_activation), 368);
        assert_eq!(std::mem::offset_of!(MsModule, dnd_end), 312);
        assert_eq!(std::mem::offset_of!(MsModule, output_captured), 320);
        assert_eq!(std::mem::offset_of!(MsModule, clipboard_owner), 328);
        assert_eq!(std::mem::offset_of!(MsModule, blur_texture), 336);
        assert_eq!(std::mem::offset_of!(MsHost, dnd_start), 792);
        assert_eq!(std::mem::offset_of!(MsHost, node_drop), 800);
        assert_eq!(size_of::<MsDndItem>(), 32);
        assert_eq!(std::mem::offset_of!(MsHost, key_repeat), 784);
        assert_eq!(std::mem::offset_of!(MsHost, node_view), 768);
        assert_eq!(std::mem::offset_of!(MsHost, node_bloom), 776);
        assert_eq!(std::mem::offset_of!(MsHost, icon_rgba), 760);
        assert_eq!(std::mem::offset_of!(MsHost, fd_watch), 744);
        assert_eq!(std::mem::offset_of!(MsHost, fd_unwatch), 752);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_size), 712);
        assert_eq!(std::mem::offset_of!(MsHost, canvas_damage), 720);
        assert_eq!(std::mem::offset_of!(MsHost, gl_proc), 728);
        assert_eq!(std::mem::offset_of!(MsHost, gl_make_current), 736);
        assert_eq!(size_of::<MsCanvasTarget>(), 48);
        assert_eq!(std::mem::offset_of!(MsCanvasTarget, wait_sync), 40);
        assert_eq!(std::mem::offset_of!(MsCanvasTarget, width), 16);
        assert_eq!(std::mem::offset_of!(MsCanvasTarget, ndamage), 24);
        assert_eq!(std::mem::offset_of!(MsCanvasTarget, damage), 32);
        assert_eq!(std::mem::offset_of!(MsHost, idle_inhibited), 696);
        assert_eq!(std::mem::offset_of!(MsHost, session_locked), 704);
        assert_eq!(std::mem::offset_of!(MsHost, shroud_set), 680);
        assert_eq!(std::mem::offset_of!(MsHost, item_shroud), 688);
        assert_eq!(std::mem::offset_of!(MsHost, output_gamma), 672);
        assert_eq!(std::mem::offset_of!(MsHost, node_attach), 664);
        assert_eq!(std::mem::offset_of!(MsHost, item_fx_opacity), 656);
        assert_eq!(std::mem::offset_of!(MsHost, node_pixels), 640);
        assert_eq!(std::mem::offset_of!(MsHost, strip_slot), 648);
        assert_eq!(std::mem::offset_of!(MsHost, camera_params), 624);
        assert_eq!(std::mem::offset_of!(MsHost, pointer_focus), 632);
        assert_eq!(size_of::<MsCameraParams>(), 24);
        assert_eq!(std::mem::offset_of!(MsModule, axis), 256);
        assert_eq!(std::mem::offset_of!(MsHost, window_open), 616);
        assert_eq!(std::mem::offset_of!(MsHost, key_hold_end), 608);
        assert_eq!(std::mem::offset_of!(MsHost, item_reveal_outline), 584);
        assert_eq!(std::mem::offset_of!(MsHost, idle_inhibit), 592);
        assert_eq!(size_of::<MsOutline>(), 40);
        assert_eq!(std::mem::offset_of!(MsOutline, join), 16);
        assert_eq!(std::mem::offset_of!(MsOutline, fillet), 32);
        assert_eq!(std::mem::offset_of!(MsHost, pid_uid), 544);
        assert_eq!(std::mem::offset_of!(MsHost, owner_set), 552);
        assert_eq!(std::mem::offset_of!(MsHost, owner_get), 560);
        assert_eq!(std::mem::offset_of!(MsHost, wayland_listen_fd), 568);
        assert_eq!(std::mem::offset_of!(MsHost, socket_listen_fd), 576);
        assert_eq!(std::mem::offset_of!(MsHost, overview_scrub), 536);
        assert_eq!(std::mem::offset_of!(MsHost, workspace_axis), 528);
        assert_eq!(std::mem::offset_of!(MsHost, item_reveal), 504);
        assert_eq!(std::mem::offset_of!(MsHost, node_picture), 512);
        assert_eq!(std::mem::offset_of!(MsHost, motion_takeover), 520);
        assert_eq!(size_of::<MsReveal>(), 64);
        assert_eq!(std::mem::offset_of!(MsReveal, content), 20);
        assert_eq!(std::mem::offset_of!(MsReveal, fill), 40);
        assert_eq!(std::mem::offset_of!(MsReveal, curve), 56);
        assert_eq!(std::mem::offset_of!(MsHost, pointer_grab_begin), 496);
        assert_eq!(std::mem::offset_of!(MsHost, input_popup_pin), 488);
        assert_eq!(std::mem::offset_of!(MsHost, socket_send_fd), 480);
        assert_eq!(size_of::<MsCapture>(), 24);
        assert_eq!(std::mem::offset_of!(MsHost, luminance_watch), 464);
        assert_eq!(std::mem::offset_of!(MsHost, capture_blank), 456);
        assert_eq!(std::mem::offset_of!(MsHost, input_config), 440);
        assert_eq!(size_of::<MsInputConfig>(), 64);
        assert_eq!(std::mem::offset_of!(MsHost, workspace_remove), 432);
        assert_eq!(std::mem::offset_of!(MsHost, process_pid), 416);
        assert_eq!(std::mem::offset_of!(MsHost, space_at), 408);
        assert_eq!(std::mem::offset_of!(MsHost, node_snapshot), 400);
        assert_eq!(std::mem::offset_of!(MsHost, pointer_grab_end), 392);
        assert_eq!(std::mem::offset_of!(MsHost, item_shape), 384);
        assert_eq!(size_of::<MsNode>(), 224);
        assert_eq!(std::mem::offset_of!(MsNode, order), 216);
        assert_eq!(std::mem::offset_of!(MsNode, catch_rects), 184);
        assert_eq!(std::mem::offset_of!(MsNode, shapes), 200);
        assert_eq!(size_of::<MsShape>(), 24);
        assert_eq!(size_of::<MsGesture>(), 48);
        assert_eq!(std::mem::offset_of!(MsHost, process_spawn), 336);
        assert_eq!(std::mem::offset_of!(MsHost, node_destroy), 376);
        assert_eq!(std::mem::offset_of!(MsNode, holes), 96);
        assert_eq!(std::mem::offset_of!(MsNode, icon), 160);
        assert_eq!(std::mem::offset_of!(MsModule, surface_commit), 128);
        assert_eq!(std::mem::offset_of!(MsModule, process_exit), 160);
        assert_eq!(size_of::<MsLightParams>(), 16);
        assert_eq!(std::mem::offset_of!(MsHost, light_params), 328);
        assert_eq!(size_of::<MsItem>(), 80);
        assert_eq!(size_of::<MsShadowParams>(), 16);
        assert_eq!(size_of::<MsRimParams>(), 56);
        assert_eq!(size_of::<MsBlurParams>(), 24);
        assert_eq!(size_of::<MsModule>(), 504);
        assert_eq!(std::mem::offset_of!(MsModule, window_activation), 368);
        assert_eq!(std::mem::offset_of!(MsModule, frame), 376);
        assert_eq!(std::mem::offset_of!(MsModule, dnd_over), 288);
        assert_eq!(std::mem::offset_of!(MsModule, dnd_end), 312);
        assert_eq!(std::mem::offset_of!(MsModule, key_up), 280);
        assert_eq!(std::mem::offset_of!(MsModule, fd_ready), 272);
        assert_eq!(std::mem::offset_of!(MsModule, canvas_paint), 264);
        assert_eq!(std::mem::offset_of!(MsModule, activity), 248);
        assert_eq!(std::mem::offset_of!(MsModule, resize_request), 240);
        assert_eq!(std::mem::offset_of!(MsModule, closing), 232);
        assert_eq!(std::mem::offset_of!(MsModule, decoration), 224);
        assert_eq!(std::mem::offset_of!(MsModule, luminance), 216);
        assert_eq!(std::mem::offset_of!(MsModule, capture_frame), 208);
        assert_eq!(std::mem::offset_of!(MsModule, move_request), 184);
        assert_eq!(std::mem::offset_of!(MsModule, grab_end), 200);
        assert_eq!(std::mem::offset_of!(MsModule, settled), 168);
        assert_eq!(std::mem::offset_of!(MsModule, camera), 176);
        // offsetof() in gcc, from the header.
        assert_eq!(std::mem::offset_of!(MsHost, client_pid), 288);
        assert_eq!(std::mem::offset_of!(MsHost, item_set), 296);
        assert_eq!(std::mem::offset_of!(MsHost, blur_params), 320);
        assert_eq!(std::mem::offset_of!(MsItem, rect), 8);
        assert_eq!(std::mem::offset_of!(MsItem, configure_w), 56);
        assert_eq!(std::mem::offset_of!(MsModule, command), 120);
        assert_eq!(std::mem::offset_of!(MsArg, f), 16);
        assert_eq!(std::mem::offset_of!(MsWindow, rect), 56);
    }
}
