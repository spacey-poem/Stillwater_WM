//! myshell-core: the smithay core of the MyShell compositor — the same
//! animations (motion styles and their springs), shadows (the height light
//! model), rounding, blur and glass-edge bloom. Policy and the shell's
//! interfaces live in the hot-reloaded plugin; the shell (telemetry-service)
//! is started by the plugin's supervisor, or by --shell.

mod asks;
mod backend;
mod clock;
mod config;
mod cursor;
mod desk_pictures;
mod desks;
mod dnd;
mod gestures;
mod grabs;
mod handlers;
mod image_capture;
mod input;
mod ipc;
mod key_rules;
mod layout;
mod render;
mod scene;
mod luminance;
mod output_power;
mod record;
mod osk;
mod remote_input;
mod screencopy;
mod secure_input;
mod shadow;
mod state;
mod stats;
mod sticky;
mod plugin;
mod protocols;
mod tile_drag;
mod text_field;
mod touch;
mod pen;
mod touch_areas;
mod tear;
mod users;
mod vrr;
mod watchdog;
mod crash;
mod window_apart;
mod window_input;
mod window_probe;
mod wm;

use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::UnixStream;
use std::path::PathBuf;

use smithay::reexports::calloop::EventLoop;
use smithay::reexports::wayland_server::Display;

use crate::config::Config;
use crate::state::State;

const HELP: &str = "\
stillwater-core: Stillwater's compositor

USAGE:
    stillwater-core [OPTIONS]
    stillwater-core msg <REQUEST>

OPTIONS:
    --winit              Run nested in a window (default when a display is present)
    --tty                Run on a TTY with KMS/DRM (default otherwise)
    --headless           No window or screen: drawn offscreen on the render node
                         (MYSHELL_CORE_HEADLESS=WxH, default 1280x800); for tests
    --no-shell           Don't start the --shell / shell_command one
    --shell <CMD>        A shell to start unsupervised (config `shell_command`; none
                         by default: the plugin's supervisor starts the session's)
    --config <PATH>      Config file (default ~/.config/myshell-core/config.toml)
    --plugin <PATH>      The interface layer (.so, C ABI: plugin/include/myshell/plugin.h),
                         hot-reloaded when the file changes (MYSHELL_CORE_PLUGIN)
    -c, --command <CMD>  Run a command once started (repeatable)
    -h, --help           This help

