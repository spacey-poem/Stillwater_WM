//! `~/.config/myshell-core/config.toml`. Every value has a default that
//! mirrors the original compositor's (server.hpp's WindowFrameConfig,
//! BlurConfig and glass::RimStyle), so the file is optional.

use std::path::PathBuf;

use stillwater_common::ipc::Effects;
use stillwater_common::motion::Style;
use serde::Deserialize;

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct Config {
    /// Run by Super+Return. Empty: the first terminal found on PATH.
    pub terminal: String,
    pub motion_style: Style,
    pub workspaces: usize,
    /// Between tiles and round the screen edges (kShellGap).
    pub gaps: i32,
    /// Every window's corners (WindowFrameConfig::radiusPx).
    pub corner_radius: i32,
    /// A PNG/JPEG; empty draws the built-in gradient.
    pub wallpaper: String,
    /// Commands run once the compositor is up (after the shell).
    pub autostart: Vec<String>,
    pub effects: Effects,
    pub blur: BlurConfig,
    pub shadow: ShadowConfig,
    pub rim: RimConfig,
    pub keyboard: KeyboardConfig,
    /// Log a frame-time summary every this many seconds (0 = never).
    pub stats_log_secs: u64,
    /// Output scale (MYSHELL_CORE_SCALE overrides).
    pub scale: f64,
    /// Start xwayland-satellite for X11 apps when it is installed.
    pub xwayland: bool,
    /// Every app window is glass (the original's window rules: blur behind
    /// and the content at `window_opacity`). Off: windows are opaque and
    /// nothing is blurred behind them, the original's default.
    pub glass_windows: bool,
    pub window_opacity: f32,
    /// The workspace strip: "vertical" (the sidebar's column, the
    /// original's default) or "horizontal" (the top bar's row).
    pub workspace_axis: String,
    /// Three-finger swipe speed (the original's touchpad_swipe).
    pub touchpad_swipe: f64,
    /// The interface layer: a shared library with the C ABI of
    /// plugin/include/myshell/plugin.h, hot-reloaded when it changes.
    /// MYSHELL_CORE_PLUGIN or --plugin override; empty: none.
    pub plugin: String,
    /// The shell to start (a command line, e.g. "telemetry-service");
    /// --shell overrides; empty: none (the plugin's supervisor starts it).
    pub shell_command: String,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            terminal: String::new(),
            motion_style: Style::Glide,
            workspaces: 5,
            gaps: 5,
            corner_radius: 12,
            wallpaper: String::new(),
            autostart: Vec::new(),
            effects: Effects::default(),
            blur: BlurConfig::default(),
            shadow: ShadowConfig::default(),
            rim: RimConfig::default(),
            keyboard: KeyboardConfig::default(),
            stats_log_secs: 0,
            scale: 1.0,
            xwayland: true,
            glass_windows: true,
            window_opacity: 0.88,
            workspace_axis: "vertical".into(),
            touchpad_swipe: 1.0,
            plugin: String::new(),
            shell_command: String::new(),
        }
    }
}

/// Dual-kawase blur (BlurConfig) and its tone (SceneFX's blur_data defaults).
#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(default)]
pub struct BlurConfig {
    /// px per pass
    pub radius: f32,
    /// down/up passes; 0 = off
    pub passes: u32,
    pub noise: f32,
    pub brightness: f32,
    pub contrast: f32,
    pub saturation: f32,
}

/// The glass's lens: within `band` px of its edge the blur map is read
/// bent inward, up to `bend` px at the edge, along `curve` (1 linear,
/// higher keeps the bend close to the edge). Logical px.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct LensConfig {
    pub band: f32,
    pub bend: f32,
    pub curve: f32,
    pub rgb_split: bool,
}

impl Default for LensConfig {
    fn default() -> Self {
        LensConfig { band: 14.0, bend: 10.0, curve: 2.2, rgb_split: false }
    }
}

impl Default for BlurConfig {
    fn default() -> Self {
        BlurConfig { radius: 5.0, passes: 2, noise: 0.02, brightness: 0.9, contrast: 0.9, saturation: 1.1 }
    }
}

/// shadow_model.hpp's ShadowModel.
#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(default)]
pub struct ShadowConfig {
    pub blur_per_z: f32,
    pub offset_per_z: f32,
    pub alpha: f32,
    pub window_z: f32,
    pub popout_z: f32,
    pub ambient: f32,
    /// Unit screen direction toward the light (y down): [0, -1] is
    /// straight above. Shadows fall away from it; rims light on its side.
    pub to_light: [f32; 2],
    /// Penumbra multiplier: < 1 a sharp light, > 1 a diffuse one.
    pub spread: f32,
}

impl Default for ShadowConfig {
    fn default() -> Self {
        ShadowConfig {
            blur_per_z: 24.0,
            offset_per_z: 8.0,
            alpha: 0.45,
            window_z: 1.0,
            popout_z: 1.5,
            ambient: 0.4,
            to_light: [0.0, -1.0],
            spread: 1.0,
        }
    }
}

