//! The compositor <-> shell IPC: newline-delimited JSON over a Unix socket
//! (the preview's stand-in for the original's ipc_server and its
//! myshell-settings / hero / layer-shadow protocols).
//!
//! The socket path is exported to children as `MYSHELL_CORE_SOCKET`.

use serde::{Deserialize, Serialize};
use std::path::PathBuf;

use crate::motion::Style;

pub const SOCKET_ENV: &str = "MYSHELL_CORE_SOCKET";

/// `MYSHELL_CORE_<name>`, else the pre-rename `MYSHELL_PREVIEW_<name>`.
pub fn env_var(name: &str) -> Option<String> {
    std::env::var(format!("MYSHELL_CORE_{name}"))
        .ok()
        .or_else(|| std::env::var(format!("MYSHELL_PREVIEW_{name}")).ok())
        .filter(|v| !v.is_empty())
}

/// Where the compositor listens, for a given WAYLAND_DISPLAY name.
pub fn socket_path_for(wayland_display: &str) -> PathBuf {
    let dir = std::env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from).unwrap_or_else(std::env::temp_dir);
    dir.join(format!("myshell-core-{wayland_display}.sock"))
}

/// The socket a client should connect to: `MYSHELL_CORE_SOCKET`, else the
/// one for `WAYLAND_DISPLAY`.
pub fn client_socket_path() -> Option<PathBuf> {
    if let Some(p) = env_var("SOCKET") {
        return Some(PathBuf::from(p));
    }
    std::env::var("WAYLAND_DISPLAY").ok().map(|d| socket_path_for(&d))
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize, Default)]
pub struct Rect {
    pub x: i32,
    pub y: i32,
    pub w: i32,
    pub h: i32,
}

/// Which effects are drawn — toggled live to compare their cost.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Effects {
    pub blur: bool,
    pub shadows: bool,
    pub rounding: bool,
    pub bloom: bool,
    pub animations: bool,
}

impl Default for Effects {
    fn default() -> Self {
        Effects { blur: true, shadows: true, rounding: true, bloom: true, animations: true }
    }
}

/// The values the original's Settings sliders set live: the edge bloom
/// (set_edge_bloom / _back_light), glass windows (window rules: blur behind
/// and the content's opacity) and the display scale.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Tuning {
    /// Bloom brightness at the edge, 0-3 (the original's 0-300%).
    pub bloom_strength: f32,
    /// The far (bottom) edge's glow relative to the highlight, 0-5.
    pub bloom_back: f32,
    /// How far the glow reaches either side of the edge, 1-16 px.
    pub bloom_px: f32,
    /// How slowly it fades, 0-1.
    pub bloom_tail: f32,
    /// Reflected (white) edge bloom multiplier, 0-3 (1.0 = 100%).
    pub bloom_reflect: f32,
    /// Show transmissive edge bloom on all sides regardless of light direction.
    pub bloom_all_sides: bool,
    /// Every app window is glass: the blurred desktop behind it.
    pub glass_windows: bool,
    /// Their content's opacity, 0.1-1.
    pub window_opacity: f32,
    /// The display scale, 1-2 (fractional).
    pub scale: f32,
}

impl Default for Tuning {
    fn default() -> Self {
        Tuning {
            bloom_strength: 0.25,
            bloom_back: 1.0,
            bloom_px: 5.0,
            bloom_tail: 0.5,
            bloom_reflect: 1.0,
            bloom_all_sides: false,
            glass_windows: true,
            window_opacity: 0.88,
            scale: 1.0,
        }
    }
}

impl Tuning {
    pub fn clamped(mut self) -> Self {
        self.bloom_strength = self.bloom_strength.clamp(0.0, 3.0);
        self.bloom_back = self.bloom_back.clamp(0.0, 5.0);
        self.bloom_px = self.bloom_px.clamp(1.0, 16.0);
        self.bloom_tail = self.bloom_tail.clamp(0.0, 1.0);
        self.bloom_reflect = self.bloom_reflect.clamp(0.0, 3.0);
        self.window_opacity = self.window_opacity.clamp(0.1, 1.0);
        self.scale = self.scale.clamp(1.0, 2.0);
        self
    }
}

/// The glass a shell surface sits on.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct LayerStyle {
    /// Corner radius, logical px.
    pub radius: f32,
    /// Shadow height (shadow_model levels: 1 window/chrome, 2 popout, 3 notice).
    pub level: f32,
    /// Blur what's behind.
    pub blur: bool,
    /// The glass rim and its edge bloom.
    pub rim: bool,
    /// Grow out of the hero origin on map (and back on close).
    pub hero: bool,
}