MSG REQUESTS (sent to a running compositor):
    stats [--reset]             Frame-time summary since start/last reset (JSON)
    style <glide|brisk|bouncy>  Switch the motion style
    effects <blur|shadows|rounding|bloom|animations>=<on|off>...
    tune <key>=<value>...       bloom=0-3 bloom_back=0-5 bloom_px=1-16
                                bloom_tail=0-1 glass=on|off opacity=0.1-1
                                scale=1-2 (the panel's sliders)
    swipe <dx> <dy> [fingers] [steps]
                                Play a touchpad swipe (3 fingers, 30 frames)
    spawn <command...>          Launch a program
    overview                    Toggle the overview
    workspace <n>               Switch workspace (1-based)
    windows                     List windows (JSON)
    plugin <reload|status|...>  Reload the plugin, its state, or a command for it
    quit                        Exit the compositor
    <json>                      Any raw request, e.g. '{\"type\":\"stats\"}'

KEYS (Mod = Super on a TTY, Alt or Super when nested; MYSHELL_CORE_MOD=alt|super):
    Mod+Return terminal    Mod+D/Space launcher   Mod+Q close
    Mod+F maximize         Mod+Shift+F / F11 fullscreen
    Mod+M minimize         Mod+Shift+M restore    Mod+V float/tile
    Mod+1..9 workspace     Mod+Shift+1..9 move window there
    Mod+Ctrl+Arrows, Mod+PgUp/PgDn  previous/next workspace
    Mod+Arrows/hjkl focus  Mod+Shift+Arrows swap tiles
    Mod+Tab overview       Mod+` cycle focus      Mod+S cycle motion style
    Mod+Shift+B/N/G/R/A    toggle blur/shadows/bloom(glow)/rounding/animations
    Mod+drag move (a tiled window: tile drag)    Mod+right-drag resize
    3-finger swipe: along the workspace column follows the fingers;
                    sideways scrubs the overview / opens the launcher
    Mod+Shift+E quit
";

fn main() -> anyhow::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(String::as_str) == Some("msg") {
        return msg(&args[1..]);
    }

    // Passwords typed into the polkit card, windows' pictures and the accounts' tokens are in this
    // memory: no other program of the account may read it, through ptrace, /proc/<pid>/mem or a core
    // dump. Root's /etc/stillwater/allow-core-dumps keeps it open for debugging. Programs started
    // from here are as usual (exec puts it back).
    if !std::path::Path::new("/etc/stillwater/allow-core-dumps").exists() {
        unsafe { libc::prctl(libc::PR_SET_DUMPABLE, 0, 0, 0, 0) };
    }

    // usvg warns about every attribute it skips in app icons (marker-*="none"...): only its errors.
    let filter = tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "info,usvg=error".into());
    tracing_subscriber::fmt().with_env_filter(filter).init();

    crash::start();

    let mut backend = None;
    let mut start_shell = true;
    let mut shell_cmd: Option<String> = None;
    let mut config_path: Option<PathBuf> = None;
    let mut plugin_path: Option<PathBuf> = None;
    let mut commands = Vec::new();
    let mut it = args.into_iter();
    while let Some(a) = it.next() {
        match a.as_str() {
            "--winit" => backend = Some("winit"),
            "--tty" | "--udev" => backend = Some("tty"),
            "--headless" => backend = Some("headless"),
            "--no-shell" => start_shell = false,
            "--shell" => shell_cmd = it.next(),
            "--config" => config_path = it.next().map(PathBuf::from),
            "--plugin" => plugin_path = it.next().map(PathBuf::from),
            "-c" | "--command" => commands.extend(it.next()),
            "-h" | "--help" => {
                print!("{HELP}");
                return Ok(());
            }
            other => anyhow::bail!("unknown argument {other:?} (see --help)"),
        }
    }
    let backend = backend.unwrap_or_else(|| {
        if std::env::var_os("WAYLAND_DISPLAY").is_some() || std::env::var_os("DISPLAY").is_some() {
            "winit"
        } else {
            "tty"
        }
    });

    let config = Config::load(config_path);
    let mut event_loop: EventLoop<'static, State> = EventLoop::try_new()?;
    let display: Display<State> = Display::new()?;
    let mut state = State::new(display, event_loop.handle(), event_loop.get_signal(), config);
    if let Some(p) = plugin_path {
        state.plugin.path = Some(std::fs::canonicalize(&p).unwrap_or(p));
    }

    match backend {
        "winit" => backend::winit::init(&mut event_loop, &mut state)?,
        "headless" => backend::headless::init(&mut event_loop, &mut state)?,
        _ => backend::udev::init(&mut event_loop, &mut state)?,
    }

    let socket = state.socket_name.to_string_lossy().to_string();
    tracing::info!("Wayland socket: {socket}");
    // Our children talk to us; the nested host's display is not theirs.
    std::env::set_var("WAYLAND_DISPLAY", &socket);
    std::env::set_var(stillwater_common::ipc::SOCKET_ENV, state.ipc.path());
    // X11 before the plugin: what it starts at once (files-neo's service, the shell) and
    // everything those launch need DISPLAY, or X11-only apps (many AppImages) can't open.
    std::env::remove_var("DISPLAY");
    // (Not as the display manager: each person has their own.)
    if state.config.xwayland && !users::display() {
        start_xwayland_satellite();
    }
    // Before the shell: its globals and sockets are there when it looks.
    state.plugin_start();
    // What the session's autostart waits on and tears down with (the
    // original compositor's variable).
    std::env::set_var("MYSHELL_COMPOSITOR_PID", std::process::id().to_string());
    // MyShellCore for what only this session has (myshellcore-portals.conf: files-neo's file
    // picker; OnlyShowIn=MyShellCore entries; myshellcore-mimeapps.list), then the original's
    // name for everything shared with the wlroots session (myshell-portals.conf as a fallback,
    // OnlyShowIn=MyShell). The session script sets the same (data/myshell-core-session).
    std::env::set_var("XDG_CURRENT_DESKTOP", "MyShellCore:MyShell");
    std::env::set_var("XDG_SESSION_TYPE", "wayland");

    let shell = shell_cmd.or_else(|| Some(state.config.shell_command.clone()).filter(|s| !s.trim().is_empty()));
    if let Some(shell) = shell.filter(|_| start_shell) {
        match state.spawn_child(&shell) {
            Some(child) => {
                tracing::info!("shell: {shell}");
                state.shell_child = Some(child);
            }
            None => tracing::warn!("could not start the shell ({shell})"),
        }
    }
    for c in state.config.autostart.clone().iter().chain(commands.iter()) {
        state.spawn(c);
    }

    watchdog::start(&event_loop.handle());
    event_loop.run(None, &mut state, |state| state.on_loop_iteration())?;

    state.every_desk(|s| s.plugin_shutdown());

    if let Some(mut child) = state.shell_child.take() {
        let _ = child.kill();
        let _ = child.wait();
    }
    state.ipc.cleanup();
    Ok(())
}

/// X11 apps through xwayland-satellite, when installed.
fn start_xwayland_satellite() {
    if !config::which("xwayland-satellite") {
        return;
    }
    let n = (1..64).find(|n| {
        !std::path::Path::new(&format!("/tmp/.X11-unix/X{n}")).exists() && !std::path::Path::new(&format!("/tmp/.X{n}-lock")).exists()
    });
    let Some(n) = n else { return };
    let x_display = format!(":{n}");
    match std::process::Command::new("xwayland-satellite").arg(&x_display).spawn() {
        Ok(_) => {
            tracing::info!("xwayland-satellite on {x_display}");
            std::env::set_var("DISPLAY", &x_display);
        }
        Err(err) => tracing::warn!("xwayland-satellite: {err}"),
    }
}

/// `msg output ...`'s request; None: not understood.
fn output_request(args: &[String]) -> Option<stillwater_common::ipc::Request> {
    use stillwater_common::ipc::Request;
    match args.first()?.as_str() {
        "create" => {
            let (size, hz) = match args.get(1)?.split_once('@') {
                Some((size, hz)) => (size, hz.parse::<f64>().ok()?),
                None => (args[1].as_str(), 0.0),
            };
            let (w, h) = size.split_once('x')?;
            // The scale may be left out: a name isn't a number.
            let scale = args.get(2).and_then(|s| s.parse::<f64>().ok());
            let name = args.get(if scale.is_some() { 3 } else { 2 }).cloned().unwrap_or_default();
            Some(Request::CreateVirtualOutput { name, width: w.parse().ok()?, height: h.parse().ok()?, refresh_mhz: (hz * 1000.0).round() as i32, scale })
        }
        "remove" => Some(Request::RemoveVirtualOutput { name: args.get(1)?.clone() }),
        _ => None,
    }
}

/// `myshell-core msg ...`: one request to the running compositor.
fn msg(args: &[String]) -> anyhow::Result<()> {
    use stillwater_common::ipc::{Effects, Request, Tuning};
    use stillwater_common::motion::Style;
    let path = stillwater_common::ipc::client_socket_path().ok_or_else(|| anyhow::anyhow!("no compositor: set WAYLAND_DISPLAY or MYSHELL_CORE_SOCKET"))?;
    let mut stream = UnixStream::connect(&path).map_err(|e| anyhow::anyhow!("{}: {e}", path.display()))?;
    let first = args.first().map(String::as_str).unwrap_or("stats");
    let mut subscribe_effects = false;
    let req: Request = match first {
        "stats" => Request::Stats { reset: args.get(1).map(String::as_str) == Some("--reset") },
        "commits" => Request::Commits { reset: args.get(1).map(String::as_str) == Some("--reset") },
        "style" => Request::SetMotionStyle {
            style: args.get(1).and_then(|s| Style::from_name(s)).ok_or_else(|| anyhow::anyhow!("style: glide, brisk or bouncy"))?,
        },
        "spawn" => Request::Spawn { command: args[1..].join(" ") },
        "overview" => Request::ToggleOverview,
        "activity" => Request::Activity,
        "backlight" => match (args.get(1), args.get(2), args.get(3).and_then(|v| v.parse().ok())) {
            (Some(subsystem), Some(name), Some(value)) => Request::Backlight { subsystem: subsystem.clone(), name: name.clone(), value },
            _ => anyhow::bail!("backlight backlight|leds <name in /sys/class> <raw level>"),
        },
        "workspace" => Request::SetWorkspace { index: args.get(1).and_then(|s| s.parse::<usize>().ok()).unwrap_or(1).saturating_sub(1) },
        "quit" => Request::Quit,
        "windows" => Request::Subscribe,
        "outputs" => Request::GetMonitors,
        // output create WxH[@Hz] [scale] [name]: a monitor with no screen;
        // output remove <name>.
        "output" => output_request(&args[1..]).ok_or_else(|| anyhow::anyhow!("output create WxH[@Hz] [scale] [name] | output remove <name>"))?,
        "plugin" => Request::Plugin { command: args[1..].join(" ") },
        // damage-overlay [on|off]: the windows layer's damage tracker drawn over the screen.
        "damage-overlay" => Request::DebugOverlay { windows_damage: Some(args.get(1).map(String::as_str) != Some("off")), blur_boxes: None },
        // blur-boxes [on|off]: the regions the blurs cache, and where they were redone.
        "blur-boxes" => Request::DebugOverlay { windows_damage: None, blur_boxes: Some(args.get(1).map(String::as_str) != Some("off")) },
        // blur-trace [secs]: record the blur functions' calls (default 3 s);
        // blur-trace result: the last trace (JSON).
        "blur-trace" if args.get(1).map(String::as_str) == Some("result") => Request::BlurTraceResult,
        "blur-trace" => Request::BlurTrace { secs: args.get(1).and_then(|s| s.parse().ok()).unwrap_or(3.0) },
        "swipe" => {
            let num = |i: usize, def: f64| args.get(i).and_then(|s| s.parse::<f64>().ok()).unwrap_or(def);
            Request::Swipe { dx: num(1, 0.0), dy: num(2, 0.0), fingers: num(3, 3.0) as u32, steps: num(4, 30.0) as u32 }
        }
        "axis" => {
            // axis <dy> [v120] [wheel|finger]: a scroll, to the plugin only.
            let dy = args.get(1).and_then(|s| s.parse::<f64>().ok()).ok_or_else(|| anyhow::anyhow!("axis <dy> [v120] [wheel|finger]"))?;
            let v120 = args.get(2).and_then(|s| s.parse::<i32>().ok()).unwrap_or(0);
            Request::PluginAxis { dy, v120, source: if args.get(3).map(String::as_str) == Some("finger") { 1 } else { 0 } }
        }
        "key" => {
            // key <keysym hex|dec> [mods] [press|release]: to the plugin only.
            let parse = |s: &str| s.strip_prefix("0x").map_or_else(|| s.parse::<u32>().ok(), |h| u32::from_str_radix(h, 16).ok());
            let keysym = args.get(1).and_then(|s| parse(s)).ok_or_else(|| anyhow::anyhow!("key <keysym> [mods] [press|release]"))?;
            let mods = args.get(2).and_then(|s| parse(s)).unwrap_or(0);
            Request::PluginKey { keysym, mods, pressed: args.get(3).map(String::as_str) != Some("release") }
        }
        "testkey" => {
            // testkey <evdev code> [press|release]: real input past the bindings
            // (both when neither is given), for testing.
            let code = args.get(1).and_then(|s| s.parse::<u32>().ok()).ok_or_else(|| anyhow::anyhow!("testkey <evdev code> [press|release]"))?;
            match args.get(2).map(String::as_str) {
                Some("press") => Request::TestKey { code, pressed: true },
                Some("release") => Request::TestKey { code, pressed: false },
                _ => {
                    let mut s = UnixStream::connect(&path)?;
                    s.write_all(stillwater_common::ipc::encode(&Request::TestKey { code, pressed: true }).as_bytes())?;
                    BufReader::new(s).read_line(&mut String::new())?;  // the press is in before the release
                    Request::TestKey { code, pressed: false }
                }
            }
        }
        "realkey" => {
            // realkey <evdev code> [press|release]: as a keyboard's key, the whole way
            // (Caps Lock's role, sticky modifiers, the plugin, the bindings); both when neither.
            let code = args.get(1).and_then(|s| s.parse::<u32>().ok()).ok_or_else(|| anyhow::anyhow!("realkey <evdev code> [press|release|uinput-press|uinput-release]"))?;
            match args.get(2).map(String::as_str) {
                Some("press") => Request::RealKey { code, pressed: true, made_up: false },
                Some("release") => Request::RealKey { code, pressed: false, made_up: false },
                // As from a /dev/uinput device: refused while a card has the keyboard.
                Some("uinput-press") => Request::RealKey { code, pressed: true, made_up: true },
                Some("uinput-release") => Request::RealKey { code, pressed: false, made_up: true },
                _ => {
                    let mut s = UnixStream::connect(&path)?;
                    s.write_all(stillwater_common::ipc::encode(&Request::RealKey { code, pressed: true, made_up: false }).as_bytes())?;
                    BufReader::new(s).read_line(&mut String::new())?;
                    Request::RealKey { code, pressed: false, made_up: false }
                }
            }
        }
        "touch" => {
            // touch <down|move|up|cancel> [id] [x] [y]: a finger, for testing.
            let num = |i: usize| args.get(i).and_then(|s| s.parse::<f64>().ok()).unwrap_or(0.0);
            Request::TestTouch { what: args.get(1).cloned().unwrap_or_default(), id: num(2) as u32, x: num(3), y: num(4) }
        }
        "fold" => Request::TestFold { what: args.get(1).cloned().unwrap_or_default() },
        "pen" => {
            // pen <move|down|up|press|release|gone> [x] [y] [pressure] [button code] [eraser], for testing.
            let num = |i: usize| args.get(i).and_then(|s| s.parse::<f64>().ok()).unwrap_or(0.0);
            Request::TestPen { what: args.get(1).cloned().unwrap_or_default(), x: num(2), y: num(3), pressure: num(4), code: num(5) as u32, eraser: args.get(6).is_some() }
        }
        "pointer" => {
            // pointer <x> <y> [press|release [right]]: real input, for testing.
            let num = |i: usize| args.get(i).and_then(|s| s.parse::<f64>().ok()).ok_or_else(|| anyhow::anyhow!("pointer <x> <y> [press|release]"));
            let button = match args.get(3).map(String::as_str) {
                Some("press") => Some(true),
                Some("release") => Some(false),
                _ => None,
            };
            Request::TestPointer { x: num(1)?, y: num(2)?, button, right: args.get(4).map(String::as_str) == Some("right") }
        }
        "effects" | "tune" => {
            subscribe_effects = true;
            Request::Subscribe
        }
        raw => serde_json::from_str(raw)?,
    };
    let mut reader = BufReader::new(stream.try_clone()?);
    stream.write_all(stillwater_common::ipc::encode(&req).as_bytes())?;
    if subscribe_effects {
        // Read the current settings, change what was asked, send them back.
        let (mut effects, mut tuning) = (Effects::default(), Tuning::default());
        let mut line = String::new();
        while reader.read_line(&mut line)? > 0 {
            if let Ok(stillwater_common::ipc::Event::Config { effects: e, tuning: t, .. }) = serde_json::from_str(line.trim()) {
                (effects, tuning) = (e, t);
                break;
            }
            line.clear();
        }
        if first == "tune" {
            for a in &args[1..] {
                let (k, v) = a.split_once('=').ok_or_else(|| anyhow::anyhow!("tune: key=value"))?;
                let num = || v.parse::<f32>().map_err(|_| anyhow::anyhow!("{k}: not a number: {v}"));
                match k {
                    "bloom" => tuning.bloom_strength = num()?,
                    "bloom_back" => tuning.bloom_back = num()?,
                    "bloom_px" => tuning.bloom_px = num()?,
                    "bloom_tail" => tuning.bloom_tail = num()?,
                    "bloom_reflect" => tuning.bloom_reflect = num()?,
                    "bloom_all_sides" => tuning.bloom_all_sides = matches!(v, "on" | "1" | "true" | "yes"),
                    "glass" => tuning.glass_windows = matches!(v, "on" | "1" | "true" | "yes"),
                    "opacity" => tuning.window_opacity = num()?,
                    "scale" => tuning.scale = num()?,
                    other => anyhow::bail!("unknown setting {other}"),
                }
            }
            let tuning = tuning.clamped();
            stream.write_all(stillwater_common::ipc::encode(&Request::SetTuning { tuning }).as_bytes())?;
            println!("{}", serde_json::to_string(&tuning)?);
            return Ok(());
        }
        for a in &args[1..] {
            let (k, v) = a.split_once('=').unwrap_or((a, "on"));
            let on = matches!(v, "on" | "1" | "true" | "yes");
            match k {
                "blur" => effects.blur = on,
                "shadows" => effects.shadows = on,
                "rounding" => effects.rounding = on,
                "bloom" => effects.bloom = on,
                "animations" => effects.animations = on,
                other => anyhow::bail!("unknown effect {other}"),
            }
        }
        stream.write_all(stillwater_common::ipc::encode(&Request::SetEffects { effects }).as_bytes())?;
        println!("{}", serde_json::to_string(&effects)?);
        return Ok(());
    }
    let mut line = String::new();
    while reader.read_line(&mut line)? > 0 {
        let text = line.trim();
        if first == "windows" {
            if let Ok(stillwater_common::ipc::Event::Windows { windows }) = serde_json::from_str(text) {
                println!("{}", serde_json::to_string_pretty(&windows)?);
                return Ok(());
            }
        } else if let Ok(stillwater_common::ipc::Event::Text { text }) = serde_json::from_str(text) {
            println!("{text}");
            return Ok(());
        } else {
            println!("{text}");
            return Ok(());
        }
        line.clear();
    }
    Ok(())
}