/// glass_rim.hpp's RimStyle (the light is fixed, straight from above).
#[derive(Debug, Clone, PartialEq, Deserialize)]
#[serde(default)]
pub struct RimConfig {
    pub specular: f32,
    pub shininess: f32,
    pub back_light: f32,
    pub focus_tint: f32,
    pub lift: f32,
    pub focus_color: [f32; 3],
    pub bloom: f32,
    pub bloom_px: f32,
    pub bloom_tail: f32,
    pub bloom_back: f32,
    pub bloom_reflect: f32,
    pub bloom_all_sides: bool,
}

impl Default for RimConfig {
    fn default() -> Self {
        RimConfig {
            specular: 0.55,
            shininess: 5.0,
            back_light: 0.45,
            focus_tint: 0.45,
            lift: 0.16,
            // Theme.primary #D0BCFF
            focus_color: [0.816, 0.737, 1.0],
            bloom: 0.25,
            bloom_px: 5.0,
            bloom_tail: 0.5,
            bloom_back: 1.0,
            bloom_reflect: 1.0,
            bloom_all_sides: false,
        }
    }
}

#[derive(Debug, Clone, Deserialize)]
#[serde(default)]
pub struct KeyboardConfig {
    pub layout: String,
    pub variant: String,
    pub options: String,
    pub repeat_rate: i32,
    pub repeat_delay: i32,
}

impl Default for KeyboardConfig {
    fn default() -> Self {
        KeyboardConfig {
            layout: std::env::var("XKB_DEFAULT_LAYOUT").unwrap_or_default(),
            variant: std::env::var("XKB_DEFAULT_VARIANT").unwrap_or_default(),
            options: std::env::var("XKB_DEFAULT_OPTIONS").unwrap_or_default(),
            repeat_rate: 25,
            repeat_delay: 600,
        }
    }
}

impl KeyboardConfig {
    /// The layout and variant to compile. None set: the original's
    /// Chromebook keymap (seat.cpp), the user's own
    /// ~/.config/xkb/symbols/mychromebook "basic", when it's there: it turns
    /// the top row into the XF86 media/brightness/navigation keysyms
    /// (libxkbcommon looks in ~/.config/xkb by default).
    pub fn effective_layout(&self) -> (String, String) {
        if self.layout.is_empty() && chromebook_layout_present() {
            return ("mychromebook".into(), "basic".into());
        }
        (self.layout.clone(), self.variant.clone())
    }
}

pub fn chromebook_layout_present() -> bool {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")));
    base.is_some_and(|b| b.join("xkb/symbols/mychromebook").is_file())
}

pub fn config_path() -> PathBuf {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    let path = base.join("stillwater-core").join("config.toml");
    if !path.exists() {
        for legacy in ["myshell-core", "myshell-preview"] {
            let old = base.join(legacy).join("config.toml");
            if old.exists() {
                if let Some(parent) = path.parent() {
                    let _ = std::fs::create_dir_all(parent);
                }
                let _ = std::fs::copy(&old, &path);
                break;
            }
        }
    }
    path
}

/// The scale the Settings page last committed: one float in
/// `~/.config/stillwater/scale.conf` (copied once from `myshell/scale.conf`).
fn scale_file() -> Option<PathBuf> {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))?;
    let path = base.join("stillwater").join("scale.conf");
    if !path.exists() {
        let old = base.join("myshell").join("scale.conf");
        if old.exists() {
            if let Some(parent) = path.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            let _ = std::fs::copy(&old, &path);
        }
    }
    Some(path)
}

pub fn load_persisted_scale() -> Option<f64> {
    let text = std::fs::read_to_string(scale_file()?).ok()?;
    text.trim().parse::<f64>().ok().filter(|s| *s > 0.0)
}

pub fn save_persisted_scale(scale: f64) {
    let Some(path) = scale_file() else { return };
    if let Some(dir) = path.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    if let Err(err) = std::fs::write(&path, format!("{scale}\n")) {
        tracing::warn!("{}: {err}", path.display());
    }
}

#[derive(Debug, Clone, Default, PartialEq, serde::Serialize, serde::Deserialize)]
pub struct PersistedMonitor {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub width: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub height: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub refresh_mhz: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub transform: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub scale: Option<f64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub color_temperature_k: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub contrast_pct: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub gamma_pct: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub invert_colors: Option<bool>,
    /// Through the CRTC's colour matrix (CTM), percent: 0 grey, 100 none, 200 double.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub saturation_pct: Option<i32>,
    /// Variable refresh: "games", "always"; unset: off (vrr.rs).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub vrr: Option<String>,
    /// Tearing: "never", "games"; unset: if the game asks (tear.rs).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tearing: Option<String>,
    /// Where it is in the layout: its top-left, logical px, relative to the
    /// main output's top-left (the Settings' arrangement). Unset: in a row
    /// to the right of the others.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub x: Option<i32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub y: Option<i32>,
    /// The main output (the strip, the bars, the overview). Unset on all:
    /// the built-in panel, else the first connected.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub primary: Option<bool>,
    /// An extra output's tile limit (the plugin's; 0/unset: its default).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub max_windows: Option<u32>,
}

