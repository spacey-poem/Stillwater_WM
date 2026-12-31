//! The `#[repr(C)]` mirror of include/stillwater/swr.h (same order, same types), and helpers for
//! the strings and buffers that cross it. In C terms: this file is the header, seen from Rust.

#![allow(non_camel_case_types)]

use std::ffi::c_void;

pub type swr_cookie = u64;
pub type swr_obj = u32;
pub type swr_color = u32;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_str {
    pub ptr: *const u8,
    pub len: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_bytes {
    pub ptr: *const u8,
    pub len: usize,
}

#[repr(C)]
pub struct swr_buf {
    pub ptr: *mut u8,
    pub len: usize,
}

pub const SWR_OK: u32 = 0;
pub const SWR_ERR: u32 = 1;
pub const SWR_TRAP: u32 = 2;
pub const SWR_DEAD: u32 = 3;
pub const SWR_BAD_ARG: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_point {
    pub x: f32,
    pub y: f32,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_extent {
    pub w: f32,
    pub h: f32,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_rect {
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
}
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_radii {
    pub tl: f32,
    pub tr: f32,
    pub br: f32,
    pub bl: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_value {
    pub kind: u32,
    pub boolean: i32,
    pub integer: i64,
    pub number: f64,
    pub text: swr_str,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_window {
    pub id: u64,
    pub app_id: swr_str,
    pub title: swr_str,
    pub workspace: u64,
    pub output: u32,
    pub state: u32,
    pub geometry: swr_rect,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_workspace {
    pub id: u64,
    pub index: u32,
    pub output: u32,
    pub active: i32,
    pub windows: *const u64,
    pub n_windows: usize,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_output {
    pub id: u32,
    pub name: swr_str,
    pub primary: i32,
    pub geometry: swr_rect,
    pub scale: f32,
}

#[repr(C)]
pub struct swr_rule_match {
    pub app_id: swr_str,
    pub title: swr_str,
}

#[repr(C)]
pub struct swr_rule_effect {
    pub has: u32,
    pub workspace_index: u32,
    pub output_name: swr_str,
    pub floating: i32,
    pub size: swr_extent,
    pub maximized: i32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_palette {
    pub background: swr_color,
    pub surface: swr_color,
    pub surface_variant: swr_color,
    pub on_surface: swr_color,
    pub on_surface_variant: swr_color,
    pub primary: swr_color,
    pub on_primary: swr_color,
    pub accent: swr_color,
    pub outline: swr_color,
    pub error: swr_color,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_metrics {
    pub radius: f32,
    pub window_radius: f32,
    pub font_size: f32,
    pub scale: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_paint {
    pub color: swr_color,
    pub stroke_width: f32,
}

#[repr(C)]
pub struct swr_text_style {
    pub size: f32,
    pub weight: u32,
    pub color: swr_color,
    pub align: u32,
    pub has_max_width: i32,
    pub max_width: f32,
    pub max_lines: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_path_cmd {
    pub verb: u32,
    pub p: [swr_point; 3],
}

#[repr(C)]
pub struct swr_pointer_event {
    pub kind: u32,
    pub pos: swr_point,
    pub button: u32,
    pub dx: f32,
    pub dy: f32,
}

#[repr(C)]
pub struct swr_key_event {
    pub sym: u32,
    pub mods: u32,
    pub pressed: i32,
    pub text: swr_str,
}

#[repr(C)]
pub struct swr_control_value {
    pub kind: u32,
    pub toggled: i32,
    pub changed: f32,
    pub text: swr_str,
}

#[repr(C)]
pub struct swr_bar_cell {
    pub window: u64,
    pub app_id: swr_str,
    pub title: swr_str,
    pub focused: i32,
}
#[repr(C)]
pub struct swr_bar_group {
    pub workspace: u64,
    pub active: i32,
    pub cells: *const swr_bar_cell,
    pub n_cells: usize,
}
#[repr(C)]
pub struct swr_status_item {
    pub key: swr_str,
    pub icon: swr_str,
    pub label: swr_str,
    pub active: i32,
}
#[repr(C)]
pub struct swr_media {
    pub playing: i32,
    pub title: swr_str,
    pub artist: swr_str,
}
#[repr(C)]
pub struct swr_bar_state {
    pub width: f32,
    pub height: f32,
    pub scale: f32,
    pub edge: u32,
    pub groups: *const swr_bar_group,
    pub n_groups: usize,
    pub minimized: *const swr_bar_cell,
    pub n_minimized: usize,
    pub pins: *const swr_str,
    pub n_pins: usize,
    pub status: *const swr_status_item,
    pub n_status: usize,
    pub media: *const swr_media,
    pub clock: swr_str,
    pub overview: i32,
    pub fullscreen: i32,
    pub open_popout: swr_str,
}

#[repr(C)]
pub struct swr_face {
    pub icon: swr_buf,
    pub label: swr_buf,
    pub badge: swr_buf,
}

/// Opaque to C: what a callback writes its results into.
pub enum swr_out {
    Str(Option<String>),
    Value(Option<crate::bindings::types::Value>),
    Windows(Vec<crate::bindings::wm::Window>),
    Workspaces(Vec<crate::bindings::wm::Workspace>),
    Outputs(Vec<crate::bindings::wm::Output>),
    Bytes(Option<Vec<u8>>),
    Entries(Vec<crate::bindings::files::Entry>),
    Response(Option<crate::bindings::http::HttpResponse>),
    Tags(Vec<crate::bindings::media::Tags>),
    Scan(Vec<crate::bindings::media::Tags>, Option<crate::bindings::media::ScanBatch>),
    Items(Vec<crate::bindings::media::Item>),
    Status(Option<crate::bindings::media::PlayerStatus>),
    Resolve(Option<crate::bindings::web_resolver::ResolvedStream>),
    ResolveAuth(Option<crate::bindings::web_resolver::AuthResult>),
    ResolveMedia(Option<crate::bindings::web_resolver::ExtractedMedia>),
}

type Ctx = *mut c_void;

/// The host's callback table. Every entry may be NULL (`None`).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_host {
    pub struct_size: usize,

    pub log: Option<unsafe extern "C" fn(Ctx, u32, swr_str)>,
    pub timer_start: Option<unsafe extern "C" fn(Ctx, u32, i32) -> u32>,
    pub timer_cancel: Option<unsafe extern "C" fn(Ctx, u32)>,
    pub open_url: Option<unsafe extern "C" fn(Ctx, swr_str, *mut swr_out) -> i32>,

    pub settings_get: Option<unsafe extern "C" fn(Ctx, swr_str, *mut swr_out) -> i32>,
    pub settings_set: Option<unsafe extern "C" fn(Ctx, swr_str, *const swr_value, *mut swr_out) -> i32>,

    pub wm_windows: Option<unsafe extern "C" fn(Ctx, *mut swr_out)>,
    pub wm_workspaces: Option<unsafe extern "C" fn(Ctx, *mut swr_out)>,
    pub wm_outputs: Option<unsafe extern "C" fn(Ctx, *mut swr_out)>,
    pub wm_focused: Option<unsafe extern "C" fn(Ctx, *mut u64) -> i32>,
    pub wm_action: Option<unsafe extern "C" fn(Ctx, u32, u64, u64) -> u32>,
    pub wm_set_geometry: Option<unsafe extern "C" fn(Ctx, u64, swr_rect) -> u32>,
    pub wm_activate_workspace: Option<unsafe extern "C" fn(Ctx, u64) -> u32>,
    pub wm_set_overview: Option<unsafe extern "C" fn(Ctx, i32) -> u32>,
    pub wm_add_rule:
        Option<unsafe extern "C" fn(Ctx, *const swr_rule_match, *const swr_rule_effect, *mut u32) -> u32>,
    pub wm_remove_rule: Option<unsafe extern "C" fn(Ctx, u32)>,

    pub notify_send: Option<unsafe extern "C" fn(Ctx, swr_str, swr_str, swr_str) -> u32>,
    pub notify_withdraw: Option<unsafe extern "C" fn(Ctx, u32)>,
    pub notify_osd: Option<unsafe extern "C" fn(Ctx, swr_str, swr_str, i32, f32)>,
    pub launch_app: Option<unsafe extern "C" fn(Ctx, swr_str, *mut swr_out) -> i32>,

    pub theme_palette: Option<unsafe extern "C" fn(Ctx, *mut swr_palette)>,
    pub theme_metrics: Option<unsafe extern "C" fn(Ctx, *mut swr_metrics)>,
    pub theme_dark: Option<unsafe extern "C" fn(Ctx) -> i32>,

    pub surface_extent: Option<unsafe extern "C" fn(Ctx, swr_cookie) -> swr_extent>,
    pub surface_invalidate: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,
    pub surface_request_frame: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,
    pub surface_close: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,

    pub canvas_extent: Option<unsafe extern "C" fn(Ctx, swr_cookie) -> swr_extent>,
    pub canvas_save: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,
    pub canvas_restore: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,
    pub canvas_translate: Option<unsafe extern "C" fn(Ctx, swr_cookie, f32, f32)>,
    pub canvas_scale: Option<unsafe extern "C" fn(Ctx, swr_cookie, f32, f32)>,
    pub canvas_clip: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_rect, swr_radii)>,
    pub canvas_opacity: Option<unsafe extern "C" fn(Ctx, swr_cookie, f32)>,
    pub canvas_clear: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_color)>,
    pub canvas_rect: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_rect, swr_radii, swr_paint)>,
    pub canvas_oval: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_rect, swr_paint)>,
    pub canvas_line: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_point, swr_point, swr_paint)>,
    pub canvas_path: Option<unsafe extern "C" fn(Ctx, swr_cookie, *const swr_path_cmd, usize, swr_paint)>,
    pub canvas_text: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_point, *const swr_text_style)>,
    pub canvas_icon: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, i32, swr_color)>,
    pub canvas_image: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_cookie, swr_rect, swr_radii)>,
    pub canvas_shadow: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_rect, swr_radii, f32)>,
    pub canvas_glass: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_rect, swr_radii)>,
    pub measure_text: Option<unsafe extern "C" fn(Ctx, swr_str, *const swr_text_style) -> swr_extent>,
    pub image_from_rgba: Option<unsafe extern "C" fn(Ctx, u32, u32, swr_bytes, *mut swr_out) -> swr_cookie>,
    pub image_decode:
        Option<unsafe extern "C" fn(Ctx, swr_bytes, *mut u32, *mut u32, *mut swr_out) -> swr_cookie>,
    pub image_drop: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,

    pub control_button: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str, u32)>,
    pub control_icon_button: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str)>,
    pub control_toggle: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, i32)>,
    pub control_slider: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, f32, f32, f32)>,
    pub control_text_field: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str)>,
    pub control_list_row:
        Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str, swr_str)>,

    pub refresh_face: Option<unsafe extern "C" fn(Ctx, swr_str)>,

    // Appended after API 1's first table (struct_size tells them apart).
    pub control_text_area: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str)>,
    pub surface_begin_move: Option<unsafe extern "C" fn(Ctx, swr_cookie)>,
    pub app_open_window: Option<unsafe extern "C" fn(Ctx, swr_str, *mut swr_out) -> i32>,
    pub app_quit: Option<unsafe extern "C" fn(Ctx)>,
    pub control_focus: Option<unsafe extern "C" fn(Ctx, swr_str, i32, u32, u32)>,
    pub files: Option<unsafe extern "C" fn(Ctx, *const swr_files_call, *mut swr_out, *mut swr_out) -> i32>,
    pub http: Option<unsafe extern "C" fn(Ctx, *const swr_http_call, *mut swr_out, *mut swr_out) -> i32>,
    pub frame: Option<unsafe extern "C" fn(Ctx, *const swr_frame_call, *mut swr_out) -> i32>,
    pub media: Option<unsafe extern "C" fn(Ctx, *const swr_media_call, *mut swr_out, *mut swr_out) -> i32>,
    pub control_nav_row: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str, i32)>,
    pub draw_ex: Option<unsafe extern "C" fn(Ctx, *const swr_draw_call, *mut swr_out, *mut swr_out) -> i32>,
    pub clipboard: Option<unsafe extern "C" fn(Ctx, u32, swr_bytes, *mut swr_out, *mut swr_out) -> i32>,
    pub control_chip: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str, i32)>,
    pub control_segmented:
        Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, *const swr_segment, usize, swr_str)>,
    pub control_search_field: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str)>,
    pub control_play_button: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, i32, i32)>,
    pub control_scroll_bar:
        Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, f32, f32, f32, i32)>,
    pub control_menu_card: Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect)>,
    pub control_menu_row:
        Option<unsafe extern "C" fn(Ctx, swr_cookie, swr_str, swr_rect, swr_str, swr_str, swr_str, i32, i32)>,
    pub video: Option<unsafe extern "C" fn(Ctx, *const swr_video_call, *mut swr_out) -> i32>,
    pub web_resolver: Option<unsafe extern "C" fn(Ctx, *const swr_resolve_call, *mut swr_out, *mut swr_out) -> i32>,
    pub control_ex: Option<unsafe extern "C" fn(Ctx, *const swr_control_call) -> i32>,
    pub stacks: Option<unsafe extern "C" fn(Ctx, u32, swr_bytes, *mut swr_out) -> i32>,
    pub locale: Option<unsafe extern "C" fn(Ctx, *mut swr_out)>,
    pub is_rtl: Option<unsafe extern "C" fn(Ctx) -> i32>,
    pub files_host: Option<
        unsafe extern "C" fn(Ctx, u32, *const swr_str, usize, u32, *mut swr_out, *mut swr_out) -> i32,
    >,
    pub bar_layout: Option<unsafe extern "C" fn(Ctx, swr_cookie, u32, swr_bytes, *mut swr_out) -> i32>,
    pub bar_widget_publish: Option<unsafe extern "C" fn(Ctx, swr_str, swr_bytes)>,
    pub feeds: Option<unsafe extern "C" fn(Ctx, u32, swr_bytes, *mut swr_out) -> i32>,
    pub system: Option<unsafe extern "C" fn(Ctx, u32, swr_bytes, *mut swr_out) -> i32>,
    pub storage_key: Option<unsafe extern "C" fn(Ctx, *mut u8) -> i32>,
    pub bar_settings: Option<unsafe extern "C" fn(Ctx, u32, u32, *mut swr_out) -> i32>,
    pub lexicon: Option<unsafe extern "C" fn(Ctx, u32, swr_bytes, *mut swr_out) -> i32>,
    pub sockets: Option<unsafe extern "C" fn(Ctx, u32, u32, u32, swr_bytes, *mut swr_out) -> i64>,
    pub montage: Option<unsafe extern "C" fn(Ctx, u32, u32, f64, f64, swr_bytes, *mut swr_out) -> i64>,
    pub archive_host: Option<
        unsafe extern "C" fn(Ctx, u32, u32, u64, u32, i32, swr_str, swr_bytes, *mut swr_out, *mut swr_out) -> i32,
    >,
    pub player: Option<unsafe extern "C" fn(Ctx, u32, f64, swr_str, *mut swr_out) -> i64>,
    pub ears: Option<unsafe extern "C" fn(Ctx, f32, f32, *mut swr_out) -> i32>,
}