impl Default for LayerStyle {
    fn default() -> Self {
        LayerStyle { radius: 0.0, level: 1.0, blur: false, rim: false, hero: false }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct WindowInfo {
    pub id: u64,
    pub title: String,
    pub app_id: String,
    pub workspace: usize,
    pub focused: bool,
    pub minimized: bool,
    pub floating: bool,
    pub maximized: bool,
    pub fullscreen: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize, Default)]
#[serde(default)]
pub struct FrameStats {
    /// Frames presented per second, over the last report window.
    pub fps: f32,
    /// Mean CPU time to build and submit a frame (ms).
    pub frame_ms: f32,
    /// 99th percentile of the same (ms).
    pub frame_ms_p99: f32,
    /// Worst frame in the window (ms).
    pub frame_ms_max: f32,
    /// Mean time spent in effect passes (blur captures + kawase), ms.
    pub effects_ms: f32,
    /// Windows currently animating.
    pub animating: u32,
    pub windows: u32,
    /// Mean time building the scene and its elements (compose), ms.
    pub compose_ms: f32,
    /// Mean time in render_frame + queue_frame (drawing, submitting), ms.
    pub submit_ms: f32,
    /// Mean time in work after the frame (screencopy, luminance), ms.
    pub after_ms: f32,
    /// Mean time re-capturing what's under rims (not in effects_ms), ms.
    pub rim_ms: f32,
    /// Frames composed that drew nothing (per second): wasted CPU.
    pub idle_composes: f32,
    /// GPU time (timestamp queries, read back late; 0 without
    /// GL_EXT_disjoint_timer_query): the share of the window the GPU spent on
    /// our frames (%), and per frame (ms) in all and by stage: compose's
    /// effect passes, the scene draw, after (screencopy, luminance).
    pub gpu_busy_pct: f32,
    pub gpu_ms: f32,
    pub gpu_effects_ms: f32,
    pub gpu_render_ms: f32,
    pub gpu_after_ms: f32,
    /// Inside the scene draw: shadows, glass (backdrop through the lens and
    /// ring), rims and blooms, tints, cached pictures, wallpaper/desktop,
    /// clipped windows, other effect elements, and the rest (plain client
    /// surfaces, the clear, the cursor).
    pub gpu_shadow_ms: f32,
    pub gpu_glass_ms: f32,
    pub gpu_rim_ms: f32,
    pub gpu_tint_ms: f32,
    pub gpu_picture_ms: f32,
    pub gpu_desktop_ms: f32,
    pub gpu_window_ms: f32,
    pub gpu_otherfx_ms: f32,
    pub gpu_other_ms: f32,
    /// Frames of a monitor covered by a full-screen window, and how each got there: its own buffer
    /// (`direct`), or drawn, by why: something over it, the pointer, a format or layout the monitor
    /// can't read, refused by it, anything else.
    pub full_screen: u32,
    pub direct: u32,
    pub drawn_over: u32,
    pub drawn_pointer: u32,
    pub drawn_format: u32,
    pub drawn_refused: u32,
    pub drawn_other: u32,
    /// The time between two pictures on a covered monitor: shortest, mean, longest. At a fixed rate always a multiple of
    /// one interval.
    pub shown_ms_min: f32,
    pub shown_ms: f32,
    pub shown_ms_max: f32,
    /// Pictures that didn't wait for the monitor (tearing).
    pub torn: u32,
}

/// Shell -> compositor.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum Request {
    /// Start receiving events; the compositor replies with a full snapshot.
    Subscribe,
    /// Run a command line (through `sh -c`).
    Spawn { command: String },
    Activate { id: u64 },
    Close { id: u64 },
    /// Minimize if shown, restore if minimized; activates when unfocused.
    ToggleMinimize { id: u64 },
    ToggleMaximize { id: u64 },
    ToggleFloating { id: u64 },
    SetWorkspace { index: usize },
    MoveToWorkspace { id: u64, index: usize },
    ToggleOverview,
    SetMotionStyle { style: Style },
    SetEffects { effects: Effects },
    SetTuning { tuning: Tuning },
    /// App icons for the tile drag's card, by app id: icon file paths
    /// (PNG or SVG), as the shell resolved them.
    AppIcons { icons: Vec<(String, String)> },
    /// Plays a touchpad swipe as if from libinput (for testing nested, where
    /// the host keeps the gestures): `fingers` down, moved by (dx, dy) in
    /// `steps` updates, lifted.
    Swipe { fingers: u32, dx: f64, dy: f64, steps: u32 },
    /// Hands the interface layer a key as if typed (for testing headless,
    /// where virtual keyboards go straight to the focused client): the
    /// keysym, ms_mod bits, press or release. Only the plugin sees it.
    PluginKey { keysym: u32, mods: u32, pressed: bool },
    /// Hands the interface layer a vertical scroll (module `axis`, for
    /// testing headless): dy px, the wheel's notches (120 each), its
    /// ms_axis_source. Only the plugin sees it.
    PluginAxis { dy: f64, v120: i32, source: u32 },
    /// A finger on a touchscreen, on the primary output (for testing headless): `what` down, move, up or cancel.
    TestTouch { what: String, id: u32, x: f64, y: f64 },
    /// A pen there (for testing headless): `what` move (it comes near by it), down, up, press or release (its button `code`),
    /// gone. `eraser`: its other end.
    TestPen {
        what: String,
        x: f64,
        y: f64,
        #[serde(default)]
        pressure: f64,
        #[serde(default)]
        eraser: bool,
        #[serde(default)]
        code: u32,
    },
    /// The switch of a machine that folds (for testing headless): on, off, or gone.
    TestFold { what: String },
    /// Moves the pointer to (x, y) on the primary output and optionally
    /// presses/releases the left button, as real input (for testing headless).
    TestPointer {
        x: f64,
        y: f64,
        button: Option<bool>,
        /// The right button, not the left.
        #[serde(default)]
        right: bool,
    },
    /// An evdev key pressed or released for the focused client, past every
    /// binding (for testing headless: typing into a lock screen).
    TestKey { code: u32, pressed: bool },
    /// Someone is here: counts as input for the idle timers (ext-idle-notify) and
    /// wakes DPMS-off outputs, nothing more (the face check before the dim).
    Activity,
    /// A light of the machine's (`subsystem`: "backlight" or "leds"; its name in /sys/class): through
    /// logind, which lets the session with the seat. With a core that is the display manager that is the
    /// core's, not the person's; for who is on screen.
    Backlight { subsystem: String, name: String, value: u32 },
    /// An evdev key pressed or released the whole way a keyboard's goes:
    /// the Caps Lock key's role, sticky modifiers, the plugin, the bindings,
    /// then the client (for testing headless).
    /// `made_up`: as from a device made through /dev/uinput (secure_input.rs).
    RealKey {
        code: u32,
        pressed: bool,
        #[serde(default)]
        made_up: bool,
    },
    /// Where a popout's hero box grows from when the next layer surface with
    /// this namespace maps (and shrinks back to when it closes).
    HeroOrigin { namespace: String, rect: Rect },
    /// The dock's icon rectangles (output layout px), by app id — where a
    /// window minimizes to.
    DockIcons { icons: Vec<(String, Rect)> },
    /// How the compositor draws a shell layer surface (by namespace): the
    /// stand-in for the original's layer-shadow and background-effect
    /// protocols.
    LayerStyle { namespace: String, style: LayerStyle },
    /// Frame statistics since the last reset (or start); `reset` starts a
    /// new measurement after replying.
    Stats {
        #[serde(default)]
        reset: bool,
    },
    /// Surface commits per committer since the last reset (Text reply);
    /// `reset` starts a new count.
    Commits {
        #[serde(default)]
        reset: bool,
    },
    /// Debug overlays drawn over the screen; a field left out keeps its
    /// overlay as it is. `windows_damage`: the windows layer's damage
    /// tracker (render/windows_damage.rs): each frame's damage flashed
    /// (magenta: a client's damaged region; orange: a whole element that
    /// came, went, moved or restacked), the span it covers outlined.
    /// `blur_boxes`: the regions the blurs cache (the slidebox's coverage
    /// and the glass reading it, each live blur's and canvas backdrop's
    /// capture region), flashing yellow where a blur was redone.
    DebugOverlay {
        #[serde(default, skip_serializing_if = "Option::is_none")]
        windows_damage: Option<bool>,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        blur_boxes: Option<bool>,
    },
    /// Records every call of the blur functions for `secs` seconds (who
    /// called them, for whom, what they did, how long they took); replies Ok.
    BlurTrace {
        #[serde(default = "default_trace_secs")]
        secs: f32,
    },
    /// The last blur trace as one line of JSON (Text reply): `state`
    /// ("idle", "recording", "done"), the groups and the first calls.
    BlurTraceResult,
    /// For the interface layer: "reload", "status", or anything its
    /// command() callback answers. Replies with Text.
    Plugin { command: String },
    /// List connected monitors with their current and available modes and orientation.
    GetMonitors,
    /// A new monitor with no screen, drawn offscreen: for testing several
    /// monitors, or to stream (capture) elsewhere. Replies with Monitors.
    CreateVirtualOutput {
        /// Empty: the first free "virtual-N".
        #[serde(default)]
        name: String,
        width: i32,
        height: i32,
        /// <= 0: 60 Hz.
        #[serde(default)]
        refresh_mhz: i32,
        /// Unset: the one saved for that name, else the session's.
        #[serde(default)]
        scale: Option<f64>,
    },
    /// Take a virtual output away, as unplugging a monitor does. Replies
    /// with Monitors.
    RemoveVirtualOutput { name: String },
    /// Change a monitor's resolution and refresh rate (refresh_mhz <= 0 picks highest/preferred).
    SetMonitorMode {
        name: String,
        width: i32,
        height: i32,
        #[serde(default)]
        refresh_mhz: i32,
    },
    /// Change a monitor's orientation ("normal", "90", "180", "270").
    /// `passing`: only for now, what is saved stays; "saved" is that again.
    SetMonitorTransform {
        name: String,
        transform: String,
        #[serde(default)]
        passing: bool,
    },
    /// Change a monitor's DPI scale factor.
    SetMonitorScale {
        name: String,
        scale: f64,
    },
    /// Move a monitor in the layout: its top-left relative to the main one's.
    SetMonitorPosition {
        name: String,
        x: i32,
        y: i32,
    },
    /// Make a monitor the main one (the strip, the bars, the overview).
    SetMonitorPrimary {
        name: String,
    },
    /// An extra monitor's tile limit (0: the default).
    SetMonitorMaxWindows {
        name: String,
        max_windows: u32,
    },
    /// Variable refresh: "off", "games" or "always".
    SetMonitorVrr {
        name: String,
        mode: String,
    },
    /// Tearing: "never", "asked" (if the game asks) or "games" (always in games).
    SetMonitorTearing {
        name: String,
        mode: String,
    },
    /// Change a monitor's hardware color adjustment (gamma LUT; saturation
    /// through the colour matrix, where the CRTC has one).
    SetMonitorColor {
        name: String,
        temperature_k: i32,
        contrast_pct: i32,
        gamma_pct: i32,
        invert: bool,
        #[serde(default = "default_hundred")]
        saturation_pct: i32,
    },
    Quit,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct MonitorMode {
    pub width: i32,
    pub height: i32,
    pub refresh_mhz: i32,
    #[serde(default)]
    pub preferred: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct MonitorInfo {
    pub name: String,
    #[serde(default)]
    pub make: String,
    #[serde(default)]
    pub model: String,
    pub width: i32,
    pub height: i32,
    pub refresh_mhz: i32,
    pub transform: String,
    pub scale: f64,
    #[serde(default)]
    pub color_supported: bool,
    #[serde(default = "default_color_temp")]
    pub color_temperature_k: i32,
    #[serde(default = "default_hundred")]
    pub contrast_pct: i32,
    #[serde(default = "default_hundred")]
    pub gamma_pct: i32,
    #[serde(default)]
    pub invert_colors: bool,
    /// The CRTC has a colour matrix (CTM): saturation can be set.
    #[serde(default)]
    pub saturation_supported: bool,
    #[serde(default = "default_hundred")]
    pub saturation_pct: i32,
    /// Variable refresh: "no", "yes", "switch" (yes, but the picture may go dark as it is turned on or off).
    #[serde(default)]
    pub vrr_support: String,
    /// What was chosen: "off", "games", "always".
    #[serde(default)]
    pub vrr: String,
    /// It is on now.
    #[serde(default)]
    pub vrr_on: bool,
    /// The monitor said it can, then didn't take it.
    #[serde(default)]
    pub vrr_refused: bool,
    /// Tearing: whether the driver can, what was chosen ("never", "asked", "games"), whether the last picture came so.
    #[serde(default)]
    pub tearing_support: bool,
    #[serde(default)]
    pub tearing: String,
    #[serde(default)]
    pub tearing_on: bool,
    pub modes: Vec<MonitorMode>,
    /// Its top-left in the layout (logical px; the main output at 0,0).
    #[serde(default)]
    pub x: i32,
    #[serde(default)]
    pub y: i32,
    /// Its size in the layout (logical px: the mode over the scale, rotated).
    #[serde(default)]
    pub logical_width: i32,
    #[serde(default)]
    pub logical_height: i32,
    /// The main output (the strip, the bars, the overview).
    #[serde(default)]
    pub primary: bool,
    /// It has no screen (CreateVirtualOutput).
    #[serde(default)]
    pub is_virtual: bool,
    /// An extra output's tile limit (0: the default).
    #[serde(default)]
    pub max_windows: u32,
}

fn default_color_temp() -> i32 {
    6500
}

fn default_hundred() -> i32 {
    100
}

/// Compositor -> shell.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum Event {
    Windows { windows: Vec<WindowInfo> },
    Workspaces { active: usize, count: usize, occupied: Vec<bool> },
    Config {
        style: Style,
        effects: Effects,
        #[serde(default)]
        tuning: Tuning,
    },
    Stats { stats: FrameStats },
    /// The primary output's size (logical px).
    Output { width: i32, height: i32 },
    Monitors { monitors: Vec<MonitorInfo> },
    /// The launcher key was pressed.
    ToggleLauncher,
    OverviewChanged { active: bool },
    /// A plain-text reply (the plugin's).
    Text { text: String },
    Ok,
    Error { message: String },
}

fn default_trace_secs() -> f32 {
    3.0
}

pub fn encode<T: Serialize>(msg: &T) -> String {
    let mut s = serde_json::to_string(msg).unwrap_or_default();
    s.push('\n');
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip() {
        let r = Request::HeroOrigin { namespace: "myshell-launcher".into(), rect: Rect { x: 1, y: 2, w: 3, h: 4 } };
        let s = encode(&r);
        let back: Request = serde_json::from_str(s.trim()).unwrap();
        assert_eq!(r, back);
        let e = Event::Config { style: Style::Bouncy, effects: Effects::default(), tuning: Tuning::default() };
        let back: Event = serde_json::from_str(encode(&e).trim()).unwrap();
        assert_eq!(e, back);

        let mr = Request::SetMonitorMode { name: "eDP-1".into(), width: 1920, height: 1080, refresh_mhz: 60000 };
        let back: Request = serde_json::from_str(encode(&mr).trim()).unwrap();
        assert_eq!(mr, back);

        let tr = Request::SetMonitorTransform { name: "HDMI-A-1".into(), transform: "90".into(), passing: false };
        let back: Request = serde_json::from_str(encode(&tr).trim()).unwrap();
        assert_eq!(tr, back);

        let sr = Request::SetMonitorScale { name: "eDP-1".into(), scale: 1.5 };
        let back: Request = serde_json::from_str(encode(&sr).trim()).unwrap();
        assert_eq!(sr, back);

        let cr = Request::SetMonitorColor { name: "eDP-1".into(), temperature_k: 4500, contrast_pct: 110, gamma_pct: 95, invert: true, saturation_pct: 130 };
        let back: Request = serde_json::from_str(encode(&cr).trim()).unwrap();
        assert_eq!(cr, back);
        // An older sender's request (no saturation) means "unchanged at 100".
        let old: Request = serde_json::from_str(
            r#"{"type":"set_monitor_color","name":"eDP-1","temperature_k":6500,"contrast_pct":100,"gamma_pct":100,"invert":false}"#,
        )
        .unwrap();
        assert!(matches!(old, Request::SetMonitorColor { saturation_pct: 100, .. }));

        // Only the size has to be given.
        let v: Request = serde_json::from_str(r#"{"type":"create_virtual_output","width":1280,"height":720}"#).unwrap();
        assert_eq!(v, Request::CreateVirtualOutput { name: String::new(), width: 1280, height: 720, refresh_mhz: 0, scale: None });

        let me = Event::Monitors {
            monitors: vec![MonitorInfo {
                name: "eDP-1".into(),
                make: "Unknown".into(),
                model: "eDP-1".into(),
                width: 1920,
                height: 1080,
                refresh_mhz: 60000,
                transform: "normal".into(),
                scale: 1.0,
                color_supported: true,
                color_temperature_k: 4500,
                contrast_pct: 110,
                gamma_pct: 95,
                invert_colors: true,
                saturation_supported: true,
                saturation_pct: 130,
                vrr_support: "yes".into(),
                vrr: "games".into(),
                vrr_on: true,
                vrr_refused: false,
                tearing_support: true,
                tearing: "asked".into(),
                tearing_on: false,
                modes: vec![MonitorMode { width: 1920, height: 1080, refresh_mhz: 60000, preferred: true }],
                x: 0,
                y: 0,
                logical_width: 1920,
                logical_height: 1080,
                primary: true,
                is_virtual: false,
                max_windows: 0,
            }],
        };
        let back: Event = serde_json::from_str(encode(&me).trim()).unwrap();
        assert_eq!(me, back);
    }
}