fn monitors_file() -> Option<PathBuf> {
    let base = std::env::var_os("XDG_CONFIG_HOME")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))?;
    Some(base.join("stillwater").join("monitors.json"))
}

pub fn load_persisted_monitors() -> std::collections::HashMap<String, PersistedMonitor> {
    let Some(path) = monitors_file() else { return Default::default() };
    let Ok(text) = std::fs::read_to_string(&path) else { return Default::default() };
    serde_json::from_str(&text).unwrap_or_default()
}

pub fn save_persisted_monitors(map: &std::collections::HashMap<String, PersistedMonitor>) {
    let Some(path) = monitors_file() else { return };
    if let Some(dir) = path.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    if let Ok(json) = serde_json::to_string_pretty(map) {
        if let Err(err) = std::fs::write(&path, json + "\n") {
            tracing::warn!("{}: {err}", path.display());
        }
    }
}

impl Config {
    pub fn load(path: Option<PathBuf>) -> Config {
        let path = path.unwrap_or_else(config_path);
        let mut cfg = match std::fs::read_to_string(&path) {
            Ok(text) => match toml::from_str::<Config>(&text) {
                Ok(c) => {
                    tracing::info!("loaded config from {}", path.display());
                    c
                }
                Err(err) => {
                    tracing::warn!("{}: {err}; using defaults", path.display());
                    Config::default()
                }
            },
            Err(_) => Config::default(),
        };
        cfg.workspaces = cfg.workspaces.clamp(1, 10);
        cfg.gaps = cfg.gaps.clamp(0, 64);
        cfg.corner_radius = cfg.corner_radius.clamp(0, 64);
        cfg
    }

    /// The live values, as the config starts them.
    pub fn tuning(&self) -> stillwater_common::ipc::Tuning {
        stillwater_common::ipc::Tuning {
            bloom_strength: self.rim.bloom,
            bloom_back: self.rim.bloom_back,
            bloom_px: self.rim.bloom_px,
            bloom_tail: self.rim.bloom_tail,
            bloom_reflect: self.rim.bloom_reflect,
            bloom_all_sides: self.rim.bloom_all_sides,
            glass_windows: self.glass_windows,
            window_opacity: self.window_opacity,
            scale: load_persisted_scale().unwrap_or(self.scale) as f32,
        }
        .clamped()
    }

    pub fn plugin_path(&self) -> Option<std::path::PathBuf> {
        let p = stillwater_common::ipc::env_var("PLUGIN").unwrap_or_else(|| self.plugin.clone());
        if p.is_empty() {
            return None;
        }
        let path = std::path::PathBuf::from(shellexpand_home(&p));
        // Absolute, so a working-directory change can't lose it.
        Some(std::fs::canonicalize(&path).unwrap_or(path))
    }

    pub fn terminal_command(&self) -> String {
        if !self.terminal.is_empty() {
            return self.terminal.clone();
        }
        for t in ["foot", "alacritty", "kitty", "wezterm", "ghostty", "gnome-terminal", "konsole", "weston-terminal", "xterm"] {
            if which(t) {
                return t.to_string();
            }
        }
        "weston-terminal".to_string()
    }
}

pub fn which(bin: &str) -> bool {
    std::env::var_os("PATH")
        .map(|paths| std::env::split_paths(&paths).any(|p| p.join(bin).is_file()))
        .unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn example_config_parses_to_the_defaults() {
        let text = include_str!("../../../data/config.example.toml");
        let cfg: Config = toml::from_str(text).expect("example config parses");
        let def = Config::default();
        assert_eq!(cfg.gaps, def.gaps);
        assert_eq!(cfg.corner_radius, def.corner_radius);
        assert_eq!(cfg.blur.passes, def.blur.passes);
        assert_eq!(cfg.shadow.blur_per_z, def.shadow.blur_per_z);
        assert_eq!(cfg.rim.bloom_px, def.rim.bloom_px);
        assert_eq!(cfg.effects, def.effects);
        assert_eq!(cfg.motion_style, def.motion_style);
        assert_eq!(cfg.workspace_axis, def.workspace_axis);
        assert_eq!(cfg.touchpad_swipe, def.touchpad_swipe);
        assert_eq!(cfg.glass_windows, def.glass_windows);
        assert_eq!(cfg.window_opacity, def.window_opacity);
    }
}

fn shellexpand_home(p: &str) -> String {
    match (p.strip_prefix("~/"), std::env::var("HOME")) {
        (Some(rest), Ok(home)) => format!("{home}/{rest}"),
        _ => p.to_string(),
    }
}