/// swr_spatial_place.
#[repr(C)]
pub struct swr_spatial_place {
    pub left: f32,
    pub right: f32,
    pub top: f32,
    pub bottom: f32,
    pub away: f32,
    pub aspect: f32,
    pub minimized: u32,
}

pub const PLAYER_STATUS: u32 = 0;
pub const PLAYER_STREAM: u32 = 1;
pub const PLAYER_FRAME: u32 = 2;
pub const PLAYER_ART: u32 = 3;
pub const PLAYER_PREVIEW: u32 = 4;
pub const PLAYER_PAUSED: u32 = 5;
pub const PLAYER_SEEK: u32 = 6;
pub const PLAYER_STEP: u32 = 7;
pub const PLAYER_VOLUME: u32 = 8;
pub const PLAYER_SPEED: u32 = 9;
pub const PLAYER_FULLSCREEN: u32 = 10;
pub const PLAYER_FILL: u32 = 11;
pub const PLAYER_PREVIOUS: u32 = 12;
pub const PLAYER_NEXT: u32 = 13;
pub const PLAYER_ACTION: u32 = 14;
pub const PLAYER_SUBTITLE: u32 = 15;
pub const PLAYER_CLOSE: u32 = 16;
pub const PLAYER_POINTER: u32 = 17;

pub const AH_HANDLE_STAT: u32 = 0;
pub const AH_HANDLE_READ: u32 = 1;
pub const AH_EXTRACT_MKDIR: u32 = 2;
pub const AH_EXTRACT_WRITE: u32 = 3;
pub const AH_EXTRACT_PROGRESS: u32 = 4;
pub const AH_TOAST: u32 = 5;
pub const AH_DIR_LIST: u32 = 6;
pub const AH_DIR_READ: u32 = 7;

#[repr(C)]
pub struct swr_archive_meta {
    pub format: swr_str,
    pub method: swr_str,
    pub one_folder: swr_str,
    pub file_count: u64,
    pub folder_count: u64,
    pub unpacked_bytes: u64,
    pub encrypted: i32,
    pub has_unsafe_paths: i32,
}

#[repr(C)]
pub struct swr_archive_entry {
    pub name: swr_str,
    pub path: swr_str,
    pub is_dir: i32,
    pub is_hidden: i32,
    pub encrypted: i32,
    pub size_bytes: u64,
    pub packed_bytes: u64,
    pub mtime_sec: i64,
}

#[repr(C)]
pub struct swr_archive_job_result {
    pub ok: i32,
    pub created: *const swr_str,
    pub n_created: usize,
    pub skipped: *const swr_str,
    pub n_skipped: usize,
    pub message: swr_str,
}

#[repr(C)]
pub struct swr_inspector_stat {
    pub label: swr_str,
    pub value: swr_str,
}

#[repr(C)]
pub struct swr_inspector_row {
    pub label: swr_str,
    pub value: swr_str,
    pub tone: swr_str,
}

#[repr(C)]
pub struct swr_inspector_action {
    pub id: swr_str,
    pub label: swr_str,
    pub icon: swr_str,
    pub primary: i32,
}

#[repr(C)]
pub struct swr_inspector_card {
    pub title: swr_str,
    pub icon: swr_str,
    pub tone: swr_str,
    pub body: swr_str,
    pub rows: *const swr_inspector_row,
    pub n_rows: usize,
    pub actions: *const swr_inspector_action,
    pub n_actions: usize,
}

#[repr(C)]
pub struct swr_inspector_doc {
    pub format: swr_str,
    pub subtitle: swr_str,
    pub stats: *const swr_inspector_stat,
    pub n_stats: usize,
    pub cards: *const swr_inspector_card,
    pub n_cards: usize,
    pub actions: *const swr_inspector_action,
    pub n_actions: usize,
}

pub const MONTAGE_OPEN: u32 = 0;
pub const MONTAGE_ABOUT: u32 = 1;
pub const MONTAGE_CLOSE: u32 = 2;
pub const MONTAGE_STILL: u32 = 3;
pub const MONTAGE_TAKE_STILL: u32 = 4;
pub const MONTAGE_PEAKS: u32 = 5;
pub const MONTAGE_TAKE_PEAKS: u32 = 6;
pub const MONTAGE_FORGET: u32 = 7;
pub const MONTAGE_SHOW: u32 = 8;
pub const MONTAGE_SHOW_SOURCE: u32 = 9;
pub const MONTAGE_RANGE: u32 = 10;
pub const MONTAGE_HIDE: u32 = 11;
pub const MONTAGE_PLAY: u32 = 12;
pub const MONTAGE_SEEK: u32 = 13;
pub const MONTAGE_MUTE: u32 = 14;
pub const MONTAGE_STATUS: u32 = 15;
pub const MONTAGE_FRAME: u32 = 16;
pub const MONTAGE_LISTEN: u32 = 17;
pub const MONTAGE_UNLISTEN: u32 = 18;
pub const MONTAGE_SAVE: u32 = 19;
pub const MONTAGE_SAVING: u32 = 20;
pub const MONTAGE_CANCEL_SAVE: u32 = 21;

pub const SOCKET_ADDRESS: u32 = 0;
pub const SOCKET_ASK: u32 = 1;
pub const SOCKET_CONNECT: u32 = 2;
pub const SOCKET_STATUS: u32 = 3;
pub const SOCKET_READ: u32 = 4;
pub const SOCKET_WRITE: u32 = 5;
pub const SOCKET_CLOSE: u32 = 6;

pub const LEXICON_CONTAINS: u32 = 0;
pub const LEXICON_PROBABILITY: u32 = 1;
pub const LEXICON_NEAREST: u32 = 2;
pub const LEXICON_STANDARD: u32 = 3;

pub const BAR_SETTINGS_GET: u32 = 0;
pub const BAR_SETTINGS_THICKNESS: u32 = 1;
pub const BAR_SETTINGS_FLOATS: u32 = 2;
pub const BAR_SETTINGS_SHRINKS: u32 = 3;

pub const SYSTEM_READ: u32 = 0;
pub const SYSTEM_COVER: u32 = 1;
pub const SYSTEM_ACT: u32 = 2;

pub const FEEDS_PUBLISH: u32 = 0;
pub const FEEDS_READ: u32 = 1;

pub const BAR_LAYOUT_PAINTING: u32 = 3;
pub const BAR_LAYOUT_DRAWS: u32 = 4;
pub const BAR_LAYOUT_LOOKS: u32 = 5;
pub const BAR_LAYOUT_DRAW: u32 = 6;
pub const BAR_LAYOUT_FLIGHT: u32 = 7;
pub const BAR_LAYOUT_FLIGHT_WINDOW: u32 = 8;
pub const BAR_LAYOUT_FLIGHT_ICON: u32 = 9;
pub const BAR_LAYOUT_FLIGHT_GLASS: u32 = 11;
pub const BAR_LAYOUT_WORKSPACES: u32 = 10;
pub const BAR_LAYOUT_MENUS: u32 = 12;
pub const BAR_LAYOUT_FIT: u32 = 13;
pub const BAR_LAYOUT_TRAY: u32 = 14;
pub const BAR_LAYOUT_LOOK: u32 = 15;
pub const BAR_LAYOUT_SLOTS: u32 = 0;
pub const BAR_LAYOUT_PLACE: u32 = 1;
pub const BAR_LAYOUT_SCROLL: u32 = 2;

pub const FH_WAKE: u32 = 0;
pub const FH_NAVIGATE: u32 = 1;
pub const FH_READ_ASSET: u32 = 2;
pub const FH_OAUTH_LISTEN: u32 = 3;
pub const FH_OAUTH_POLL: u32 = 4;
pub const FH_OAUTH_CANCEL: u32 = 5;
pub const FH_MOUNT_BASE: u32 = 6;
pub const FH_FUSE_MOUNTS: u32 = 7;
pub const FH_FUSE_UNMOUNT: u32 = 8;
pub const FH_MOUNT_HELPER_START: u32 = 9;
pub const FH_MOUNT_HELPER_FORGET: u32 = 10;
pub const FH_MOUNT_HELPER_STATUS: u32 = 11;
pub const FH_READ_MOUNTED_FILE: u32 = 12;

#[repr(C)]
pub struct swr_files_place {
    pub id: swr_str,
    pub section: swr_str,
    pub name: swr_str,
    pub icon: swr_str,
    pub path: swr_str,
    pub subtitle: swr_str,
    pub ejectable: i32,
    pub removable: i32,
    pub busy: i32,
}

#[repr(C)]
pub struct swr_files_named_root {
    pub path: swr_str,
    pub name: swr_str,
    pub icon: swr_str,
}

#[repr(C)]
pub struct swr_files_crumb {
    pub name: swr_str,
    pub path: swr_str,
}

#[repr(C)]
pub struct swr_files_item {
    pub name: swr_str,
    pub display_name: swr_str,
    pub path: swr_str,
    pub icon: swr_str,
    pub is_dir: i32,
    pub is_link: i32,
    pub is_hidden: i32,
    pub kind: swr_str,
    pub mime: swr_str,
    pub size: swr_str,
    pub size_bytes: i64,
    pub modified: swr_str,
    pub mtime_sec: i64,
    pub permissions: swr_str,
    pub source: swr_str,
    pub source_icon: swr_str,
}

#[repr(C)]
pub struct swr_files_menu_item {
    pub id: swr_str,
    pub label: swr_str,
    pub icon: swr_str,
    pub shortcut: swr_str,
    pub destructive: i32,
    pub separator: i32,
    pub checked: i32,
}

#[repr(C)]
pub struct swr_files_panel_extra {
    pub section: swr_str,
    pub action_id: swr_str,
    pub label: swr_str,
    pub icon: swr_str,
}

#[repr(C)]
pub struct swr_files_settings_page {
    pub id: swr_str,
    pub title: swr_str,
    pub icon: swr_str,
}

/// Content controls (swr.h swr_control_op): one call, the fields each op reads listed there.
pub const CONTROL_ART: u32 = 0;
pub const CONTROL_MEDIA_TILE: u32 = 1;
pub const CONTROL_TILE_HEIGHT: u32 = 2;
pub const CONTROL_SHELF_HEADER: u32 = 3;
pub const CONTROL_HERO: u32 = 4;
pub const CONTROL_BACKDROP: u32 = 5;
pub const CONTROL_RATING: u32 = 6;
pub const CONTROL_PROGRESS: u32 = 7;
pub const CONTROL_MEDIA_ROW: u32 = 8;
pub const CONTROL_ROW_HEIGHT: u32 = 9;
pub const CONTROL_DISCLOSURE: u32 = 10;
pub const CONTROL_PAGE_STATE: u32 = 11;
pub const CONTROL_SKELETON: u32 = 12;
pub const CONTROL_CARD: u32 = 13;
pub const CONTROL_ICON_BUTTON: u32 = 14;
pub const CONTROL_EASE: u32 = 15;
pub const CONTROL_CHIP_WIDTH: u32 = 16;
pub const CONTROL_SEGMENTED_WIDTH: u32 = 17;
pub const CONTROL_SEEK_SLIDER: u32 = 18;
pub const CONTROL_TOAST: u32 = 19;
pub const CONTROL_DRAG_TEXT: u32 = 20;
pub const CONTROL_DROP_TEXT: u32 = 21;
pub const CONTROL_REGION: u32 = 22;
pub const CONTROL_GROUP: u32 = 23;
pub const CONTROL_GROUP_END: u32 = 24;
pub const CONTROL_NAME: u32 = 25;
pub const CONTROL_TEXT_INPUT: u32 = 26;

#[repr(C)]
pub struct swr_control_item {
    pub value: swr_str,
    pub label: swr_str,
    pub icon: swr_str,
    pub flag: i32,
}

#[repr(C)]
pub struct swr_control_call {
    pub op: u32,
    pub canvas: swr_cookie,
    pub image: swr_cookie,
    pub id: swr_str,
    pub r: swr_rect,
    pub title: swr_str,
    pub subtitle: swr_str,
    pub body: swr_str,
    pub extra: swr_str,
    pub icon: swr_str,
    pub a: f32,
    pub b: f32,
    pub c: f32,
    pub flags: u32,
    pub items: *const swr_control_item,
    pub n_items: usize,
    pub value_out: *mut f32,
}

pub const RESOLVE_START: u32 = 0;
pub const RESOLVE_TAKE: u32 = 1;
pub const RESOLVE_CANCEL: u32 = 2;
pub const RESOLVE_SIGN_IN: u32 = 3;
pub const RESOLVE_TAKE_AUTH: u32 = 4;
pub const RESOLVE_EXTRACT_MEDIA: u32 = 5;
pub const RESOLVE_TAKE_MEDIA: u32 = 6;

#[repr(C)]
pub struct swr_resolve_call {
    pub op: u32,
    pub id: u32,
    pub timeout_ms: u32,
    pub url: swr_str,
    pub extra: swr_str,
    pub flags: u32,
    pub max_height: u32,
}

#[repr(C)]
pub struct swr_resolve_result {
    pub url: swr_str,
    pub cookies: swr_str,
    pub thumbnails: swr_str,
    pub headers: *const swr_str,
    pub n_headers: usize,
}

#[repr(C)]
pub struct swr_resolve_auth {
    pub url: swr_str,
    pub cookies: swr_str,
    pub cookie_header: swr_str,
    pub headers: *const swr_str,
    pub n_headers: usize,
}

#[repr(C)]
pub struct swr_resolve_subtitle {
    pub lang: swr_str,
    pub name: swr_str,
    pub url: swr_str,
    pub is_auto: i32,
}

#[repr(C)]
pub struct swr_resolve_storyboard {
    pub url: swr_str,
    pub width: u32,
    pub height: u32,
    pub cols: u32,
    pub rows: u32,
    pub frames: u32,
    pub interval_seconds: f32,
}

#[repr(C)]
pub struct swr_resolve_media {
    pub url: swr_str,
    pub audio_url: swr_str,
    pub headers: *const swr_str,
    pub n_headers: usize,
    pub expires_at: i64,
    pub duration_seconds: u32,
    pub codec: swr_str,
    pub bitrate_kbps: u32,
    pub subtitles: *const swr_resolve_subtitle,
    pub n_subtitles: usize,
    pub storyboards: *const swr_resolve_storyboard,
    pub n_storyboards: usize,
}

pub const VIDEO_PLAY: u32 = 0;
pub const VIDEO_SET_INFO: u32 = 1;
pub const VIDEO_SET_PAUSED: u32 = 2;
pub const VIDEO_SEEK: u32 = 3;
pub const VIDEO_SET_VOLUME: u32 = 4;
pub const VIDEO_SET_FULLSCREEN: u32 = 5;
pub const VIDEO_CLOSE: u32 = 6;
pub const VIDEO_STATUS: u32 = 7;

#[repr(C)]
pub struct swr_video_kv {
    pub key: swr_str,
    pub value: swr_str,
}

#[repr(C)]
pub struct swr_video_action {
    pub id: swr_str,
    pub icon: swr_str,
    pub label: swr_str,
    pub checked: i32,
}

#[repr(C)]
pub struct swr_video_subtitle {
    pub url: swr_str,
    pub name: swr_str,
    pub lang: swr_str,
    pub data: swr_bytes,
}

#[repr(C)]
#[derive(Default)]
pub struct swr_video_status {
    pub open: i32,
    pub paused: i32,
    pub fullscreen: i32,
    pub position_seconds: f64,
    pub duration_seconds: f64,
    pub volume: f32,
}

#[repr(C)]
pub struct swr_video_call {
    pub op: u32,
    pub max_bitrate: u32,
    pub url: swr_str,
    pub audio_url: swr_str,
    pub title: swr_str,
    pub subtitle: swr_str,
    pub art_url: swr_str,
    pub user_agent: swr_str,
    pub cookies: swr_str,
    pub storyboard_url: swr_str,
    pub start_seconds: f64,
    pub seek_seconds: f64,
    pub volume: f32,
    pub flag: i32,
    pub headers: *const swr_video_kv,
    pub n_headers: usize,
    pub actions: *const swr_video_action,
    pub n_actions: usize,
    pub subtitles: *const swr_video_subtitle,
    pub n_subtitles: usize,
    pub status_out: *mut swr_video_status,
}

#[repr(C)]
pub struct swr_segment {
    pub value: swr_str,
    pub label: swr_str,
    pub icon: swr_str,
}

/// media (SWR_PERM_MEDIA, sdk/wit/media.wit): one call, its op an swr_media_op.
#[repr(C)]
pub struct swr_media_item {
    pub folder: swr_str,
    pub path: swr_str,
    pub title: swr_str,
    pub artist: swr_str,
    pub album: swr_str,
    pub duration_ms: u32,
}
#[repr(C)]
pub struct swr_media_kv {
    pub key: swr_str,
    pub value: swr_str,
}
#[repr(C)]
pub struct swr_media_stream_item {
    pub url: swr_str,
    pub cookies: swr_str,
    pub art_url: swr_str,
    pub title: swr_str,
    pub artist: swr_str,
    pub album: swr_str,
    pub headers: *const swr_media_kv,
    pub n_headers: usize,
    pub duration_ms: u32,
}
#[repr(C)]
pub struct swr_media_call {
    pub op: u32,
    pub id: u32,
    pub index: u32,
    pub count: u32,
    pub flag: i32,
    pub real: f64,
    pub number: u64,
    pub folder: swr_str,
    pub path: swr_str,
    pub items: *const swr_media_item,
    pub n_items: usize,
    pub known_paths: *const swr_str,
    pub known_mtimes: *const i64,
    pub n_known: usize,
    pub stream_items: *const swr_media_stream_item,
    pub n_stream_items: usize,
}
#[repr(C)]
pub struct swr_media_tags {
    pub path: swr_str,
    pub title: swr_str,
    pub artist: swr_str,
    pub album: swr_str,
    pub album_artist: swr_str,
    pub genre: swr_str,
    pub composer: swr_str,
    pub codec: swr_str,
    pub year: u32,
    pub track: u32,
    pub disc: u32,
    pub duration_ms: u32,
    pub bitrate: u32,
    pub sample_rate: u32,
    pub size: u64,
    pub modified: i64,
    pub has_cover: i32,
}
#[repr(C)]
pub struct swr_media_scan {
    pub removed: *const swr_str,
    pub n_removed: usize,
    pub seen: u32,
    pub done: i32,
}
#[repr(C)]
pub struct swr_media_status {
    pub state: u32,
    pub current: i32,
    pub position_ms: u64,
    pub duration_ms: u64,
    pub volume: f32,
    pub muted: i32,
    pub shuffle: i32,
    pub repeat: u32,
    pub queue_serial: u32,
    pub error: swr_str,
}
pub const MEDIA_SCAN: u32 = 0;
pub const MEDIA_SCAN_TAKE: u32 = 1;
pub const MEDIA_SCAN_CANCEL: u32 = 2;
pub const MEDIA_PROBE: u32 = 3;
pub const MEDIA_COVER: u32 = 4;
pub const MEDIA_COVER_TAKE: u32 = 5;
pub const MEDIA_SET_QUEUE: u32 = 6;
pub const MEDIA_INSERT: u32 = 7;
pub const MEDIA_REMOVE: u32 = 8;
pub const MEDIA_MOVE: u32 = 9;
pub const MEDIA_QUEUE: u32 = 10;
pub const MEDIA_PLAY: u32 = 11;
pub const MEDIA_PAUSE: u32 = 12;
pub const MEDIA_TOGGLE: u32 = 13;
pub const MEDIA_STOP: u32 = 14;
pub const MEDIA_NEXT: u32 = 15;
pub const MEDIA_PREVIOUS: u32 = 16;
pub const MEDIA_JUMP: u32 = 17;
pub const MEDIA_SEEK: u32 = 18;
pub const MEDIA_VOLUME: u32 = 19;
pub const MEDIA_MUTE: u32 = 20;
pub const MEDIA_SHUFFLE: u32 = 21;
pub const MEDIA_REPEAT: u32 = 22;
pub const MEDIA_STATUS: u32 = 23;
pub const MEDIA_UPCOMING: u32 = 24;
pub const MEDIA_SET_STREAM_QUEUE: u32 = 25;
pub const MEDIA_INSERT_STREAM: u32 = 26;
pub const MEDIA_UPDATE_STREAM: u32 = 27;

/// frame (an app window's frame, sdk/wit/frame.wit): one call, its op an swr_frame_op.
#[repr(C)]
pub struct swr_frame_call {
    pub op: u32,
    pub surface: swr_cookie,
    pub text: swr_str,
    pub area: *mut swr_rect,
}
pub const FRAME_AREA: u32 = 0;
pub const FRAME_PAGE: u32 = 1;
pub const FRAME_SET_PAGE: u32 = 2;
pub const FRAME_SET_TITLE: u32 = 3;
pub const FRAME_SET_CURSOR: u32 = 4;

/// http (SWR_PERM_NET): one call, its op an swr_http_op. `headers` holds 2 * n_headers strings
/// (name, value, name, value...).
#[repr(C)]
pub struct swr_http_call {
    pub op: u32,
    pub id: u32,
    pub method: swr_str,
    pub url: swr_str,
    pub headers: *const swr_str,
    pub n_headers: usize,
    pub body: swr_bytes,
    pub timeout_ms: u32,
    pub cache_ttl_s: u32,
}
pub const HTTP_ALLOWED: u32 = 0;
pub const HTTP_SEND: u32 = 1;
pub const HTTP_TAKE: u32 = 2;
pub const HTTP_CANCEL: u32 = 3;
pub const HTTP_CACHE_BYTES: u32 = 4;
pub const HTTP_CLEAR_CACHE: u32 = 5;

/// A finished request's answer (swr_out_response).
#[repr(C)]
pub struct swr_http_response {
    pub status: u32,
    pub url: swr_str,
    pub headers: *const swr_str,
    pub n_headers: usize,
    pub body: swr_bytes,
}

/// files (SWR_PERM_FILES): one call, its op an swr_files_op.
#[repr(C)]
pub struct swr_files_call {
    pub op: u32,
    pub id: swr_str,
    pub path: swr_str,
    pub path2: swr_str,
    pub offset: u64,
    pub len: u32,
    pub truncate: i32,
    pub data: swr_bytes,
}
pub const FILES_GRANTED: u32 = 0;
pub const FILES_NAME: u32 = 1;
pub const FILES_REQUEST: u32 = 2;
pub const FILES_LIST: u32 = 3;
pub const FILES_STAT: u32 = 4;
pub const FILES_READ: u32 = 5;
pub const FILES_WRITE: u32 = 6;
pub const FILES_REMOVE: u32 = 7;
pub const FILES_MKDIR: u32 = 8;
pub const FILES_RENAME: u32 = 9;
pub const FILES_PICK: u32 = 10;
pub const FILES_KEEP: u32 = 11;
pub const FILES_RECALL: u32 = 12;
pub const FILES_FORGET: u32 = 13;

// ---- the extended draw API (swr_draw_call) ----
pub const DRAW_ROTATE: u32 = 0;
pub const DRAW_CLIP_PATH: u32 = 1;
pub const DRAW_LAYER: u32 = 2;
pub const DRAW_PATH: u32 = 3;
pub const DRAW_IMAGE: u32 = 4;
pub const DRAW_RUN: u32 = 5;
pub const DRAW_FONT_METRICS: u32 = 6;
pub const DRAW_MEASURE_RUN: u32 = 7;
pub const DRAW_HAS_FONT: u32 = 8;
pub const DRAW_RASTER_NEW: u32 = 9;
pub const DRAW_RASTER_DROP: u32 = 10;
pub const DRAW_RASTER_SNAPSHOT: u32 = 11;
pub const DRAW_IMAGE_PIXELS: u32 = 12;
pub const DRAW_IMAGE_ENCODE: u32 = 13;
pub const DRAW_TIP: u32 = 14;
pub const DRAW_IMAGE_DECODE_LATER: u32 = 15;
pub const DRAW_IMAGE_TAKE: u32 = 16;
pub const DRAW_SCROLL_BOX_BEGIN: u32 = 17;
pub const DRAW_SCROLL_BOX_END: u32 = 18;
pub const DRAW_MESH: u32 = 19;

pub const CLIP_READ: u32 = 0;
pub const CLIP_WRITE_TEXT: u32 = 1;
pub const CLIP_WRITE_IMAGE: u32 = 2;

pub const STACK_PUBLISH: u32 = 0;
pub const STACK_WITHDRAW: u32 = 1;
pub const STACK_ANSWER: u32 = 2;
pub const STACK_PUBLISH_LIBRARY: u32 = 3;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct swr_stop {
    pub offset: f32,
    pub color: swr_color,
}
#[repr(C)]
pub struct swr_pen {
    pub kind: u32,
    pub color: swr_color,
    pub a: swr_point,
    pub b: swr_point,
    pub radius: f32,
    pub stops: *const swr_stop,
    pub n_stops: usize,
    pub stroke_width: f32,
    pub cap: u32,
    pub join: u32,
    pub dash: *const f32,
    pub n_dash: usize,
    pub dash_offset: f32,
    pub blend: u32,
    pub antialias: i32,
}
#[repr(C)]
pub struct swr_effect {
    pub kind: u32,
    pub a: f32,
    pub b: f32,
    pub c: f32,
    pub color: swr_color,
    pub matrix: *const f32,
}
#[repr(C)]
pub struct swr_font {
    pub family: swr_str,
    pub size: f32,
    pub weight: u32,
    pub width: u32,
    pub italic: i32,
}
#[repr(C)]
#[derive(Clone, Copy)]
pub struct swr_vertex {
    pub x: f32,
    pub y: f32,
    pub u: f32,
    pub v: f32,
    pub color: swr_color,
}
#[repr(C)]
pub struct swr_draw_call {
    pub op: u32,
    pub canvas: swr_cookie,
    pub image: swr_cookie,
    pub cmds: *const swr_path_cmd,
    pub n_cmds: usize,
    pub r1: swr_rect,
    pub r2: swr_rect,
    pub has_r1: i32,
    pub a: f32,
    pub mode: u32,
    pub w: u32,
    pub h: u32,
    pub pen: *const swr_pen,
    pub effects: *const swr_effect,
    pub n_effects: usize,
    pub font: *const swr_font,
    pub text: swr_str,
    pub cookie_out: *mut swr_cookie,
    pub w_out: *mut u32,
    pub h_out: *mut u32,
    pub metrics_out: *mut f32,
    pub data: swr_bytes,
    pub vertices: *const swr_vertex,
    pub n_vertices: usize,
    pub indices: *const u16,
    pub n_indices: usize,
}

/// One directory entry (swr_out_entry).
#[repr(C)]
pub struct swr_file_entry {
    pub name: swr_str,
    pub is_dir: i32,
    pub size: u64,
    pub modified: i64,
}

/// One palette row (swr_palette_entries).
#[repr(C)]
pub struct swr_palette_entry {
    pub id: swr_str,
    pub title: swr_str,
    pub detail: swr_str,
    pub icon: swr_str,
    pub parent: swr_str,
    pub query: i32,
}

impl swr_host {
    /// Copies a host's table, however old: entries past its struct_size stay NULL.
    pub unsafe fn copy_from(src: *const swr_host) -> swr_host {
        let mut out: swr_host = std::mem::zeroed();
        if src.is_null() {
            return out;
        }
        let n = (*src).struct_size.min(std::mem::size_of::<swr_host>());
        std::ptr::copy_nonoverlapping(src as *const u8, &mut out as *mut swr_host as *mut u8, n);
        out.struct_size = std::mem::size_of::<swr_host>();
        out
    }
}

#[repr(C)]
pub struct swr_ime_candidate {
    pub text: swr_str,
    pub annotation: swr_str,
}

#[repr(C)]
pub struct swr_ime_outcome {
    pub handled: i32,
    pub has_commit: i32,
    pub commit: swr_str,
    pub delete_before: u32,
    pub delete_after: u32,
    pub has_preedit: i32,
    pub preedit_text: swr_str,
    pub preedit_cursor_begin: u32,
    pub preedit_cursor_end: u32,
    pub selected: u32,
    pub candidates: *const swr_ime_candidate,
    pub n_candidates: usize,
}

pub type swr_ime_outcome_fn = Option<unsafe extern "C" fn(*mut c_void, *const swr_ime_outcome)>;

#[repr(C)]
pub struct swr_check_request {
    pub before: swr_str,
    pub word: swr_str,
    pub after: swr_str,
    pub sentence_start: i32,
}

#[repr(C)]
pub struct swr_check_suggestion {
    pub text: swr_str,
    pub confidence: f32,
}

pub type swr_check_fn = Option<unsafe extern "C" fn(*mut c_void, i32, *const swr_check_suggestion, usize)>;

#[repr(C)]
pub struct swr_plugin_config {
    pub struct_size: usize,
    pub id: swr_str,
    pub world: u32,
    pub wasm_path: swr_str,
    pub data_dir: swr_str,
    pub assets_dir: swr_str,
    pub permissions: u32,
    pub memory_mib: u32,
    pub storage_mib: u32,
    pub deadline_ms: u32,
    pub slow_ms: u32,
    pub downloads_dir: swr_str,
}

pub const PERM_WM_READ: u32 = 1 << 0;
pub const PERM_WM_MANAGE: u32 = 1 << 1;
pub const PERM_WM_RULES: u32 = 1 << 2;
pub const PERM_NOTIFY: u32 = 1 << 3;
pub const PERM_LAUNCH: u32 = 1 << 4;
pub const PERM_FILES: u32 = 1 << 5;
pub const PERM_NET: u32 = 1 << 6;
pub const PERM_MEDIA: u32 = 1 << 7;
pub const PERM_MOUNTS: u32 = 1 << 8;
pub const PERM_FEEDS_READ: u32 = 1 << 9;
pub const PERM_SYSTEM_READ: u32 = 1 << 11;
pub const PERM_MEDIA_READ: u32 = 1 << 12;
pub const PERM_CALENDAR_READ: u32 = 1 << 13;
pub const PERM_SYSTEM_CONTROL: u32 = 1 << 14;
pub const PERM_APPS_READ: u32 = 1 << 15;
pub const PERM_APPS_CONTROL: u32 = 1 << 16;
pub const PERM_NOTES_READ: u32 = 1 << 17;
pub const PERM_SOCKETS: u32 = 1 << 21;

// ---- helpers ----------------------------------------------------------------------------------

/// A C string as a Rust String (invalid UTF-8 replaced). NULL is "".
pub unsafe fn string(s: swr_str) -> String {
    if s.ptr.is_null() {
        return String::new();
    }
    String::from_utf8_lossy(std::slice::from_raw_parts(s.ptr, s.len)).into_owned()
}

/// An optional C string: NULL is None.
pub unsafe fn opt_string(s: swr_str) -> Option<String> {
    if s.ptr.is_null() {
        None
    } else {
        Some(string(s))
    }
}

pub unsafe fn bytes(b: swr_bytes) -> Vec<u8> {
    if b.ptr.is_null() {
        Vec::new()
    } else {
        std::slice::from_raw_parts(b.ptr, b.len).to_vec()
    }
}

pub unsafe fn slice<'a, T>(p: *const T, n: usize) -> &'a [T] {
    if p.is_null() || n == 0 {
        &[]
    } else {
        std::slice::from_raw_parts(p, n)
    }
}

/// A borrowed Rust string for a callback.
pub fn borrow(s: &str) -> swr_str {
    swr_str { ptr: s.as_ptr(), len: s.len() }
}

pub fn borrow_opt(s: Option<&str>) -> swr_str {
    match s {
        Some(s) => borrow(s),
        None => swr_str { ptr: std::ptr::null(), len: 0 },
    }
}

/// An owned, NUL-terminated buffer for C (freed by swr_buf_free).
pub fn buf(data: &[u8]) -> swr_buf {
    let mut v = Vec::with_capacity(data.len() + 1);
    v.extend_from_slice(data);
    v.push(0);
    let len = data.len();
    let ptr = Box::into_raw(v.into_boxed_slice()) as *mut u8;
    swr_buf { ptr, len }
}

pub fn no_buf() -> swr_buf {
    swr_buf { ptr: std::ptr::null_mut(), len: 0 }
}

pub unsafe fn free_buf(b: &mut swr_buf) {
    if !b.ptr.is_null() {
        let slice = std::ptr::slice_from_raw_parts_mut(b.ptr, b.len + 1);
        drop(Box::from_raw(slice));
        b.ptr = std::ptr::null_mut();
        b.len = 0;
    }
}

/// Writes a buffer through an out-pointer the caller may have left NULL.
pub unsafe fn put_buf(out: *mut swr_buf, data: &[u8]) {
    if !out.is_null() {
        *out = buf(data);
    }
}

/// Sizes and offsets as gcc computes them over swr.h (x86_64). If one fails, the Rust mirror
/// and the header disagree: fix the mirror, never the numbers (regenerate them with gcc
/// printing sizeof/offsetof over swr.h after an intended header change).
#[cfg(test)]
mod abi_tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    #[test]
    fn layout_matches_swr_h() {
        assert_eq!(size_of::<swr_str>(), 16);
        assert_eq!(size_of::<swr_buf>(), 16);
        assert_eq!(size_of::<swr_value>(), 40);
        assert_eq!(offset_of!(swr_value, text), 24);
        assert_eq!(size_of::<swr_window>(), 72);
        assert_eq!(offset_of!(swr_window, geometry), 56);
        assert_eq!(size_of::<swr_workspace>(), 40);
        assert_eq!(offset_of!(swr_workspace, n_windows), 32);
        assert_eq!(size_of::<swr_output>(), 48);
        assert_eq!(offset_of!(swr_output, scale), 44);
        assert_eq!(size_of::<swr_rule_match>(), 32);
        assert_eq!(size_of::<swr_rule_effect>(), 40);
        assert_eq!(offset_of!(swr_rule_effect, maximized), 36);
        assert_eq!(size_of::<swr_palette>(), 40);
        assert_eq!(size_of::<swr_metrics>(), 16);
        assert_eq!(size_of::<swr_paint>(), 8);
        assert_eq!(size_of::<swr_text_style>(), 28);
        assert_eq!(offset_of!(swr_text_style, max_lines), 24);
        assert_eq!(size_of::<swr_path_cmd>(), 28);
        assert_eq!(size_of::<swr_pointer_event>(), 24);
        assert_eq!(offset_of!(swr_pointer_event, dy), 20);
        assert_eq!(size_of::<swr_key_event>(), 32);
        assert_eq!(offset_of!(swr_key_event, text), 16);
        assert_eq!(size_of::<swr_control_value>(), 32);
        assert_eq!(offset_of!(swr_control_value, text), 16);
        assert_eq!(size_of::<swr_bar_cell>(), 48);
        assert_eq!(size_of::<swr_bar_group>(), 32);
        assert_eq!(size_of::<swr_status_item>(), 56);
        assert_eq!(size_of::<swr_media>(), 40);
        assert_eq!(size_of::<swr_bar_state>(), 128);
        assert_eq!(offset_of!(swr_bar_state, media), 80);
        assert_eq!(offset_of!(swr_bar_state, open_popout), 112);
        assert_eq!(size_of::<swr_face>(), 48);
        assert_eq!(size_of::<swr_host>(), 752);
        assert_eq!(offset_of!(swr_host, ears), 744);
        assert_eq!(size_of::<swr_spatial_place>(), 28);
        assert_eq!(offset_of!(swr_host, player), 736);
        assert_eq!(offset_of!(swr_host, archive_host), 728);
        assert_eq!(offset_of!(swr_host, montage), 720);
        assert_eq!(offset_of!(swr_host, sockets), 712);
        assert_eq!(offset_of!(swr_host, lexicon), 704);
        assert_eq!(size_of::<swr_check_request>(), 56);
        assert_eq!(size_of::<swr_check_suggestion>(), 24);
        assert_eq!(offset_of!(swr_host, bar_settings), 696);
        assert_eq!(offset_of!(swr_host, system), 680);
        assert_eq!(offset_of!(swr_host, storage_key), 688);
        assert_eq!(offset_of!(swr_host, feeds), 672);
        assert_eq!(offset_of!(swr_host, bar_layout), 656);
        assert_eq!(offset_of!(swr_host, bar_widget_publish), 664);
        assert_eq!(offset_of!(swr_host, control_ex), 616);
        assert_eq!(offset_of!(swr_host, stacks), 624);
        assert_eq!(offset_of!(swr_host, locale), 632);
        assert_eq!(offset_of!(swr_host, is_rtl), 640);
        assert_eq!(offset_of!(swr_host, files_host), 648);
        assert_eq!(size_of::<swr_control_call>(), 176);
        assert_eq!(size_of::<swr_control_item>(), 56);
        assert_eq!(offset_of!(swr_control_call, a), 136);
        assert_eq!(offset_of!(swr_control_call, items), 152);
        assert_eq!(offset_of!(swr_control_call, value_out), 168);
        assert_eq!(offset_of!(swr_host, draw_ex), 528);
        assert_eq!(offset_of!(swr_host, clipboard), 536);
        assert_eq!(offset_of!(swr_host, control_menu_row), 592);
        assert_eq!(offset_of!(swr_host, video), 600);
        assert_eq!(offset_of!(swr_host, web_resolver), 608);
        assert_eq!(size_of::<swr_pen>(), 96);
        assert_eq!(offset_of!(swr_pen, stops), 32);
        assert_eq!(offset_of!(swr_pen, stroke_width), 48);
        assert_eq!(offset_of!(swr_pen, dash), 64);
        assert_eq!(offset_of!(swr_pen, blend), 84);
        assert_eq!(size_of::<swr_effect>(), 32);
        assert_eq!(offset_of!(swr_effect, matrix), 24);
        assert_eq!(size_of::<swr_font>(), 32);
        assert_eq!(size_of::<swr_vertex>(), 20);
        assert_eq!(size_of::<swr_draw_call>(), 224);
        assert_eq!(offset_of!(swr_draw_call, vertices), 192);
        assert_eq!(offset_of!(swr_draw_call, indices), 208);
        assert_eq!(offset_of!(swr_draw_call, data), 176);
        assert_eq!(offset_of!(swr_draw_call, r1), 40);
        assert_eq!(offset_of!(swr_draw_call, has_r1), 72);
        assert_eq!(offset_of!(swr_draw_call, pen), 96);
        assert_eq!(offset_of!(swr_draw_call, text), 128);
        assert_eq!(offset_of!(swr_draw_call, metrics_out), 168);
        assert_eq!(offset_of!(swr_host, media), 512);
        assert_eq!(size_of::<swr_media_call>(), 128);
        assert_eq!(offset_of!(swr_media_call, real), 24);
        assert_eq!(offset_of!(swr_media_call, number), 32);
        assert_eq!(offset_of!(swr_media_call, folder), 40);
        assert_eq!(offset_of!(swr_media_call, items), 72);
        assert_eq!(offset_of!(swr_media_call, known_paths), 88);
        assert_eq!(offset_of!(swr_media_call, n_known), 104);
        assert_eq!(offset_of!(swr_media_call, stream_items), 112);
        assert_eq!(size_of::<swr_media_item>(), 88);
        assert_eq!(offset_of!(swr_media_item, duration_ms), 80);
        assert_eq!(size_of::<swr_media_stream_item>(), 120);
        assert_eq!(size_of::<swr_media_tags>(), 176);
        assert_eq!(offset_of!(swr_media_tags, year), 128);
        assert_eq!(offset_of!(swr_media_tags, size), 152);
        assert_eq!(offset_of!(swr_media_tags, has_cover), 168);
        assert_eq!(size_of::<swr_media_scan>(), 24);
        assert_eq!(offset_of!(swr_media_scan, seen), 16);
        assert_eq!(size_of::<swr_media_status>(), 64);
        assert_eq!(offset_of!(swr_media_status, volume), 24);
        assert_eq!(offset_of!(swr_media_status, repeat), 36);
        assert_eq!(offset_of!(swr_media_status, error), 48);
        assert_eq!(offset_of!(swr_host, frame), 504);
        assert_eq!(size_of::<swr_frame_call>(), 40);
        assert_eq!(offset_of!(swr_frame_call, surface), 8);
        assert_eq!(offset_of!(swr_frame_call, text), 16);
        assert_eq!(offset_of!(swr_frame_call, area), 32);
        assert_eq!(offset_of!(swr_host, http), 496);
        assert_eq!(size_of::<swr_http_call>(), 80);
        assert_eq!(offset_of!(swr_http_call, headers), 40);
        assert_eq!(offset_of!(swr_http_call, body), 56);
        assert_eq!(offset_of!(swr_http_call, timeout_ms), 72);
        assert_eq!(size_of::<swr_http_response>(), 56);
        assert_eq!(offset_of!(swr_http_response, body), 40);
        assert_eq!(offset_of!(swr_host, files), 488);
        assert_eq!(size_of::<swr_files_call>(), 88);
        assert_eq!(offset_of!(swr_files_call, offset), 56);
        assert_eq!(offset_of!(swr_files_call, data), 72);
        assert_eq!(size_of::<swr_file_entry>(), 40);
        assert_eq!(offset_of!(swr_host, control_focus), 480);
        assert_eq!(offset_of!(swr_host, control_nav_row), 520);
        assert_eq!(size_of::<swr_palette_entry>(), 88);
        assert_eq!(offset_of!(swr_palette_entry, query), 80);
        assert_eq!(offset_of!(swr_host, control_text_area), 448);
        assert_eq!(offset_of!(swr_host, app_quit), 472);
        assert_eq!(offset_of!(swr_host, settings_get), 40);
        assert_eq!(offset_of!(swr_host, wm_windows), 56);
        assert_eq!(offset_of!(swr_host, notify_send), 136);
        assert_eq!(offset_of!(swr_host, theme_palette), 168);
        assert_eq!(offset_of!(swr_host, surface_extent), 192);
        assert_eq!(offset_of!(swr_host, canvas_extent), 224);
        assert_eq!(offset_of!(swr_host, measure_text), 360);
        assert_eq!(offset_of!(swr_host, control_button), 392);
        assert_eq!(offset_of!(swr_host, refresh_face), 440);
        assert_eq!(size_of::<swr_plugin_config>(), 120);
        assert_eq!(offset_of!(swr_plugin_config, wasm_path), 32);
        assert_eq!(offset_of!(swr_plugin_config, permissions), 80);
        assert_eq!(offset_of!(swr_plugin_config, slow_ms), 96);
        assert_eq!(offset_of!(swr_plugin_config, downloads_dir), 104); // the size it had before this field: lib.rs takes one of that too
    }
}
