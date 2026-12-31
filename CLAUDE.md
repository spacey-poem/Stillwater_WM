# Stillwater: working notes

This folder is a project root of its own: open it directly. It builds, installs and tests with
nothing outside it. Names left from before ("MyShell", `myshell-*`, `MYSHELL_*`, `myshell-wm.sock`) are still
real wherever they stand in code. The project it grew out of, `~/Workspace/qtwayland_compositor` ("the MyShell
repo" below), is only a reference for how the original behaved: nothing here uses it, so never change it for this one.

## graphify

This project has its own knowledge graph at graphify-out/ (gitignored;
rebuild with `graphify update .`).

- When graphify-out/graph.json exists, run `graphify query "<question>"`
  before your first grep, search or source-file read for a codebase
  question, and put this rule in every subagent prompt that explores code.
  Read raw files only for lines the graph or an earlier read already
  located. Use `graphify path "<A>" "<B>"` for relationships and
  `graphify explain "<concept>"` for focused concepts.
- Read graphify-out/GRAPH_REPORT.md only for broad architecture review or
  when query/path/explain do not surface enough context.
- After modifying code, run `graphify update .` (AST-only, no API cost).
- vendor/smithay dominates the graph; narrow queries to crates/ or plugin/
  names when results drift into smithay.

## Outside this project

Nothing is needed from there. Everything the session runs is built and installed from here:
- `./install.sh`: the core, the go-between, the plugin, the lock, the agent, settingsd, Settings, files-neo,
  the session script and its setup (`data/stillwater-autostart`). It builds and stages (`build/install-tree`, or `--stage DIR`) with a
  manifest, then `scripts/install-tree.sh` installs the stage (changed files only, stale ones
  removed, the plugin last); that script is also a release tarball's `install.sh`.
- `./install.sh` also brings the root services up to date (`system/services-current.sh`: staged, compared, sudo only for one that
  changed): userswitch, storage and net always, others where installed. Storage's sign-in unlock (PAM) comes on with it unless `pam off`.
- `system/install.sh` (or `./install.sh --system`): the machine's root services, each in its
  own folder with its own `install.sh`: `userswitch` (myshell-userswitchd: sign-in, sessions,
  the greeter's power menu; its PAM file, units and the person-session script), `charge-limit`,
  `net` (the network broker, below), `fan`, `memory`, `tuned`, `netmon` (eBPF daemon), `scaphandre`, `storage`, `wasm-compiler` (compiles apps' WASM ahead of
  time: docs/plugins.md "Compiled plugins"), `input` (udev: /dev/uhid root's only; `stillwater-system-setup keyboards on|off`,
  off as shipped, keeps every keyboard from programs that read the device; test: `system/input/test.sh`). Each script stages its
  files (`system/lib.sh`: `PREFIX`, `DESTDIR`, a manifest per service) and
  `system/setup.sh` (installed as `stillwater-system-setup`) turns them on: units in
  `$PREFIX/lib/systemd/system`, PAM through authselect / pam-auth-update, never another
  package's file. The C++ daemons build with `cmake -S system -B build/system`.
Change these here, never in the MyShell repo (its copies are stale).

Left over: the old Qt shell is gone from this repository. `data/stillwater-session` still starts a `telemetry-service`
found on the PATH with `shell=on` in core-session.conf, and the plugin's supervisor (`policy/supervisor.cpp`) still knows it;
as shipped the plugin is the whole UI. Its file locations (`TelemetryService.conf`,
`~/.local/share/MyShell/TelemetryService`) are still where the plugin keeps people's settings.
The protocol XMLs in `protocols/` are this project's own.

## The core

`stillwater-core` is the compositor, on smithay. The session (`data/stillwater-session`, installed by `install.sh` with
the plugin and the session entry) runs it with the interface layer, `plugin/stillwater`, as shipped in a process of
its own (below, "Split interface"). The split, the **plugin method**:

| Layer | Language | Rebuilt when | Owns |
|---|---|---|---|
| Compositor (`crates/compositor`) | Rust, smithay | rarely: only when the ABI lacks something | Wayland display and every client object, rendering, effects, animations, generic scene items (no roles; dwindle tiling only as the no-plugin fallback), input, sockets and their connections, protocol objects, child processes |
| Interface layer (`plugin/`) | C/C++, a `.so` | constantly: **hot-reloaded** | policy and the interfaces the shell negotiates: the `myshell-wm.sock` line protocol, the semantics of custom Wayland protocols, key bindings, window rules |
| What it draws with (`libs/`) | C++, Skia | with the interface layer and the apps | `libs/ui`: the kit the apps and the shell share; `libs/shell_ui`: the bars, popouts, launcher, desktop, prompts and capture tools, the shell's alone; `libs/services`: apps, launches, notifications, the system's state |
| Programs (`tools/`, `packages/`, `system/`) | C++, Rust to WASM | on their own | Files, Settings, the app host, the lock, settingsd; plugin packages; root's services |

The user is a C/C++ developer and does not write Rust by hand. Put new
behaviour in the plugin. Change Rust only when the plugin cannot do
something through `plugin.h`. Then extend the ABI (below), keep the change
small and explain it in C/C++ terms.

## Where things are

- `plugin/include/stillwater/plugin.h`: **the contract** (C ABI). Read it first:
  every host function and module callback, plus the reload rules.
- `plugin/include/stillwater/plugin.hpp`: C++ base class `stillwater::Plugin`. It has
  virtual hooks, a `World` mirror (windows, layers, workspaces, output) that is
  updated before each hook runs, `Host` with C++ types, `Args` for reading
  request arguments, `arg::` builders for events, exception guards and
  `STILLWATER_PLUGIN(Class)`.
- UI code: `libs/ui` is the kit (`ui/kit/*`, `ui/skia_gpu.*`, the theme, thumbnails, accessibility), for apps and shell
  alike; `libs/shell_ui` is what only the interface layer draws, a static library a folder (`shell_ui/base bar popouts
  launcher desktop prompts capture video`; its CMakeLists.txt says which may use which). The kit never includes shell_ui
  and names the C++ `Host` only forward. Both are in namespace `stillwater::ui`. New shell UI goes in its group there;
  what an app needs too goes in the kit.
- `plugin/starter/`: the template interface layer (CMake). It shows one of each:
  - a socket (HELLO, GET_WINDOWS in the original JSON format, window commands);
  - a bridged protocol (`zmyshell_layer_shadow_manager_v1` mapped to layer styles);
  - a key binding (Mod+F5 reloads);
  - a stash;
  - `msg plugin` commands.
- Bar styles: `plugin/include/stillwater/bar_style.hpp` (internal), `plugin/stillwater/styles/`
  (registry: the four built-ins; no `.so` is loaded for a style or a widget), `glue/bar_style_glue.cpp`
  (which style is in force; it keeps `settings_.shellLayout`/`sideStyle`/`barEdge` in step, so
  `topBarLayout()` and friends treat an installed style as its family). Plugins' (WASM) styles join the registry as `ext-<pkg>-<style>`
  (`ext/ext_bar.*`, `barStylesFromPlugins` in glue/ext_glue.cpp: the fallback to the built-in).
  A third party's style is sealed (docs/plugins.md "Sealed bars"): it paints only the look of a 43-64 px bottom
  bar, the host lays out and draws start | apps | status, shortcuts, clock | notifications over it; it is told the
  system's telemetry (status items' `name=value` labels) and may give an icon pack for the status icons and the bell
  (`sealed.statusIcons`), never for shortcuts. With `"layout": true` it places the host's slots itself (WIT `bar-layout`:
  opaque handles, kinds, groups, flags; any edge, axis, scrolling; `WasmBarView::layoutOp`, docs/plugins.md "Laid-out bars");
  with `"drawsContent": true` and `desktop.read` it draws the slots' content too (`looks`, `draw-slot`; Tidebar, `packages/tidebar`, all egui:
  docs/plugins.md "Bars that draw their content"); with `"popouts"` its popouts, launcher, notifications and menus as well (`sdk/wit/system.wit`,
  `ext/ext_system.*`, `glue/system_glue.cpp`, `glue/bar_menu_glue.cpp`; acts only as the answer to input: "Bars that draw their popouts"); with `"windowMotion"` and
  `windows.animate` its windows' minimize and restore (WIT `window-motion`, `WasmBarView::flight*`, `flightStart` in roles/window_motion.cpp: the
  picture can be bent, never read; "Bars that animate windows"), its popouts' opening and closing with `"popoutMotion"` (the clipboard card and app popout windows from bar buttons too: `Host::pour`; a widget's `"motion": "host"|"none"` overrides), and the core's glass in a declared outline (`draw-glass`). A third party's package sees the desktop
  (`desktop.read`, once `wm.read`) or has a way out (net, files, notify, an app part...), never both: `plugins::classConflict` refuses it
  everywhere, `plugins::confined` ones get the real theme and, in a laid-out bar, app ids and titles; open-url refused (docs/plugins.md
  "Connected and confined packages", "Confined bars"). Feeds go one way, connected -> confined (`"publishes": ["weather"]`,
  `feeds.read`; sdk/wit/feeds.wit, `cbFeeds`, schemas in libs/plugins/plugins/feeds.cpp; docs/plugins.md "Feeds");
  an app part runs as a service (`"background"`, `stillwater-app --service`, `ext/ext_background.*`) and publishes into
  `$XDG_RUNTIME_DIR/stillwater/feeds/<pkg>.json` (docs/plugins.md "Background apps");
  granted plugin folders refuse hidden names (`hiddenRel`, tools/app-host/folders.cpp). Bar widgets with `"shareWithBars": true`
  publish one-way snapshots (`bar-widget-host.publish`) into confined bars' widget slots, whose size the host fixes
  (docs/plugins.md "Bar widgets in a confined bar"; sample sdk/examples/bar-feed). A sealed style may paint the launcher's
  backdrop and widget outlines (`sealed.frames`; `bar-layout.painting`; libs/ui `shell_ui/base/frame_style.*`: recorded with the bar,
  never on opening; popouts/cards nine-sliced from one canonical size; docs/plugins.md "Frames: the launcher and widget outlines"). Every other non-system package's theme is blinded (a reference palette; `draw::unblind` on the paint canvas only).
- The built-in bars' right end: which status icons show, their glyphs and order, the recording pill and the bell are `plugin/stillwater/parts/bar_right.*`
  (`statusIcon_<id>` = always|needed|hidden in `[TopBar]`, `launcher::statusItems()`; Settings > Desktop > Status icons). The Control menu (`libs/shell_ui/shell_ui/bar/control_popout.*`,
  glue `control_glue.cpp`) has a tab and a button per item, hidden icon or not, and opens in one place whichever icon asked; its Switch user is the power menu's (`switchScreen`,
  only where `canSwitchScreen()`). Shortcuts are their own popout at the ⋯ button (`shortcuts_popout.*`, `parts/shortcuts_part.hpp`; the pin on a tile pins it, a right click is a
  long press). A plugin's bar gets the full status list as before (`builtinBar()` tells). The animated glyphs (`libs/ui/ui/kit/state_glyph.*`, `lottie_state_glyphs.cpp`) come from
  the user's Lottie files through `scripts/import-glyphs.py`: change them there, never by hand; Wi-Fi rests only at full, half and lowest. The buttons' glyphs (settings, lock, power, switch user) play once when the pointer comes onto the region whose id is the glyph's `key`;
  the display's is a sun or moon by the theme (orange: warm light); Bluetooth's waves run while it scans, the eye while it is visible. Tests: `bar_right_test`, `state_glyph_test`, `scripts/probe/bar_control.sh`.
- Over a covering window the bar comes out with the popout, as one piece, and goes only once that has gone back in. The built-in bars slide by the interface's own frames (`BarSlide`, bar/bar_slide.hpp; `slideFrame()` in
  `Interface::onFrame`, before the sheets'): the whole node goes, nothing is painted for it. A `hero::Sheet` that opens out of a bar still on its way is as far off its place as the bar is (`rides_`, `hero::Gate::slid`), so what it declares
  in its canvas's px stays as it is. A popout beside the islands (the water), the top bar's palette and a plugin's bar (the core moves that) still wait for the bar: `Launch::key`, `BarView::out(key)`
  (`hero::Gate`, base/hero.hpp; 1.2 s at most). What is open from the bar is `BarModel::hanging`. A popout's Launch comes from `BarView::launch(key)`, never made by hand; a new popout goes into `hanging` (topbar_glue.cpp).
  A popout is painted until its canvas has gone: what it shows is not to be emptied when `isOpen()` turns false (`controlFill`). A finger draws a hidden bar out of its edge: `BarView::touchEdge/touchDrag`, told to the core by
  `barTouchSync` (ABI `touch_edges`, gesture `MS_GESTURE_EDGE`; `Hand::from_edge` in touch.rs: over any app, 6 px inward); it then stays until something else is touched (`pinned_`).
  Tests: `scripts/probe/maximized_motion.sh`, `ONLY=edge scripts/probe/touch.sh`.
- Tray icons, every bar's (a plugin's too): `ui::drawTrayIcon` (`libs/shell_ui/shell_ui/bar/tray_icon.*`), never `trayIconImage` straight. One that is lost on its ground (mean luminance of
  what is opaque in it, unless a quarter of it stands out) comes on a plate of the theme's primary; the ground goes by the ink used there (`darkBehind`), not by dark or light mode
  (Mac-like's strip is white on the wallpaper in both). Bars are told which slots they are by `bar-layout.tray-icons`. Tests: `tray_icon_test`, `scripts/probe/tray_icons.sh`.
- The islands (`SideBar::islands()`): the clock with the bell under it; status icons one to a row, a divider, the Control button; what plays as its cover and a line
  (`drawMediaCover`); the dock with the bottom bar's marks on its clear glass; the shortcuts in an island of their own over the start tile (`Frame::shortcuts`, `anchor("shortcuts")`).
  An app icon's size is `settings_.islandIcon` (20-44 px, 32 as shipped; GET/SET_ISLAND_ICON, `island_icon.conf`, Settings > Desktop > Bar > App icon size) and the column goes by it
  (`effectiveDockWidth`: 46 px up to 32, then wider), not by the Breadth. Where the dock doesn't fit, `foldFor()` puts pinned shortcuts into the more button one by one, then everything
  in one island two to a row; only then does the dock scroll. The side bar is the same order and code on one surface (`rowsOf()`: two buttons to a row while there's width), its icons
  `settings_.sideIcon` (28-64 px, 42; GET/SET_SIDE_ICON, `side_icon.conf`), the bar 12 px more; Breadth (`dockWidth`) is the bottom bar's only.
  Test: `scripts/probe/islands.sh` (DARK=1, ONLY="tall short crowd big side sideshort").
- An app icon's right-click menu: a card over the icon (`libs/shell_ui/shell_ui/bar/icon_menu.*`, `parts/icon_menu_part.hpp`, `glue/icon_menu_glue.cpp`) on every bar but the islands, whose
  menu grows out of the dock (`SideBar::dockMenuRequested`); what is in both is `shell_ui/bar/dock_menu.*`. It goes when `targetRect(its key)` does. Cards hanging from the bar close with
  `barCardsClose()`, everything with `barPopoutsClose()`. Every `SideBar` look (bottom bar, islands, side bar) marks apps the same way: the wells are the status icons' grounds, no dots: the
  app in front on a raised tile, minimized small and faint; the desktop glyph (`StateGlyph::Desktop`, its `newItem` badge unused); one line of what plays
  (`drawMediaWide`, `parts/media_line.hpp`: position and its timer). Test: `scripts/probe/bar_apps.sh` (DARK=1, ONLY="bottom top side islands").
- The launcher (`libs/shell_ui/shell_ui/launcher/start_panel.*`): nine places (`AppCatalog::shown`, `arrangeShown` in services/apps.cpp): pins on tiles, then what it picked, bare, captioned "Frequent"
  (tertiary) or "New" (primary); a pin in a cell's corner on hover (`togglePin`); an app's menu is a card at the pointer with the desktop menu's motion (`drawMenu`, `kit/menu_motion.hpp`).
  Its size is `frame_style.hpp`'s (plugins paint its backdrop). `msg plugin skiabar state` lists the places. Test: `scripts/probe/launcher.sh` (DARK=1, ONLY="bottom top side").
- Environment variables that add plugin load paths (`STILLWATER_SYSTEM_PLUGINS`, `STILLWATER_PREINSTALLED_PLUGINS`, `STILLWATER_WASM_LIB`,
  `STILLWATER_SETTINGS_PLUGINS`) work only in a build configured with
  `-DMYSHELL_DEV_OVERRIDES=ON` (`cmake/DevOverrides.cmake`): the probes' `build/` needs it, install.sh forces it off.
- The first start: `data/stillwater-first-run` (run by stillwater-session and myshell-user-session.sh) gives an account
  with no TelemetryService.conf the look in `data/defaults/` (theme, glass, lens, shadows, bloom, the bar's pins and
  layout) and the system's 12/24 h clock; an account that has the file is left alone. The compiled defaults
  (`appearanceRead`, the Settings app's `AppearanceConfig`) are only for keys missing from the file: change the shipped
  look in `data/defaults/`. Time zone: settingsd's `svc/timezone.cpp` (only when timedated has none or UTC: a GeoIP
  lookup, then set or a card; asked once, `$XDG_STATE_HOME/stillwater/timezone-asked`).
  Tests: `tools/settingsd/tests/timezone.py`, `scripts/probe/first_start.sh`.
- Brightness, every monitor: `libs/display/display/monitor_brightness.*` (a percent per output; a worker
  thread, coalesced writes), `ddc.*` (DDC/CI over /dev/i2c-*, VCP 0x10, no ddcutil; connector -> bus via
  sysfs, EDID match as the fallback), `plugin/stillwater/glue/brightness_glue.cpp` (GET_BRIGHTNESS,
  SET_MONITOR_BRIGHTNESS, `msg plugin brightness`; the panel through adaptive brightness or
  screen-backlight). The brightness keys and the bar's wheel step the main monitor, whichever kind (the
  OSD is the main monitor's only). Settings > System > Display > Brightness. Root side: `system/ddc` (i2c-dev at
  boot, a uaccess udev rule for the display adapters' buses). Tests: `ddc_test`, `scripts/probe/brightness.sh`
  (`MYSHELL_DDC_FAKE=DIR`, `MYSHELL_BRIGHTNESS_INTERNAL=<output>` stand in for hardware).
- The volume and brightness OSD (`libs/shell_ui/shell_ui/prompts/builtin_display_osd.*`, `builtinOsdSync` in glue/topbar_glue.cpp): centred at the main monitor's bottom,
  one card at a time, as shipped; `[Osd] alignToKeys` in TelemetryService.conf (Settings > Desktop > On-screen display, off) puts each card above a
  Chromebook's keys, on the built-in panel only, and only then is there an alignment preview (off until asked for). Test: `scripts/probe/osd.sh`.
- Sticky modifiers, Shift's double tap, the Caps Lock key (Settings > Keyboard > Typing): the core holds a lone-tapped
  modifier's release back until the next key/click/timeout (`crates/compositor/src/sticky.rs`, a pure state machine with
  tests; wired in `key_input` in input.rs, which also maps the Caps key; `key_deliver` is the old path). ABI: `ms_host.key_modes`
  (ms_key_modes), `ms_module.key_gesture` (MS_KEY_LATCHED / DOUBLE_TAP / CAPS). Plugin: input.conf `sticky_keys sticky_ms
  shift_caps caps_key` → `pushInput`; `onKeyGesture` in policy/keys.cpp (Super double tap or the Caps key → `launcherToggle`;
  the single-tap launcher is off while sticky is on); the pill is `libs/shell_ui/shell_ui/prompts/modifier_hint.*`, `msg plugin modhint`.
  Test: `scripts/probe/sticky_keys.sh` (`build/probe/key_probe` logs what a client gets; `msg realkey <evdev>` is a key the
  whole way, unlike `testkey`). In games they stand aside (`policy/game_keys.cpp`, input.conf `games_keys_off`): the
  person's list (game_apps.conf, GET_GAME_KEYS / SET_GAME_APPS), window flags MS_WIN_KEYS_INHIBIT / MS_WIN_POINTER_LOCKED
  (a lock counts until the focus leaves), Steam/Proton/GameMode environment markers (X11 windows by their real pid),
  `steam_app_<id>`, gamescope, `Categories=Game`; plain Wine is no game. The core itself skips sticky keys while the focused
  window holds shortcuts-inhibit. Test: `scripts/probe/game_keys.sh` (key_probe's PROBE_APP_ID / PROBE_INHIBIT / PROBE_LOCK).
  Stores/launchers are no games (`isGameStore`, a `Game;PackageManager;` entry); an environment marker counts only for an
  app whose desktop entry, if any, is a Game (a browser opened from a game inherits it).
- The game workspace (`roles/game_workspace.cpp`, input.conf `game_workspace`, Settings > Keyboard > Typing): fixed number
  11 (`util::kGameWorkspace`), the strip's very last, Super+- (Super+` is home, 0). A window `gamePlaceReason` calls a game (the
  list, Steam/Proton, gamescope, GameMode, a Game entry; not keyboard holds or pointer locks) goes there; the newest wins
  (other processes' windows go out to the strip); nothing else opens there (`reservedAgainst`); no Super+Shift+-; it goes
  as soon as it's empty. Game mode (the focused window such a game): `ms_key_modes.game`, the core sends every key to the
  plugin then the game (no core bindings but VT, no sentence gestures, shortcut-inhibit too); the plugin takes only
  Super+1..0/`/- and the hardware controls (`gameModeKey`). Test: `scripts/probe/game_workspace.sh`. Reserved numbered
  workspaces (only their assigned apps open there): `workspace_reserved.json`, GET/SET_WORKSPACE_RESERVED,
  `scripts/probe/reserved_workspaces.sh`.
- The strip's order: home | dynamic | numbered | maximized and full screen, a workspace each, newest last (`soloShown_`) | the game workspace | the agent's (12, `roles/agent_workspace.cpp`: only while it works, Super+=; its window can't leave, nothing else gets in: ask `agentBars`; test `ONLY=room scripts/probe/web_agent.sh`). `roles/solo_workspaces.cpp` (its head comment has the rules):
  a tiled window that is maximized or full screen moves there with the view (`soloMoveIn`), back it goes into its very tile if the others there haven't moved, else placed as a new one, else (another window
  was added, no room) onto a workspace of its own beside it (`soloBack`). Not: floating windows, PiP, extra monitors, a game on its workspace. A new dynamic workspace is `insertWorkspace` (or `insertFor(w)`, which asks if it
  covers), never an index past `firstFixed()`; numbers are `fixedOf`/`fixedIndex`. A workspace in view that loses its last window hands the view to the window used last (`focusOrder_`, Alt+Tab's; the first of them on the strip), else to what is beside it (`cleanupWorkspaces`); an empty numbered one stays. On its way there and back (`soloFly`) the window is on the screen itself (MS_SPACE_SCREEN), over the other windows, on the camera's curve: in a workspace's own space it is cut off with that workspace, and lies under its neighbours.
  Where a window starts from is never worked out here: what changes its workspace or space, or is counted anew as workspaces come and go, stays where it is *seen* and goes on from there (the core's one rule: `Wm::keep_spot`, `back_to_spots`); what is out of sight is there at once
  (`arrive_unseen`). Say only where it is to be; a start box made from `cameraPos_` is a frame or a workspace behind, and that window comes flying in from off the screen. Tests: `scripts/probe/window_flights.sh` (where every window is in every frame: `MYSHELL_CORE_HEADLESS_TRACE=FILE`), `scripts/probe/solo_workspaces.sh`, `ONLY="flight sflight" scripts/probe/maximized_motion.sh`.
- Fingerprint: fprintd straight over the system bus, `libs/util/util/fprint.*` (a worker thread; compiled into
  the lock and Settings, not sw_util). Enrollment: Settings > Lock screen > Fingerprint (`pages/lock.cpp`). Unlock:
  the lock verifies itself (own account only, not the greeter or a switch; 5 misses, then the password; signals
  only from fprintd's unique name). The polkit prompt: pam_fprintd through the helper (`PolkitView::waiting()`,
  `scanMisses`), turned on with `stillwater-system-setup fingerprint on` or the switch under Settings' card
  (`tools/settings/fingerprint_pam.*` reads the PAM stack, pkexecs the tool; a help list sits below). Our own password
  checks (the lock's `lockpin::checkOwnPassword`, userswitchd's sign-in and unlock) go through the PAM service
  `stillwater-password` (`system/userswitch/stillwater-password.pam`: pam_unix and the like, no face or finger: in the
  system's own stack pam_visage says yes to any text); PAM_RHOST, which only pam_fprintd heeds, is for a machine without it.
  The login screen: `stillwater-system-setup signin-password on|off` (off as shipped) makes GDM take the password only, as
  that's what opens the keyring and app storage. Test: `system/userswitch/tests/pam.sh` (podman). Tests: `polkit_agent_test`, `settings-fingerprint-pam-test`,
  `scripts/probe/polkit_ui.sh`.
- The lock screen (`tools/lock`, C++): the surfaces, keys, password, checks, power, media and the people page's rules (tools/lock/view.md); what it looks like is drawn by
  `stillwater-lock-view` (next entry). `--daemonize` forks first thing in main: Pango has a font thread,
  so a fork after drawing hangs. The clock wakes on `TFD_TIMER_CANCEL_ON_SET` (resume, time set). Its power button and key
  (Sleep, Turn off the screen, Restart and Shut down asked twice), the one media card (what plays, or what was paused from
  the lock) and the screens go through `plugin/stillwater/ipc/lock_controls.cpp` (GET_LOCK_MEDIA, LOCK_MEDIA, POWER,
  SCREEN_OFF/ON; for a `HELLO lock` connection of the compositor's account only). "Lock and stay awake" (the palette's
  Session group, `LOCK_AWAKE`, the `lock_awake` shortcut action; `--awake`): `suspend-hold-lock` while locked, screens off
  30 s after the last input. Super+L locks (`onKey`, a shortcuts.conf binding wins), as does the power menu's top left corner
  button (`session_end.cpp`, action `lock`). Test: `scripts/probe/lock_screen.sh` (`DARK=1`, `THEME=`, `ONLY=`).
- Lock screen themes (docs/lock-themes.md): a JSON file, never code, a path or a picture: `crates/lock-view` (`stillwater-lock-view`, Rust, no `unsafe` of ours, beside the lock) draws it for the
  lock, the login screen and each signed-out person's card. Horizon and Backlit are only such files (`crates/lock-view/themes`): what one needs becomes a general building
  block, never an effect by name. It opens nothing: fonts, covers and icons come as descriptors, and it is shut off (`confine.rs`) before the first word. The typed text goes to it
  only while the eye shows it, and never to a file or log. When it is gone, hung, or Escape is held 3 s, the lock draws a plain screen itself (`draw` in main.cpp) and starts it again.
  The choice: `locktheme::` (`libs/util/util/lock_theme.*`, `lock_screen.conf` `theme=`), Settings > Lock screen > Look. While locked it is told only how many apps are open
  (`LOCK_APPS` in lock_controls.cpp); names after the password. A theme as a picture: `stillwater-lock-view --draw THEME.json --to OUT.png`. Headless: a lock from `build/` with
  `STILLWATER_LOCK_VIEW`, `STILLWATER_LOCK_THEMES` and `STILLWATER_LOCK_TEST_PASSWORD`. Tests: `cargo test -p stillwater-lock-view`, `scripts/probe/lock_screen.sh`.
- Face (IR camera): Visage's `visaged` (`org.freedesktop.Visage1`, `Verify(s user) -> b`; it checks the caller's uid
  is that user's) through `libs/util/util/face.*` (one Verify per start, sent to the owner's unique name; compiled into
  the lock). The lock: one look when locked, another per key press, 3 misses then the password; an absent daemon is
  retried 5 s apart for a minute (visage-resume restarts it after a wake); no faces enrolled: not tried. Not yet:
  Settings card, enrolment, polkit text. Test: `face_test` (dbus-run-session).
- Launches and their windows: `plugin/stillwater/roles/launches.cpp`. Each launch runs in its own systemd
  scope (`launcher::appCommand(..., &scope)`); a new window's pid → `launcher::appScopeOf` (cgroup) finds its
  launch, else its app id, else a bare `LAUNCH_PLACEMENT`. The placement applies to that launch's first window
  only; its later windows join the first for 10 s. The core doesn't focus a tiled window that maps on a hidden
  workspace (`map_window`), so offscreen stays offscreen. xdg-activation: each launch gets a token
  (`host.activationToken`, ABI `activation_token_new`; XDG_ACTIVATION_TOKEN/DESKTOP_STARTUP_ID, 60 s); a client's own
  token holds only if made from an input serial while it had keyboard/pointer focus (`token_created` in handlers.rs),
  10 s, once. Good activations go to `onWindowActivation` (ABI `window_activation`): an offscreen launch's stay put.
  Test client: `build/probe/activation_probe` (scripts/probe/build.sh).
  X11 windows (all xwayland-satellite's pid in the core): `glue/x11_glue.cpp` asks Xwayland (`DISPLAY`, libxcb,
  `glue/x11_clients.*`: WM_CLASS + title → X-Resource client pid, else `_NET_WM_PID`; replies waited ≤40 ms, never
  blocking) and writes the real pid into the world mirror at the top of `onWindow`, so every `w.pid` reader gets it.
  Ambiguous (same class and title in two processes): left as satellite's. `msg plugin launches` marks them `(x11)`. The control popout's app volumes group streams by scope.
  `msg plugin launches [expect <scope|-> <app|-> <placement> [token]]`, `msg plugin launch <desktop id> [placement]`.
- Dialogs and their app: `plugin/stillwater/roles/dialogs.cpp`. A floating window's owner is its xdg parent, else a
  window of its own pid (X11's real one), of its nearest ancestor process within the same scope, or of its scope with the
  same app id (the most recently focused). It is moved to the owner's workspace before it maps; the view follows only if
  that app has the focus (or it had followed the dialog to a workspace made for it while tiled). Parent/pid dialogs follow
  their owner to other workspaces, are minimized and restored with it (`dialogsMinimize`: one restored alone brings the
  owner back; the family's last-used window gets the focus after; not listed in the bar or GET_WINDOWS' minimized list
  on their own: `ridesOwner`, `dialogsDownWith_`; their flights aim at the listed window's tile and show its app's icon:
  `rideRoot` in `predictTile`, `minimizeTileKnown` redirects them with it); no owner → its launch (an offscreen installer). The core floats fixed-size windows at
  their first commit (`float_if_fixed`, before the plugin sees them) and doesn't focus any window that maps on a hidden
  workspace. `msg plugin launches` shows `owner=<id>(parent|process|ancestor|scope|launch)`. Test client:
  `build/probe/dialog_probe` (PROBE_CASES `c` parent, `s` same process, `h` forked helper; PROBE_DIALOG_DELAY).
  PWAs: a Chrome-family browser draws every PWA's windows from its one process, in its own scope, and the PWA launch
  hands over and exits. So a process whose main windows span several app ids (`processOneApp`) gives a dialog only a
  window of its own app id, "you're in that app" goes by app id there, and `takeLaunch` matches such a window by app id
  (the launch's desktop id without `.desktop`, or the catalog entry the app id names), even over a launch that only
  shares its scope. Test client: `build/probe/hosted_probe SECONDS APP@T[:fixed] ...` (one process, several app ids).
- Sandboxed clients (security-context-v1, Flatpak's): the core takes the context's socket (`context_created` in
  handlers.rs → `accept_client_in`), marks the client (`ClientState::security`). Filters in users.rs: `trusted` (primary
  account, not sandboxed: session lock, data control, output power, security contexts), `input_tool` (of those, only known
  input programs: input method and virtual keyboard; next entry),
  `unsandboxed` (layer shell, foreign toplevel list, screencopy). Plugin globals are hidden from sandboxed clients until
  `host.globalSandboxed(g, true)` (ABI `proto_global_sandboxed`; the plugin opens background-effect and appmenu only).
  `host.windowSandbox(id)` (ABI `window_sandbox`) gives engine/app id: launches match a Flatpak by it (it leaves our
  scope); `msg plugin launches` shows `sandbox=`. Test client: `build/probe/sandbox_probe` (lists plain vs sandboxed globals).
- Autocorrect (`tools/autocorrect`, `myshell-autocorrect`): it never sees keys, only the text around the cursor, so `typed.*` decides what was
  typed (one state against the last); anything else (a cursor move, focus, a paste, a selection) corrects nothing. Only prose fields
  (`contentIsProse`); brackets and WASM input methods work in all but secret ones. Letters are `utf8.h`'s, never `isalpha()`; the lexicon's keys are a
  byte a letter (`dictEncode`), an accent costs little. No language's data is in the code: the built-in (input `default`, always there, no pack's) goes by `tools/autocorrect/data`
  (rules: `rules.h`; found by `plugins::defaultAutocorrect`). The full packs are `packages/lang-{en-us,fr-fr,de-de}` (German's dictionary is GPL: a download of the pack's, manifest `downloads`, fetched only by Settings' button,
  `libs/plugins/plugins/{downloads,fetch}.*`, read as `ime-assets` `downloads/<id>/<file>`; docs/plugins.md "Downloads"; test `scripts/probe/pack_download.sh`): all in WASM, one program (`sdk/rust/stillwater-corrector/pack`) on `sdk/rust/stillwater-corrector`, our engine ported,
  and each its data (`packages/lang-data.sh` remakes and measures it; a language's quirks go in its `data/rules.json`)
  (a change in `corrector.c`/`dict.c` goes there too: compare `engine-dump` with its `dump` example). A pack's corrector that fails: the built-in goes on for English. `decide.c` asks `correctorCheck` (ours) or the pack's own WASM corrector (`sdk/wit/corrector.wit`,
  `imBridgeCheck`: no storage, 100 ms, three failures and it's off; docs/plugins.md "Autocorrect in a language pack") and decides by its confidence.
  The person's own words and the learning files: a folder per language, private until shared with GTK apps (`libs/plugins/plugins/personal_words.*`, for the
  daemon through `personal.*`, for Settings through `ime_store.*`); never read or write Enchant's lists elsewhere.
  It runs whenever `imeMode` isn't external and reads its switches from input.conf itself. The active pack's files are watched (`sourceStamp`).
  A stranger's hunspell files are never read natively. Tests: `decide-test`, `files-fuzz`, `ime-test`, `learn-test`, `pairs-test` (cmake targets, not built by default), `scripts/probe/autocorrect.sh`.
- Who may read or type keys: the input method and virtual keyboard globals go only to `users::input_tool` (root-owned
  executables by exact path: `INPUT_TOOLS`, myshell-autocorrect beside the core, root's `/etc/stillwater/input-clients`, a path
  a line; `MYSHELL_CORE_INPUT_ALLOW` for test rigs, headless-shell.sh lists autocorrect). A session lock ends any keyboard
  grab and gives out none until the unlock (`SessionLockHandler::lock`, the `ZwpInputMethodV2` dispatch in protocols.rs).
  myshell-wm.sock's `CAPTURE_WINDOW` answers only programs on the capture list (`captureListed`; `Client::exeVerified`: the
  kernel's exe link, never argv[0]), and nothing while locked. Test: `scripts/probe/input_grab.sh`.
- What `stillwater-core msg` may do on a live session: anyone may run it, so `Interface::onCommand` refuses every `msg plugin`
  command that isn't in `liveCommand()` (interface.cpp: reading state, and what only the person can finish) unless
  `host.testInput()`. A new command is refused until it's added there. `MYSHELL_CORE_TEST_INPUT=0` shuts it headless too. The
  core's socket (ipc.rs) drops a client whose line passes 4 MiB, 128 clients at most. Test: `scripts/probe/command_gate.sh`.
- The core and the lock are non-dumpable (`PR_SET_DUMPABLE`): their `/proc/<pid>/{exe,fd,fdinfo,maps,environ,mem}` are closed to
  the account and they leave no core dump; root's `/etc/stillwater/allow-core-dumps` keeps the core open for gdb. So settingsd
  asks for the core's GPU time (`GET_CORE_GPU`). Never rely on reading those two processes' /proc.
- The lock PIN is myshell-userswitchd's (`system/userswitch/pin_store.*`: yescrypt in `/var/lib/stillwater-pins/<uid>`, root
  0600): `PIN <user> ?|SET|CLEAR|CHECK|ALLOW`; three wrong ones want the password. The lock (`pin.*`) and the plugin
  (`lockPinCommand`) are only clients; without the service there's no PIN. Both root daemons serve through
  `system/common/serve.hpp` (clients read side by side, 5 s a request, 8 open per account).
- Acting as another account: myshell-userswitchd wants a token for START, LAUNCH, GRANT, SETTINGSD and USERBUS, which it gives
  only in answer to that account's right password (UNLOCK → `OK <token>`; the lock's `SWITCH_READY <uid> <token>`;
  `userTokens_`, `helperRequest`; kept over a plugin reload, asked for again after a compositor restart; never log it).
  GDM autologin is root's: `stillwater-system-setup autologin on|off`, by pkexec from Settings (`autologinRun`). Whatever root
  opens in `/run/user/UID` it opens as that account (`fdAs`). Test: `system/userswitch/tests/daemon.sh` (podman).
- Screen capture and sharing: no client captures unless listed. The core's capture globals (wlr-screencopy,
  `screencopy.rs`; ext-image-copy-capture with output and window sources, `image_capture.rs`, shm only, a frame at
  least every 1 s) are seen only by executables on the capture list (`users::capture_mode`, ABI `capture_clients`;
  `MYSHELL_CORE_CAPTURE_ALLOW` for test rigs: headless-shell.sh lists grim). xdg-desktop-portal-wlr is grant-only:
  it gets pictures only of sources picked for its pid (ABI `capture_grant`), gray otherwise. Its chooser
  (`data/xdpw.conf`, dmenu) is `tools/cast-picker` → `CAST_PICK` → the plugin's share picker
  (`glue/cast_pick_glue.cpp`, a card above clients' cards; the grant goes to the picker's portal ancestor; it ends
  when the portal's captures stop, unused after 60 s, or Stop sharing on the privacy card). Free tools:
  the sealed setting `capture` (capture.conf without the storage service), added only through an Allow card (Settings > Screen capture, `SET_CAPTURE_APPS`; read once a
  session, `captureApps_`). Another account's
  process is known by argv[0] only: enough for grant-only, never free. Synthetic input over the core's IPC
  (`msg realkey/testkey/pointer/swipe`) works only off hardware or with `MYSHELL_CORE_TEST_INPUT=1`. No Screenshot
  portal (portals.conf). Hidden windows (ABI `window_capture_hide`, `MS_WIN_CAPTURE_HIDDEN`; the window menu's "Hide from screen
  capture", `msg plugin capture hide|show <id|focused>`; per window, until it closes; xdg dialogs go along): `Wm::capture_hidden`.
  While one is shown, a capture's frame is composed a second time by its own `Fx` (`render::compose_redacted`: boxes in their
  place, so blurs show nothing either); surface_capture, window_read and node_texture of one fail. A new way for window pixels
  into a scene or to the plugin must ask it too. Titles and icons still show. Test: `scripts/probe/capture_hide.sh`. Zoom (7.2.5): share settings > "Screen capture mode on Wayland" > Pipewire Mode; its floating video goes into a floating container (always on top, below) and its share controls, a pop-up satellite hangs on it, come along. Test: `scripts/probe/screen_capture.sh`.
- Screenshots and recordings: the pixels are `stillwater-capture`'s too (`crates/capture`: Rust, no `unsafe`, a program and never a library or plugin). The shell only shows
  the picture and draws the annotations. Screenshots (`glue/screenshot_glue.cpp` → `glue/capture_program.*`: `captureJob`, one process a job, never waited for; `src/still.rs`, `pack.rs`): it gets the core's own
  picture file, the part wanted, a layer with only what was drawn (`shot::layer`) and the folder as a descriptor; it cuts, blends, encodes (PNG), then saves (never over a
  file), hands the PNG back for the clipboard, or runs `tesseract stdin stdout` on it. A name it says is checked (`capture::savedIn`). Recordings (`glue/screencast_glue.cpp`, `src/record.rs`): the core's
  `record_start` runs `stillwater-capture record ...`, which names the file, runs ffmpeg on the frames (no shell; H.264 is ffmpeg's: no encoder in Rust is fast enough) and ends one that hangs;
  what it says goes to a file in $XDG_RUNTIME_DIR, as a recording outlives a reload. A new thing done with a capture's pixels goes there, not into the shell. Test: `scripts/probe/screenshots.sh` (`SPLIT=1`).
- Pictures from outside (icons, covers, thumbnails, clipboard, notifications, plugins') are never decoded in the interface's process, which draws the password prompts: `ui::picture::ofFile/ofBytes`
  (`libs/ui/ui/picture.*`) is the only way to one, and there it asks `stillwater-pictures` (`crates/pictures`: Rust, no `unsafe` of ours, a program; `glue/picture_program.*`: kept for 20 s, a hang costs 1.5 s
  and that picture). Never Skia's codecs or `SkSVGDOM` in shell code; there is no fallback to them: without the program there are no pictures. Our own SVGs: `picture::ownSvg`. The apps (Files, Settings, the app
  host) have no such decoder and use Skia. The core's own (wallpaper, `iconRgba`) are Rust in the core. `msg plugin pictures`. Tests: `cargo test -p stillwater-pictures`, `scripts/probe/pictures.sh`.
- Scroll capture (down, sideways or both; the start of a vision layer for a local LLM's map of a UI): `msg plugin scrollcap
  <id|focused|app:ID> <x> <y> [cap px] [here]` (window-local logical px; `status`, `cancel`) finds the scrolling area under
  the point, steps through it and saves `$XDG_PICTURES_DIR/Screenshots/scroll-<time>.png` + a `.json` (mode down/sideways/2d,
  area, steps, sticky bands, live regions). The work is `stillwater-capture`'s
  (`crates/capture`, Rust, no `unsafe`, a program and never a library or plugin: nothing that measures pictures or drives a window gets a plugin interface), one process a capture,
  started by `glue/scroll_capture_glue.cpp` with a socket pair as its standard input (`src/wire.rs`: what is said; pictures go as memfds) and gone with it. The
  glue scrolls, reads the window, and checks all it is told as a stranger's: a broken, hung or hostile one ends the capture, not the interface
  (`scripts/probe/scroll_capture_faults.sh`). It is found beside the core (`besideCore`): `cargo build --release` makes it.
  Its steps (`capture.rs`: a small downward probe
  first, which frames the area, then a sideways one (8 px: a push past a page's side is a browser's back/forward); then to the start, left then up, a
  measured step at a time (the first left step probe-sized), unless `here`; then down only: the Stitcher (`stitch.rs`); sideways:
  `Scan`'s serpentine (down a column, right, up the next; the last column is the one a step right came short in, so
  nothing pushes past the right side) into a `Mosaic` (body first-wins, each sticky band from the picture nearest its
  edge); after: back where it was by what was measured, sideways then down, one gesture each. Deltas are whole 1/256 px
  summing exactly; the gains are refined from every full-length step. Settles on
  no damage in the area, else two alike pictures; a click or cancel saves nothing). Measuring (`shift.rs`, `container.rs`, `segment.rs`:
  row hashes in 4 column strips (every strip alike at ≥90% of rows first, else one may differ: a caret or
  video; a strip's row counts as detail only if it differs from its neighbours; the area's outer 16 px, where an overlay
  scrollbar shows, are left out), flat-region snapping to the
  area's border). Core: `window_probe.rs`, ABI `window_damage`
  (clients' damage per watched window: a hint only), `window_read` (pixels, offscreen too), `window_scroll` (finger
  axis to the surface under a point, the pointer doesn't move; MS_SCROLL_HOLD keeps the focus until the lift). Each scroll is
  one delta (a stream's would each go to what is under the point by then: a list coming under it takes the rest), a 150 ms rest, then the focus
  goes back with **no axis_stop** (Chrome flings on any stop). Clients scale axis px (Chrome x12): a 24 px probe scroll measures the gain, later scrolls divide by it.
  Areas inside that scroll by themselves (carousels, lists, code boxes, maps): every scroll is checked for who took it (`who_took`:
  content that stayed in place, less what stayed in the probe too, `still_cells`): an inner one's is taken back, the inner one noted (it moves
  with the content) and the step asked again at a point away from it (`scroll_point`, `Capture::dodge`); what is known to be live (a caret, a spinner) took none; a sideways probe an inner one took is
  asked again elsewhere, and only an area that moved as a whole is 2D. A step that can't be measured goes half back once (`rescue`).
  Real pages (try amazon.in, bbc.com in a headless Chrome at `MYSHELL_CORE_HEADLESS=1920x1080`, not only the probe's): pictures load once in view, headers slide in on
  the way up. So where whole rows don't agree small pieces vote (`vote_shift`; plain in one picture: no vote), a step waits for 240 ms without
  drawing (480 and a third of overlap once something loaded late), and what loaded late is put in from the next step's picture (`Stitcher::patches`) after
  the one after it shows it moved on (`sticks`: a header). An outer area counts only if what is outside went the same way (`outside_went`).
  An area at its start or end passes the scroll on to what it is in (a list in a page): `moved_around`, taken back out there (`outer`).
  A scroll that moved nothing is asked once more elsewhere before it counts as the end. The .json lists them (`inner`, axis x|y).
  AT-SPI could name them too, not used: GTK3/GTK4 have `scroll pane`s and `scroll bar`s with a Value range, Chrome only children that reach past their parent's
  box (exact, offscreen too; no scroll role; the browser must be woken).
  `STILLWATER_SCROLLCAP_DEBUG=DIR` dumps every picture measured, in order (`pic-NNN.png`, logged with what was
  asked: a failed capture can be measured again offline). Tests:
  `cargo test -p stillwater-capture`, `scripts/probe/scroll_capture.sh`
  (groups of cases in parallel sessions, `GROUPS_="jk n"`: only those; `build/probe/scroll_probe`, pixel-exact against its own dump; `PROBE_WIDE=W` scrolls
  sideways too, `PROBE_START=X,Y`, `PROBE_INNER=1` inner areas, `PROBE_BANNER=MS`).
  UI: the screenshot menu's third row (a long press on the bar's screenshot button) opens `shell_ui/capture/scroll_capture.*`: a
  picker over the screen (the window under the pointer outlined, Esc cancels), a click marks the point; the capture
  starts on a 30 ms timer after the click (the core refuses window_scroll while a button event is handled; a refused
  scroll is retried for 5 s). It goes straight into the screenshot editor (`ScreenshotEditor::openBusy`: tools, Save and
  Copy off, only Stop and Cancel; the picture grows in it, mapped from the program's own file, given again after each picture; a tall picture scrolls in the
  stage, a wide one sideways) and `ready()` turns the tools on: nothing is saved unless the person saves.
  The editor covering the screen keeps the real pointer off the window (no hover in the pictures). Pop-ups that one
  picture had (a link's status bubble, a tooltip) are mended from the next step's overlap (`Stitcher::patches`). The
  `msg` path keeps its pill and auto-save (for the LLM map). The page is scrolled back where it was after. `msg plugin scrollcap ui [pick]`, `msg plugin shot` (busy, and where Stop is). Test:
  `scripts/probe/scroll_capture_ui.sh` (menu, pick, busy editor, no auto-save, Esc, Stop, the restored position).
  The editor's zoom (any capture; `zoom_`, `zoomTo`, `Layout::fit/whole/one` in `libs/shell_ui/shell_ui/capture/screenshot.*`): Ctrl+wheel, + - 0 1, the
  zoom bar beside the toolbar; a crop dragged past the stage's edge scrolls on (`dragPast`). The picture is clipped to the stage, the
  crop's frame and dots are not (`drawCrop`). `onAxis` has no modifiers: the editor follows Ctrl and Shift by their keys.
  Test: `scripts/probe/shot_zoom.sh` (`SCALES="1 1.5"`).
- The web agent (docs/web-agent.md; a prototype): `stillwater-web-agent TASK` (`tools/web-agent`: the loop and its model, the `claude` command with no tools, Haiku, or an OpenAI-compatible server (`openai.cpp`; its key sealed, read by this program alone): Settings > Automation > Agent, `pages/agent.cpp`, `util/agent_model.hpp`; `--manual`: acts as JSON lines from a script) browses in
  one sandboxed Google Chrome (`browser.cpp`: security-context socket, bwrap, an empty home, managed policy). The interface is the broker (`glue/web_agent_glue.cpp`, rules without the core in `parts/web_agent.*`): a card each time, one session,
  acts by name (`t12`), `WEB_AGENT_ASK/DO/END` on myshell-wm.sock for the installed program only. It is one conversation of 40 turns, told each time how many are left, text alone until the model asks for the act `picture`; what was read is kept by its place on the page (`tools/web-agent/reading.*`), so `find`, long `scroll`s and `can_scroll` are the program's own acts (`travel` in main.cpp), made of short measured scrolls, in any app. It sees text: `stillwater-capture look` (`crates/capture/src/look.rs`: lines, buttons, fields, what changed, how far it scrolled, icons by their shape, `icon`), with the menus open on the window (ABI `window_read_open`), and a picture with icons and fields numbered (`"see":true`) with "Allow, pictures too" or from the palette. "Read Its Shortcuts…" (palette, `--shortcuts`,
  `WEB_AGENT_FOUND` -> app-menus): an app's shortcuts from its own menus, only what stood in a row of the window (`tools/web-agent/shortcuts.hpp`).
  ABI `window_input` (`crates/compositor/src/window_input.rs`: pointer and keys to one window's surfaces, not through the seat's focus or shortcuts; refused while locked, for a hidden window; with `apart` the person is in another window meanwhile, `window_apart.rs`: the seat isn't asked, the window's client alone is told), `ms_now.cursor`. A window hidden from captures is neither seen
  nor touched. The person's own apps (`--app`; the palette's `agent`/`agnt`, `paletteAgentRows`: Enter there is the yes, only for the process the interface started itself): one window for good
  (`webAgentOwnWindow`), no sandbox, so `Hands` asks more; `shell_ui/prompts/agent_pill.*` with Stop; while it works a tinted sheet over its window (`webAgentVeil`, attached) keeps the person's clicks and keys out until Stop or the end. Other windows and apps (`glue/web_agent_windows.cpp`: `windows switch launch close`; `AgentApp`: what is a window's, swapped as it goes; `agentLeave`): one at a time, a card each, the one it leaves goes back to its place, the person's view stays; not from the sandbox. "This page" (`--here`): the browser window the person has open, its page alone (`webAgentPageOnly`: ABI `window_page_only` tells the browser it is full screen, the window stays as it is; read only once `webAgentBare()`; its tabs: `webagent::Tabs`): nothing of the browser around the page may ever be read. What it read and did is kept for the person (`libs/util/util/agent_history.hpp`: written by the program, shown by `pages/agent.cpp`, 30 days; nothing of a page that asks for a password). It talks with the person (`glue/web_agent_talk.cpp`, `shell_ui/prompts/agent_card.*`; `WEB_AGENT_SAY` / `EVENT:WEB_AGENT_HEARD`): asks, hands the window over (captcha, sign-in: the sheet is lifted), and a task from the palette waits a minute for a reply (`webAgentRests()`: its window is the person's again; ask it wherever `webAgentLive()` holds something back); by voice with speech.conf `agent`, `agent_listen`. The card has the keyboard only while the agent's window is in front. A new act goes into `parse()`, its guard beside it, the docs' table and brain.cpp's prompt. `msg plugin webagent`. Tests: `web_agent_test`, `web_agent_reading_test`, `tools/web-agent/tests/model.py`, `scripts/probe/settings_agent.sh`, `scripts/probe/web_agent.sh`; for real: `scripts/probe/web_agent_live.sh "TASK"`.
- Speech (docs/speech.md; a first version): `stillwater-reader` (screen reader over AT-SPI, reading aloud; by Speech Dispatcher, `libs/speech`: never a TTS of ours) and `stillwater-dictate` (microphone -> the person's engine -> text), both `tools/speech`,
  started and spoken to by `parts/speech_part.*`, `glue/speech_glue.cpp` (Super+Alt+S, actions `read_window`, `dictate`, the pill; dictated text is typed `apart` into the window it was begun in, never an Enter); `~/.config/stillwater/speech.conf`, Settings > Input > Speech
  (`pages/speech.cpp`). The palette and Alt+Tab are on no bus: their words are `parts/shell_words.*`, said through the reader (`speechShell`); the lock's are `tools/lock/lock_words.*` (`LOCK_SAYS`), a card's `OverlayContent::words()`. Never what is typed, nor how much. `msg plugin speech`. Tests: `ssip_test`, `speech_test`, `shell_words_test`, `lock_words_test`, `scripts/probe/speech.sh`, `settings_speech.sh`.
- Secure input: while a critical overlay card (`libs/shell_ui/shell_ui/prompts/critical_overlay.*`) has the keyboard, or a modal one is up,
  `CriticalOverlay::secure()` tells the core (`host.secureInput`, ABI `secure_input`; `crates/compositor/src/secure_input.rs`):
  keys go to the plugin only (a shortcuts-inhibiting window too), the pointer to no client on any monitor, keyboards and
  mice are grabbed from other readers of /dev/input (EVIOCGRAB; udev backend only, no headless test), and uinput devices are
  ignored (root's `/etc/stillwater/allow-virtual-input` allows them: keyd and the like; Bluetooth's uhid ones pass).
  Cards are out of captures (`Node::hideFromCaptures`, MS_NODE_SET_PRIVATE: a plain box), so picture them with
  `MYSHELL_CORE_HEADLESS_SHOTS`, not grim. A client's card names its program (`Client::exe`, read at connect, kept in the
  socket tag). `CAPTURE_KEYS` is for the installed Settings only (`MYSHELL_KEY_CAPTURE_EXE` for tests) and never gets a
  card's keys. `msg plugin polkit <arg>`, `overlay test|show|close`, `capture reload`: only where `host.testInput()`.
  Test: `scripts/probe/secure_input.sh`.
- Remote control (the RemoteDesktop portal): `tools/remote-desktop` (`stillwater-remote-desktop`, sd-bus, D-Bus activated,
  `org.freedesktop.impl.portal.desktop.stillwater`) → `REMOTE_ASK/INPUT/END` on myshell-wm.sock → `glue/remote_desktop_glue.cpp`
  → ABI `remote_input` → `crates/compositor/src/remote_input.rs` (queued, then the normal input path). Each session asks on a
  critical overlay card; nothing is remembered; Enter, Escape and 60 s all deny. Only the installed backend may ask
  (`MYSHELL_REMOTE_DESKTOP_EXE` for tests), only for the account on screen. Remote input never reaches an overlay card
  (`remote_input_now`, `overlayRemoteHeld`), the lock, a VT switch or quit. Its screen part is xdpw's session with the usual
  share picker. `msg plugin remote`. Not there: ConnectToEIS (libei), touch, restore tokens, the clipboard.
  Test: `scripts/probe/remote_desktop.sh`.
- App permissions (Settings > Privacy & security, with Screen capture, Location and Lock screen): `tools/settings/pages/permissions.cpp`
  reads and edits xdg-desktop-portal's permission store over sd-bus (every table in ~/.local/share/flatpak/db; a switch for
  yes/no and location's accuracy, Forget = DeletePermission). A stored "no" is why an app says "camera blocked"; unsandboxed
  apps share app id "". Test: `scripts/probe/settings_permissions.sh` (seeds the headless session's own store).
- Browser tabs (dock menu, palette "Chrome Tabs"): `libs/services/services/browser_tabs.*` on
  `myshell-browser-tabs.sock`; the extension, its native messaging host (`stillwater-chrome-tabs-bridge`)
  and the host manifest (installed in /etc/opt/chrome and /etc/chromium) are `tools/chrome-tabs/`.
- Clipboard history: `libs/services/services/clipboard_history.*` (the store, HTML→Markdown, what to
  read of a selection), recorded by `plugin/stillwater/parts/clipboard_part.cpp` (time-boxed, capped
  wl-paste on each `clipboard_owner`; our own copies go through `clipboardCopy(items, source)`),
  shown by the widgets popout's Clipboard tab. Test: `clipboard_history_test`.
- The command palette's list (`libs/services/services/palette_model.*`, the everyday part: `everyday()`, `emptyBox()`): typed with no prefix it is apps, open windows (a row each; Close and
  Force Exit in its Tab menu), browser tabs and the front app's menu entries, each only by words that begin as typed; the other groups are one row at the end ("3 more in Session and Settings", action `more:`,
  `setWide`), and come by themselves when nothing everyday has the words. Prefixes (`stng `), `>` and key combinations are as ever. The empty box: what was used last, the other windows by last use, the front app's menus.
  A new group isn't an everyday one unless `everydayGroup` names it. Tests: `palette_model_test`, `scripts/probe/palette_check.sh`, `palette_ui.sh`.
- The focused app's controls and shortcuts in the palette (This App): `libs/services/services/atspi_reader.*` (AT-SPI2, its own
  thread, read only as the palette opens; 48 nodes asked at once, a 1.5 s deadline) with `atspi_rules.*` (D-Bus-free: what is a
  control, which action is the press, how keys read), beside the app's dbusmenu. A press checks the control is still the one
  listed. Chromium has no tree until `GetAttributes` is called on it ("waking"; it costs the app): browsers, or apps set to
  `atspi` in TelemetryService.conf `[AppAutomation]` (`AppAutomationConfig::mayWake`), never Electron on auto. A control that opens a menu
  (`HAS_POPUP`, on GTK4's wrapper) is a branch (action `fill:`): going in opens the menu in the app and lists what is new on
  screen (`AtspiReader::open`, levels), backing out closes it (ABI `window_popups_dismiss`, `paletteAtspiSettle`; an older core:
  plain presses). Menus and dialogs a press brings up unannounced are remembered for the session (`atspiLearned_`). Key combinations
  typed in the palette ("ctrl+shift+t") find the app's menu rows with no prefix (`paletteKeysOf`). A private session bus can't start
  the registry (dbus-broker wants systemd): run `at-spi2-registryd` by hand. Tests: `atspi_rules_test`, `palette_model_test`,
  `scripts/probe/palette_controls.sh`.
- Our own apps on the accessibility bus (AT-SPI2, Files and Settings): the kit notes what each frame draws while someone reads the window
  (`libs/ui/ui/kit/access.*`: regions, text, tips → `buildAccess`, a tree of `AccessNode`s; names come from the text in or beside a control),
  `libs/ui/ui/a11y/access_server.*` serves it over sd-bus on its own thread, `access_window.*` carries requests out through the app's `onButton`
  (`Ui::aim`), and each app's `access.cpp` holds what only it knows. Nothing is noted until a client looks inside the window, nor 60 s after the last
  question. A new control says what it is with `ui.describe(id, box, Access)` (the kit's controls do already); what an id only gives the place of needs a
  `key` (Files: the path), or a late press lands on another. A dialog is a `Ui::Group` with `Role::Dialog`: nothing behind it can be pressed. A
  password's text never goes into an `Access`, only its dots. Tests: `access_test`, `scripts/probe/a11y_apps.sh`; `python3 scripts/probe/a11y.py Files`
  prints a tree.
- The keyboard in all of Files (Tab focus): a layer over those same access nodes, `libs/ui/ui/kit/focus_map.*` (`FocusMap`, pure: which controls are Tab stops, in what order,
  what the arrows do) with `tools/files-neo/keyboard_focus.cpp` (`kb*`). Tab / Shift+Tab go from stop to stop, F6 from region to region (`Rules::order`), arrows, Home, End and letters
  move inside a toolbar, list, tree or menu (one stop each), Enter and Space press (`Ui::aim` + `onButton`), Menu is a right click; Ctrl+Tab leaves the page's terminal. The files are
  home: `kb_.key` empty is the old key handling, and Escape or a press of the mouse goes back there and hides the ring. An open menu, dialog or viewer (`kbScope`) keeps Tab in; closed, the
  focus is back on what opened it. So a new control needs no focus code, only what a screen reader needs: `ui.hit` with a name and role; a toolbar or list its `Ui::Group`; a new dialog its
  Group's key in `kbScope()`; what keeps drawing after it was closed is drawn under `Ui::Quiet`, or it covers what is under it. A settings page with text fields implements
  `FilesPlugin::settingsBlur()`. Tests: `focus_map_test`, `scripts/probe/files_keyboard.sh`.
- The keyboard in all of Settings: the same map, driven by `libs/ui/ui/kit/key_nav.*` (`KeyNav`, for a window that is controls and nothing else; what it needs of an app are its `Hooks`), wired in
  `navStart`/`navRules` (tools/settings/access.cpp). From nowhere Tab goes into the page; a typed letter still goes to the search; up and down go on past a list's end and past a slider without changing it;
  what the terminal floats over is still reached (`Rules::under`). A new page needs nothing; a new dialog its Group's key in `navRules()`, a background that takes a press its id in `skip`.
  Settings > System > Accessibility (`pages/accessibility.cpp`) only gathers: its switches have the ids of the pages they come from, so one handler, the rest are ways there. Test: `scripts/probe/settings_keyboard.sh`.
- Touchscreens: `crates/compositor/src/touch.rs` (its head comment has the rules; `Hand` is the state machine, tested without the core). An app that made a wl_touch gets the fingers; for all others, and what the interface
  draws, they are a mouse: tap click, moved scroll (thrown: glides), held a ring, then lifted a right click or moved a drag, two fingers scroll, pinch or right click; three or four are the trackpad's swipes, over any app (not locked, not in game
  mode). What a finger drags at once: a kit region that is `kDrag` alone, or says `kGrab` / `kGrabX` (sideways only: a slider on a page). A new slider, handle or title bar needs no more than that flag: our windows tell the core
  (`protocols/stillwater-touch-v1.xml`, `kit/touch_areas.hpp`, after `ui.end()`), the interface answers `MS_ASK_TOUCH` (`onTouch`, glue/screenshot_glue.cpp). The pointer is far outside (`x < -9000`) once the last finger lifted. `msg touch down|move|up|cancel ID X Y`
  (test runs). Test: `scripts/probe/touch.sh` (DARK=1, SPLIT=1, ONLY="pointer native ours shell edge lock pen feel"), `cargo test -p stillwater-core touch`.
- Pens (a stylus on the screen, a drawing tablet): `crates/compositor/src/pen.rs` (its head comment has the rules). An app that knows tablet-v2 gets the pen with pressure and tilt, all others and the interface a mouse; while it is near no finger
  counts. What its two buttons and its other end do, and how soft it feels: input.conf `pen_button pen_button2 pen_eraser pen_pressure` (`ms_pen_action`), Settings > Mouse & touchpad > Pen; a button can be the eraser where the system reports none.
  On the display behind the go-between: the next core makes the tools anew (`tables.rs`, `lost_one`). Not there: a drag and drop begun by a pen in an app that knows pens (smithay takes only a mouse's or a finger's), tablet pads' buttons.
  `msg pen move|down|up|press|release|gone X Y PRESSURE CODE [eraser]` (test runs). Test: `ONLY="pen feel" scripts/probe/touch.sh`.
- The on-screen keyboard (the shortcut and shortcuts.conf action `keyboard`; `glue/osk_glue.cpp`, `parts/osk_part.*`, drawn by `shell_ui/prompts/on_screen_keyboard.*`, its keys and held modifiers `osk_keys.*`, tested alone): on the monitor's short edge
  (upright: the bottom, or the top; wide: the right side, or the left, turned) or floating at PiP height (input.conf `osk_float osk_left osk_top osk_box`, Settings > Keyboard > On-screen keyboard; the same as a menu on the shortcut, by a right click or a long press: `oskMenuSync`, `shell_ui/bar/shortcut_menu.*`, the screenshot button's too). Docked it has room of its own (ABI `screen_inset`, `crates/compositor/src/osk.rs`):
  the core's `wm.output` and the plugin's `world.output` are what is left of the main monitor, so **never take them for the monitor's size**: that is the primary's in `world.outputs`. In the core `Wm::origin()` / `main_area()` say where what is left begins (it isn't 0, 0
  with the keyboard on the left or at the top). It draws beyond that. Fingers come one by one (ABI `node_fingers`, `onFinger`); what keys say is `onKeymap`; they go in as `MS_REMOTE_OWN_KEY`: the person's own, so into cards too, and the focus stays. `msg plugin osk [open|close|toggle]` (test runs only: it tells
  which keys are down). Layer surfaces keep the whole monitor. It comes by itself for a text field that is pressed (input.conf `osk_auto`: 0 never, 1 a finger or pen, 2 the mouse too) and goes with it, unless it was asked for: apps' fields are what they tell
  the input method (`crates/compositor/src/text_field.rs`, ABI `text_field`; X11 apps say nothing: the shortcut), the shell's own are looked at in `oskLook()` (a new card with a field says `typing()`, its region is "field"; other shell fields are named there; a plugin's popout, a bar's own launcher: `popoutTyped()`: the host's fields by themselves, one the plugin draws where `controls.text-input` says it is, which `stillwater-egui` does for every egui field). In a password's field no key looks
  pressed (`Mood::quiet`) unless `osk_secret`. With the screen reader on a finger looks for a key (said by `Keys::name`) and types it as it lifts; characters of a password aren't said. The lock and the login screen draw their own (`tools/lock/keyboard.*`: a number pad for a PIN; the lock has the
  fingers itself, a pen's tip is one there; what is typed leaves that process never). Tests: `osk_keys_test`, `scripts/probe/osk.sh` (DARK=1, SPLIT=1, ONLY="dock upright menu type german shell float lock settings auto fields popouts reader lockkeys lockplain").
- A monitor that is turned: `crates/compositor/src/render/turn.rs`: the picture before turns and fades into the new scene, which is put in place behind it (its springs run to rest unseen). Lock surfaces on every desk are told their new size
  (`lock_resize` in protocols.rs). Test: `scripts/probe/rotation.sh` (DARK=1, ONLY="desk lock").
- The screen turning with the machine (`glue/rotation_glue.cpp`; Settings > System > Display > Rotation, `pages/rotation.cpp`; the shortcut `rotation`): the accelerometer is read from the kernel, two axes are enough
  (`libs/services/services/accelerometer.*`: a thread, only while something wants it; iio-sensor-proxy where the kernel has none or a buffer holds it). As shipped only as a tablet: folded where a switch says so, else where there is a touchscreen
  (ABI `posture`; input.conf `rotate_auto rotate_lock rotate_up rotate_flip`). The built-in panel only, by `set_monitor_transform` with `passing`: what Settings chose stays saved. By hand, sensor or none: `rotate_hand` (`N:monitor`; ends when it
  turns by itself or Settings chooses). The shortcut `rotation` is always there: a click holds it, lets go or turns back, else opens its menu (right click, long press: `rotationMenu`; Auto-rotate only with a sensor, a side only while it isn't turning);
  shortcuts.conf actions `rotation rotation_auto rotate_upright rotate_left_up rotate_upside_down rotate_right_up`. The login screen doesn't turn by itself.
  `msg fold on|off|gone` (test runs), `msg plugin rotation`. Tests: `accelerometer_test`, `scripts/probe/auto_rotate.sh` (DARK=1, SPLIT=1, ONLY="turn held lock proxy settings hand"; a python with gi: `GI_PYTHON`).
- Plugin apps (Music, any `stillwater-app` window, its pickers and the installer) by keyboard and on the bus: `tools/app-host/reach.*` (`Reach`: `KeyNav` + `AccessWindow`); what an app draws itself it tells with
  `controls.region`, `begin-group`, `name-control` (sdk/wit/ui.wit; ops in libs/plugins/plugins/draw.cpp): Music's are in packages/music/app/src/ui.rs, and a new row, tile or menu there needs its own. A press goes to the app's own hit test.
  A list that draws only what shows is scrolled on by the arrows, Home and End. `Ui::area` says where a window's part is when somebody else draws in it. Test: `scripts/probe/plugin_a11y.sh` (DARK=1, ONLY="read keys menu install").
- The keyboard in the bar's popouts (Control Super+A, notifications Super+N, shortcuts Super+X: `popoutByKey` in glue/control_glue.cpp, shortcuts.conf actions `control notifications shortcuts`): the same `KeyNav`, through
  `libs/shell_ui/shell_ui/base/popout_keys.*` (`PopoutKeys`; its header says what a popout calls). Opened by a key the first control has the ring; opened by the pointer what is typed is the window's until Tab. Such a popout is in `kEvery`
  of `keyHas()` (policy/key_rules.cpp). A `Ui::Group` is one stop: open it once round its controls, never one each. `Hooks::way`: arrows of its own (the notifications: card to card). The reader says the control held (`PopoutWords`, parts/shell_words.*).
  Not yet: the calendar, media and widgets popouts, the bar. Test: `scripts/probe/popout_keys.sh`.
- The focused app's menu as we make it (one tree for any app; the base for automation): `libs/services/services/app_menu.*` (D-Bus-free builder:
  `build(sources)`, `how(id)` says how an entry is run, `own()` is the app's own menus only, ids stay with their control), glue
  `plugin/stillwater/glue/app_menu_glue.cpp` (`appMenuRun/Open/Close`), shown by the menu pill (`shell_ui/bar/menu_pill.*`, `[TopBar] appMenuCorner`) and listed by
  the palette's This App. Sources in order: dbusmenu; a menu bar read whole with its menus closed (`AtspiTree::menuBar`: GTK3, LibreOffice; its items can
  be pressed unopened); titles whose menus are listed as they open (`AtspiItem::title`, Electron); else the controls sorted into File, Edit, View... by
  `menuHomeOf` (keys, then words). Electron: the outermost page is the app (`Place::pageIsApp`), a browser's page never is. Entries are run by their
  press action, never by their keys: LibreOffice reports wrong keys for all but letters (`keysText` drops those it can tell). `msg plugin appmenu
  [read|run ID|open ID|close|show]` (test runs only). Tests: `app_menu_test`, `scripts/probe/app_menu.sh` (Calc, Nautilus, Chrome, VS Code),
  `scripts/probe/settings_app_menus.sh`. Settings > Automation > App menus (`pages/app_menus.cpp`): the corner switch and each app's mode
  (`AppAutomationConfig::save`; apps are listed by their open windows' app ids).
- Drag and drop: the core asks whoever's canvas is under a drag (`ui::Dnd`, `DropTarget`/`DragSource` in
  libs/shell_ui/shell_ui/base/dnd.*; logical px). A text or file drag held 450 ms over the bar (`glue/drag_hover_glue.cpp`): a
  window's icon or home goes to its workspace as a carried window does (`iconWorkspaceAt`), the clipboard's or
  widgets button and a plugin's popout button open their popout. A refused drop sends no leave: the state ends
  with the button's release. Clipboard rows drag out (`WidgetsPopout::clipItems`). WASM: docs/plugins.md "Drag and
  drop of text". Test: `scripts/probe/drag_drop.sh`.
- Floating containers (`plugin/stillwater/roles/float_containers.cpp`, input.conf `float_containers`, Settings > Keyboard >
  Typing): a PiP-layer window (an app with `"layer": "pip"`, or one the person floats in: the window menu's Float/Unfloat,
  `floatUser_`) gets its own bar icon `flt:<id>` between the running windows and the tray (`BarModel::containers`; top bar,
  sidebar's block over the tray, sealed bars as apps). A click shows, focuses or hides it; hidden, it isn't in the tray.
  `msg plugin containers [toggle|in|out <id|focused>]`. Test: `scripts/probe/float_containers.sh`.
  Small X11 windows that open asking for always-on-top go in by themselves (`onTopCheck`, input.conf `float_on_top`; satellite
  drops the request, so `X11Clients::asksOf` reads it from Xwayland): not over a quarter of the screen, full screen, a dialog,
  a game, or an app the person took out (`on-top-out.conf`, until they put one in). They open where they
  asked, else top left. Test: `scripts/probe/float_on_top.sh` (`SCALE=1.5`).
- X11 windows' places (`roles/x11_places.cpp`, its head comment has the rules; `X11Clients` in `glue/x11_clients.*`): satellite has every window at its output's corner, so the interface sets each one's true place in the X server itself
  (`put`), again after each of satellite's configures; what such a window opens comes with places on the screen and the core draws it there (ABI `window_popups_at`; its app is told of no focus change). Where and how large an app asked for a window is where it opens if it
  floats (`xAskOf`; dialogs and windows of one size: ABI `window_float_at`). In full UI mode X11 apps open on a floating workspace (`xFloats`, `xWorkspace`; input.conf `x11_floating`, on; Settings > Desktop > Window arrangement), not games, nor where a rule sends them.
  A new way to put a window somewhere needs nothing if `Window::rect` tells it, else a line in `xSpot`. Not there: an app moving a window already shown. `msg plugin x11`. Test: `scripts/probe/x11_places.sh` (needs xwayland-satellite).
- Full UI mode (experimental, off as shipped: input.conf `floating_windows`, Settings > Desktop > Window arrangement): `plugin/stillwater/roles/floating.cpp` (its head comment has the rules). Every workspace starts tiled (floating with input.conf `floating_start`, the switch below it) and can
  become one whose windows float, the active one on top: `TileTree::floats`, asked by `floatsOn(ws)`, never `freeMode()`; numbered ones are remembered (input.conf `floating_numbers`; `t5`: left tiled), maximized, full-screen and game ones and
  extra monitors have no choice. `layoutSet(ws, floats, first)` turns one into the other (what doesn't fit tiled goes onto new workspaces beside it). The bar's button before the home icon does it for the workspace in view (`BarModel::arrange`, key `arrange`, `layoutToggle`; plugins' laid-out bars get it as an app slot like home's). By hand (`roles/tile_drag.cpp`): a window held on the bar's empty part
  (`barEmptyAt`, `Drag::Convert`) does that to its workspace; held at an end of the strip the next workspace comes, a new tiled one if need be (`dragStep`), held on the strip zooms out; over floating windows the card unfolds
  (`carryAim`, `CarryIcon::setZoom`). A floating window's edges are a grip of the shell's (`gripSync`), whatever the app does. To the core they are tiled windows still and
  `tiles_` says who is on which workspace: only the rectangles are the plugin's (`freeRects_`, frame and all, by `tileRects`; kept while tiled) and nothing is ever full (`mainSpace(true)`). `stackSync` shares the height up to the window level out
  evenly by who was used last (`stackZ_`, `restZ`/`windowZ`); the core goes by those heights alone (`crates/compositor/src/render/stack.rs`): MS_MATERIAL_STACK glass shows the windows below from a blurred picture kept per window
  (blurred again only where something below changed; moving the top window blurs nothing), shadows are nine-patches with one height a channel, made once and stretched (moving and resizing make none), and over four windows each has
  a dark line round it. A window with a height of its own that isn't one of `Stacks::of`'s isn't in it. `msg plugin floating [set <workspace> on|off]` (`set`: tests only). Tests: `scripts/probe/floating.sh`, what it costs: `scripts/probe/floating_cost.sh`.
- The scratchpad is a plugin package (`packages/scratchpad`, `dev.stillwater.scratchpad`: app.wasm in
  `stillwater-app` on the PiP layer, shell.wasm for its palette group), enabled by default as a preinstalled
  package; the built-in one is gone. Preinstalled packages (`$PREFIX/share/stillwater/preinstalled`, the scratchpad
  and Tidebar; docs/plugins.md "Preinstalled packages"): shipped, never removed, but run as a third party's
  (blinded, sealed); only an image signed by the shipped copy's key and newer goes over one ("Uninstall updates").
  install.sh signs them with `.secrets/signing.key` (or `STILLWATER_SIGNING_KEY`). Build `packages/scratchpad/build.sh`, test
  `scripts/probe/plugin_scratchpad.sh`. Plugin palette groups, app `layer`/`place`, IME in apps:
  docs/plugins.md ("Command palette", "Apps").
- The music player is a preinstalled plugin package (`packages/music`, `dev.stillwater.music`, enabled by default): the
  `media` interface (`sdk/wit/media.wit`) is played by `stillwater-app` (`tools/app-host/media.cpp`:
  libmpv, libavformat tags, covers; `mpris.cpp`: MPRIS + TrackList, its name held only while the queue
  has something). docs/plugins.md "Playback".
- Video (`sdk/wit/video.wit`) plays in the system's video player, a system package in a process of its own: `packages/player` (`dev.stillwater.player`: picture and
  controls, WASM) on `tools/app-host/player.*` (org.myshell.Player, mpv, links and cookies; `sdk/wit/player.wit`, for a system package with `"layer": "video"` only). D-Bus starts it
  (`org.myshell.Player.service`), it ends by itself after the last stream. The shell has no mpv: it places the window (`films_` in roles/pip.cpp; `MS_INPUT_KEYLESS`: the keyboard only in
  full screen). MPRIS: `libs/services/services/player_bus.*` (`org.mpris.MediaPlayer2.stillwater_video`, named after the owning app; none when Open gives `mprisName`). In headless
  sessions headless-shell.sh sets it up when it is built (`packages/player/build.sh`; `MSC_NO_PLAYER=1`: without). docs/plugins.md "Playback". Test: `scripts/probe/video_player.sh`.
- The app SDK (`sdk/docs/apps.md`, the guide for authors with no checkout; `sdk/scripts/build-app.sh`,
  `stage-app-sdk.sh`; `sdk/examples/app-starter`): `make -C sdk app-sdk` packs it, install.sh installs it in
  `$PREFIX/share/stillwater-sdk`. Keep apps.md in step with any app-visible change. Test:
  `scripts/probe/app_sdk_standalone.sh`. Making a bar: `sdk/skills/stillwater-bar/SKILL.md` over `sdk/examples/bar-starter` (Skiff),
  shipped in the SDK with Tidebar's sources; keep it in step with bar-visible changes.
- Content controls (tiles, shelves, hero, backdrop, rating, media rows, disclosure, page states, skeleton, card,
  `ease`): `libs/ui/ui/kit/media.*`, reached by apps through one op-coded ABI entry (`swr_host.control_ex`,
  `swr_control_call` in swr.h; `cbControlEx` in libs/plugins/plugins/draw.cpp; `State::ctl` in plugin-runtime
  state.rs; WIT `controls` in sdk/wit/ui.wit). A new content control is a new `SWR_CONTROL_*` op, not a vtable slot.
  Watchlist (`~/Workspace/Stillwater/watchlist-app`, `./build.sh`) uses them all; test `scripts/probe/plugin_watchlist.sh`
  (`TMDB_TOKEN=... `: the token goes only into the run's throwaway config).
- Text and pictures in the kit, for speed: `ui::Gpu` (libs/ui/ui/skia_gpu.*) keeps shaped text in two
  generations, wrap/elide results per (text, font, width, lines), and the shaper's fallback fonts per character
  (`ui/font_fallback.*`, no RTTI: a ★ the UI font lacks cost ~1 ms per new string). Apps decode pictures off
  their thread with `image.decode-later` (`draw::Decoder` in libs/plugins/plugins/draw.*). Frame stages:
  `STILLWATER_APP_PROFILE=1`, slow calls: `STILLWATER_APP_SLOW_MS=N`.
- Image Edit lives outside both repos (`~/Workspace/Stillwater_WM/imageedit-app`, Rust wasm app, `./build.sh` →
  `out/ImageEdit.swapp`, built against this checkout's `sdk/wit`). Its Files entry is `contributes.fileActions`;
  opened files, the picker and the clipboard: docs/plugins.md "Files menu, opened files, the picker and the clipboard".
- Video Edit lives beside it (`~/Workspace/Stillwater/videoedit-app`, the same way). What WASM can't do is the `montage` interface
  (`sdk/wit/montage.wit`, `tools/app-host/montage.*`, the filter graph in `montage_graph.*`): docs/plugins.md "Montage". mpv gets files there only
  by `Player::serveFiles`, never by path (an EDL or playlist under a video's name would open others). Tests: `montage_graph_test`, `serve_files_test`.
- Windows programs in Files: `tools/files-neo/windows_apps.*` (.exe/.msi by header; Wine, or Proton through
  umu-run, Lutris's copy found too; prefixes in `~/.local/share/stillwater/windows`: shared-wine, shared-proton,
  one per installer, or the prefix a program sits in, with a `.stillwater-runner` marker; logs in
  `~/.local/state/stillwater/windows`; "Add to Lutris" writes a script for `lutris -i`). Pref `windowsRunner`
  (auto|wine|proton) in files-neo.conf. "Run isolated (Wine)" (menu `menu/win/isolated`, `winapps::isolatedCommand`): bwrap
  with the home folder a tmpfs, the prefix rw, the program's folder ro, only the display/audio sockets of $XDG_RUNTIME_DIR,
  no session bus, its own pid namespace; network and GPU kept. Not for Proton (umu's runtime is a bwrap container itself).
  Test: `windows_apps_test`.
- File stacks in Files (the original app's `files/stackstore.*`, ported): `tools/files-neo/stacks.*` (the store, Qt-free:
  `$XDG_DATA_HOME/myshell/stacks.json`, the original's format, read by agents as `stack://<slug>`; each window re-reads it
  on its 2 s tick), `stacks_ui.cpp` (the status bar's stacks button is the menu of stacks, menuTargetItem_ -8; an item's
  "Add to stack…" is -9; a stack opens as a location `stack://<slug>` in FsModel, its toolbar in the Recent strip's place).
  Apps' stacks (`sdk/wit/stacks.wit`, `tools/app-host/stacks.cpp`): read-only stacks of an app's storage files, published
  to `$XDG_RUNTIME_DIR/stillwater/app-stacks/<package>.json`; files added to one are offered to the app (`--offer`), which
  takes or turns down each (docs/plugins.md "Stacks in Files"). Tests: `stacks_test`, `scripts/probe/files_stacks.sh`,
  `scripts/probe/files_app_stacks.sh` (Image Edit). They last as long as the app's process ("pid"). Items with `editable` go out to another
  app as a copy (`--stack edit|done|discard|closed`, `stack-edits/`, `editStackItem` in stacks_ui.cpp); what comes back is the app's to take or refuse.
- Folder pages in Files (a folder's right-click page): `tools/files-neo/folder_page.cpp` (a small icon whose click is
  the Look popover; the menu's first group as buttons, the rest as icon buttons: `pageActions(..., compact)`; What's in
  it, Clean up, Largest, Recent, Inside), from one walk on its own thread, `folder_survey.*` (Qt-free: bytes by kind,
  top-level largest/recent, and for a downloads folder, by XDG name or contents, the clean-up groups: installers
  already installed (`Packages::inspectFile`), archives extracted beside them, stopped partials, byte-equal duplicates,
  unused 90 days; each file in one group; only ever moved to the trash). Other items keep page.cpp's hero layout.
  Tests: `folder_survey_test`, `scripts/probe/files_folder_page.sh` (CLICKS="x,y,name ..." window-relative,
  "k:CODE.CODE,name" types evdev codes).
  Every item's page (not a selection, the trash or an archive) docks the terminal, folded on each page; only a command
  given to it unfolds it. The "Owner and permissions" card (`page_perms.cpp`: owner, group, last opened, a 3x3 mode grid;
  yours chmods at once, another's gathers a mode for `sudo chmod` / "Make it mine" `sudo chown` typed into the terminal)
  and "Where it came from" (`pageSourceCard` in doc_page.cpp: the tracker's writer, else the file's
  `user.stillwater.source` that settingsd's files service stamps, and the link) are on every page.
  Its terminal, docked under the page: `tools/files-neo/page_terminal.cpp` (one shell per window, started on unfold,
  `cd`s to the folder shown only at an idle prompt with nothing typed; a click in it takes every key, a click elsewhere
  gives them back) on `kit::Terminal` (`libs/ui/ui/kit/terminal.*`, its own library `sw_ui_terminal` so the
  interface layer never links it: pty + reader thread, libvterm on the window's thread, Skia cells in fontconfig's
  monospace, scrollback, selection, Ctrl+Shift+C/V, alternate screen, mouse modes). libvterm 0.3.3 is vendored
  in `vendor/libvterm` with two fixes of ours to its resize (README.stillwater: source, checksum, fixes). Tests: `terminal_test`, `vterm_resize_test`.
  Project folders (a git repository, CMake, Cargo, npm, Meson, Go, Python, Make): `tools/files-neo/folder_project.*`
  (Qt-free; the Git card and "Run in the terminal" pills from build files and executable *.sh; a change row runs
  `git diff` below; the card re-reads when the terminal goes busy → idle; such a page opens the terminal unless folded).
  Git safety: always `--no-optional-locks -c core.fsmonitor=false -c core.hooksPath=/dev/null`, and no git at all when
  the repository's own config has `[filter…]`, `[include…]` or a command for fsmonitor (it would run its programs).
  Tests: `folder_project_test`, `PAGE=Projects/demo scripts/probe/files_folder_page.sh`.
  Photo folders (XDG Pictures/Videos, a photo-ish name, or 60%+ pictures and videos at every level): the survey dates each
  (EXIF DateTimeOriginal from the first 64 KiB of JPEG/TIFF raws, `parseExif`; else `dateFromName`; else mtime), counts
  months and cameras, keeps the 24 newest (a click: the viewer over them); its clean-up is copies anywhere under it and
  screenshots 90 days old. Wine/Proton prefixes (drive_c + system.reg): `tools/files-neo/folder_wine.*` (Windows version,
  bitness, runner from the `.stillwater-runner` marker, programs from Start menu .lnk files (MS-SHLLINK LinkInfo, else the
  relative path; never through a Desktop linked to $HOME) else Program Files' .exe; a click: `runWindowsProgram`;
  winecfg/regedit/`wineserver -k` go to the terminal through `toolCommand`). The terminal's commands go in with
  `kit::Terminal::sendWhenQuiet` (a fresh shell isn't at its prompt yet). Tests: `folder_wine_test`, `folder_survey_test`,
  `PAGE=Pictures` / `PAGE=Games/acme` with the probe.
  Very large folders (10 GB or 20,000 files, `Options::bigBytes/bigFiles`): a squarified size map of its entries and,
  inside its folders, theirs (`survey::Big`; a click opens that item's page), the 10 largest files at any level; clean-up
  `build` (what projects rebuild: node_modules beside package.json, CACHEDIR.TAG, CMakeCache.txt, meson-info,
  __pycache__, venvs, tool caches; the outermost only) and `oldbig` (100 MB+, a year unused). Unsorted folders (30+ loose
  files of 3+ kinds, a Desktop of 15+; not code-heavy, not a project or prefix): a tidy-up plan by kind (a folder already
  there by a usual name takes its kind) or by month/year, carried out by `ops::tidy` (renames in place; UndoStep::Tidy
  also removes the folders it made, when empty). Probe: `PAGE=Archive` (sparse files), `PAGE=Desktop`.
  Document pages (PDF, Markdown, text/code, Office: `doc::kindOf`): `tools/files-neo/doc_page.cpp` (the document on the left,
  live: PDF pages by pdftoppm on one renderer thread, a page strip, find over `pdftotext -bbox` words; Markdown formatted or
  plain; text in monospace with line numbers; an Office file's pages are a PDF LibreOffice makes headless, own profile, cached
  in ~/.cache/stillwater/doc-pdf; without it a .docx/.odt shows its text; Up/Down/PgUp/PgDn/End scroll the preview, then the
  page) and a panel (actions, About, Properties, Tags and a note, where it came from, Related). `doc_info.*` (Qt-free): what's
  read (pdfinfo, zip docProps/meta.xml with zlib, front matter), tags (`user.xdg.tags`, Dolphin's comma list; the note is
  `user.xdg.comment`), `writeProps` (PDF through exiftool, Markdown's front matter ourselves; a new file renamed over it, date,
  mode and user attributes kept, the old one hard-linked into ~/.cache/stillwater/doc-undo for `UndoStep::Replace`; Office
  properties are read-only). Fields: focus 7 find, 8 a property, 9 the tag input, 10 the note. Tests: `doc_info_test`,
  `PAGE="Documents/Quarterly report Q3.pdf"` (notes.md, thumbnail.cpp, "Lease agreement 2027.docx"; `FAKE_SOFFICE=1`) with the
  probe. The full tags feature (index, sidebar, views) waits until every file type has its page.
  Picture and video pages are document pages too (`doc::Kind::Picture/Video`, the same panel, tags, note, origin, related):
  `tools/files-neo/media_page.cpp` puts the picture (decoded off-thread, ≤4096 px; fit, zoom at the pointer with the wheel,
  + − 0 1, drag to pan, R turns the view only) or a player where the document goes. The player is the page's own mpv
  (`pageVideo_`, made off-thread on the first video page, drawn as the viewer draws it, stopped when the page moves off
  videos, gone with the page): seek bar with chapter marks, Space/K, J/L ±10 s, M, C, speed, a frame saved beside it by
  ffmpeg, and "Resume from" where it was left (`$XDG_STATE_HOME/stillwater/files-video-positions`, kept only when it moved
  that visit). Panel cards: Camera, Where it was taken (OpenStreetMap link), Sound and subtitles (mpv's aid/sid), Chapters.
  `media_info.*` (Qt-free): header sizes (PNG/APNG/JPEG/GIF/WebP/BMP), EXIF through folder_survey's reader (lens, exposure,
  ISO, flash, orientation, GPS; RATIONAL or DOUBLE), ffprobe `-of flat` (tracks numbered as mpv numbers them, MP4 `name`
  as a title, cover art skipped, rotation), subtitle files beside it.
  Full screen on an item's page is the gallery only (`pageGallery`, the header button and F11; disabled on other pages):
  MediaViewer `open(..., gallery=true, startAt)`, the folder's pictures and videos only, the wheel or a sideways scroll steps
  (Ctrl+wheel zooms), a video carries on from the page's position; leaving full screen (Esc, F, from outside) closes it, and
  the page follows to the item it ended on (`galleryFromPage_`). The viewer's kinds use the folder's MIME types (`navMime_`). Tests: `media_info_test`,
  `PAGE="Pictures/2025 Lisbon/Tram 28.jpg"`, `PAGE=Videos/conference-talk.mp4` with the probe.
  Audio pages (`doc::Kind::Audio`): `tools/files-neo/audio_page.cpp` (the cover over a wash of itself, its menu: a picture
  in the folder, Files' own picker, Save as cover.jpg, put in / remove from the file; a waveform seek bar on the page's mpv,
  `audio-display=no`; lyrics from a .lrc beside it or the file, timed lines follow; the Track card views and edits 12 tags,
  focus 8 over `du.props[12]`; "On this album"). Saving (`doc::writeAudio`, ffmpeg `-c copy`, renamed over, the date becomes
  now on purpose, undo a doc-undo hard link) applies album fields and the cover to the album's other tracks by default
  (`media::albumTracks`, ticks per field); one UndoStep::Replace for all. MP3 ID3v2.3, FLAC/M4A attached pictures, Ogg/Opus
  stream tags and METADATA_BLOCK_PICTURE (re-added on each save); WAV and others read-only. `media_info.*`: `readAudio`,
  `tagArgs`, `waveform`, `coverBeside`, `parseLyrics`. Headless playback: `MYSHELL_MPV_AO=null` (libs/video player.cpp).
  Probe: `PAGE="Music/Mira Vale/Harbour Lights/03 - Night Ferry.mp3"`, `PAGE="Music/Quiet Machines/Orbits.flac"`,
  `PAGE="Recordings/Voice 2026-11-30 09.14.m4a"`.
  Archive pages (`doc::Kind::Archive`: zip, 7z, rar, tarballs, .cbz/.cbr/.cb7, split `.001`/`partN.rar`):
  `tools/files-neo/archive_page.cpp` (the list with breadcrumb, a double click Browses at that folder; a peek bar shows a
  picture or a text file's first lines; a comic book shows a spread and a page strip, ←/→; notices: the password field
  (a password that opened it goes to the keyring with Remember), a checksum file beside it, extracted already (beside it,
  names and sizes compared), names that would land outside, missing volumes, loose items; cards: What's in it, Largest
  inside, Check it (`7z t`)). Leads: Extract here / to “X”, Browse as a folder (the FUSE mount), Extract to… (the picker).
  `archive_info.*` (Qt-free, namespace `files::arch`): `read` (7z `l -slt`; a compressed tarball through `tar -tv
  --full-time`, as 7z sees only the inner tar, so its Packed column is blank), `checksum`, `peek`, `test`, ComicInfo.xml.
  The FUSE helper `myshell-archive` (browse as a folder, changes saved back into the archive) is ported Qt-free into
  `tools/archive/` (with `sevenzip.*`, `sw_sevenzip`, shared with the page); built only when pkg-config finds fuse3,
  next to files-neo in the build tree, installed by install.sh (`libfuse3.so.3` is in scripts/dist/system-libs.txt).
  Tests: `sevenzip_test`, `archive_info_test`. Probe: `PAGE="Archives/Lisbon 2019.zip"` (extracted beside it),
  `tidepool-2.4.1.tar.gz` (checksum), `"Tax 2025.7z"` (password hunter2, names hidden), `"Static Harbor 04.cbz"`,
  `patch-notes.zip` (a `../` name); 85-100 s `SECONDS_RUN`.
  Package pages (`doc::Kind::Package`: .rpm, .deb, .flatpakref, .flatpakrepo, .flatpak bundles): `tools/files-neo/package_page.cpp`
  (notices first: installed/newer/older, the wrong family or architecture, the signature (`rpm -Kv` against the system's keys;
  dnf doesn't check a downloaded file's by default), software sources it adds (repo files in its files or its scripts; a
  flatpak remote), scripts run as root ("Show them"); then the app's icon, name and description; tiles: Apps (Open once
  installed), Commands, Services, a bundle's permissions, runtime, other files; "Every file it puts"). `packages.*`: cheap
  `inspect` (menus, the downloads clean-up) vs detailed (the page: files, scripts, signature, icons unpacked by rpm2cpio | cpio
  or Files' own ar + tar into ~/.cache/stillwater/pkg-icons); a .deb is read without dpkg (so on Fedora too); bundles are
  GVariants read with glib. Install / Update / Uninstall are typed into the page's terminal (it docks on package pages too, in
  the package's folder): `sudo dnf install ./FILE` (rpm-ostree on Atomic, zypper, `sudo apt install ./FILE`; pkexec without
  sudo rights), `flatpak install --from/--bundle`, `flatpak remote-add --from`; never -y. When the terminal is back at its
  prompt the package is read again and the outcome said (`pkgRun_`, `packageTermIdle`). `STILLWATER_PKG_SYSTEM=rpm|deb` stands
  in for another distribution. Tests: `packages_test` (rpm's outputs canned: no rpm here). Probe: `PAGE=Software/<file>`
  (harbour-viewer_2.4.1-1_all.deb, org.gimp.GIMP.flatpakref, flathub-beta.flatpakrepo, Tide-2.1.0.flatpak); `FAKE_FLATPAK=1`
  puts a stand-in flatpak on the PATH (Tide 2.0.3 installed) so Install/Update run headless.
  Windows program pages (`doc::Kind::Windows`, .exe/.msi by name; the contents say if it really is one): `tools/files-neo/win_page.cpp`
  (notices: no runner → Install Wine (`dnf/apt/zypper install wine winetricks` in the page's terminal), ARM64-only, an installer
  whose own prefix already holds programs ("Installed already", Open, trash), inside a prefix, the last run's log: missing DLLs →
  winetricks verbs typed into the terminal (`wininfo::winetricksCommand`; done ones read back from the prefix's winetricks.log),
  Wine Mono, a crash; then the .exe's own icon, product, company, version; tiles Runs with, Its Windows, Installed in it, Last
  run; "What it printed" shows the log, wrapped). The panel's leads are the menu's (menu/win/*). `win_info.*` (Qt-free,
  `files::wininfo`): PE headers (machine, GUI/console, .NET, DLL, link date, Authenticode presence, not checked), VERSIONINFO,
  installer makers (Inno, NSIS, InstallShield, WiX Burn, 7-Zip SFX, Squirrel), an MSI's SummaryInformation from its Compound
  File, Wine log parsing (DLL → winetricks verb). Read on the window's thread, again every 2 s if the log or prefix changed
  (`winPageFor`). Tests: `win_info_test`. Probe: `PAGE="Windows/Harbour Tide 2.1.msi"`, `Windows/acme-setup.exe`,
  `Windows/winemine.exe` (`FAKE_WINETRICKS=1`: a stand-in that only records the verb), `Windows/nvngx_update.exe`.
- Files plugins: `tools/files-neo/plugins/wasm_plugin.*` runs packages' `files` parts (docs/plugins.md "Files providers"); no `.so`
  is loaded, Settings' own two only from root-owned folders. What a plugin may name, mount and read is `cloud_mounts.*`
  (the `mounts` permission; nothing the plugin says is trusted), the sign-in listener `oauth_listener.*`; secrets come from
  `host.random-bytes`. Tests: `cloud_mounts_test`, `scripts/probe/files_hostile.sh`.
- Files' navigation tree (the right pane): `tools/files-neo/nav_tree.*` reads folders on threads, one job at a time per mount (listing first, the
  arrows after), and watches what it listed (inotify), so only a changed folder is read again; nothing in the tree may list a folder on the window's
  thread. Its roots besides Home and Computer: removable, network and cloud mounts and unlocked vaults. Its rows take drops (`treeRects_`); whether a
  folder is writable is asked at the drop (`performDrop`; refused: the drag ends cancelled). Test: `scripts/probe/files_tree.sh`.
- Vaults (Files' Vault, encrypted folders): `tools/vault/` is `myshell-vault`, a Qt-free port of the MyShell repo's
  (same v2 format, byte for byte: `format.*`, `cbor.*` as QCborValue writes it; libcrypto and libargon2 dlopen()ed in
  `crypto.*`, release-safe) serving a vault folder as FUSE. It follows its uploads (Google Drive: the private
  myshell-drive's `user.myshell.drive.pending` per object; elsewhere an fsync each), writes `<state>/status.json`,
  holds `suspend-hold-vault-*` while busy, shows a tray icon (`tray.*`: SNI + dbusmenu on sd-bus; Open, Lock), and
  stays after locking until uploads finish. `--check` (read-only, password) and `--info`. The plugin
  (`tools/files-neo/plugins/vault_plugin.*`): Drive vaults found in a mounted Drive (`<drive>/vault`, keyed by email),
  folder vaults in `~/.config/myshell/vault/locations.json` ("Make a vault here" / "Open vault" in a folder's menu,
  Settings > Vault), progress from status.json. Tests: `vault_format_test`, `vault_tray_test` (dbus-run-session),
  `dbus-run-session -- python3 tools/vault/tests/vault_e2e.py` (FUSE; `MYSHELL_VAULT_PLACE=drive` fakes Drive),
  `scripts/probe/files_vault.sh` (CLICKS `k:C.S.23,tree`: Ctrl+Shift+I). An unlocked vault is named, not shown by its
  mount point: the plugin's `namedRoots()` (Files plugin API v2, `NamedRoot`; v1 plugins still load) gives the address
  bar's first crumb, Up stopping at its root, the details' Location and a root of its own in the navigation tree.
- Thumbnails: `tools/thumbnailer/` is `myshell-thumbnailer`, a Qt-free port of the MyShell repo's (same records:
  `vault::thumb::Record` CBOR, ThumbHash in `thumbhash.*`, WebP poster 256 px, a video's storyboard sprite). Skia decodes
  pictures (sampled, EXIF-turned; camera RAW by its embedded JPEG; SVG), poppler's pdftoppm/pdfinfo PDFs (a vault's in a
  memfd), FFmpeg (dlopen()ed: the system's, else MYSHELL_FFMPEG_SUFFIX's; no libswscale, frames converted from any pixel
  format FFmpeg describes) video, audio covers, HEIC/AVIF/TIFF. `--fd N` serves `{op:job, name, size}` (the client hands
  over the bytes: the vault) or `{op:job, path, id}` (Files' `libs/ui/ui/thumbnail.cpp`); `FILE [DIR]` tries one. Both
  find it beside their own executable, then on PATH. Test: `thumbnailer_test`.
- The kit's own pictures are built in, no icon files are shipped: the folder and the trash are SVGs in
  `libs/util/util/kit_svg.cpp` (`icons::folderSvg`, `bundledSvg`; also the session icon theme's folders and the Files app
  icon, `tools/files-neo/data/myshell-files-neo.svg` = `tintSvgBlue(folderSvg())`); the folder-open Lottie starts from the
  same shape. File types are cards with a Material glyph (`icon_theme_spec.cpp`). Other names come from the system's themes.
- Window and .exe icons:
  - `libs/util/util/pe_icon.*` reads an .exe's own icon (PE resources; PNG or bitmap; a small zlib PNG writer;
    cache `~/.cache/stillwater/exe-icons`). Files' thumbnails use it (`thumbnail.cpp` processExeJob).
  - `iconPathLocal` (util/icons.cpp) tries, in order: the desktop file by name; `StartupWMClass` (Wine's menu
    entries); a theme icon by the id; for `*.exe` ids, the running process (cmdline + WINEPREFIX → the exe);
    then the window's own icon (`setOwnIcon`).
  - The core implements xdg-toplevel-icon-v1 (`toplevel_icon_commit` in plugin/mod.rs; ABI:
    `ms_module.window_icon`, `Plugin::onWindowIcon`, replayed after a reload). The plugin writes the picture to
    `$XDG_RUNTIME_DIR/stillwater-window-icons`. xwayland-satellite 0.8.3 doesn't pass on X11 `_NET_WM_ICON`, so
    Wine windows get their icon from the running-exe lookup (the window's own process first, `setExeProcess`
    from the X11 pid lookup; else any running process of that exe name).
  - Test: `pe_icon_test`.
- Stillwater's own network (docs/network.md): our parts reach the internet through root's `stillwater-netd` (`system/net`; no network of its own, `stillwater-net-dialer`
  connects for it): `net::Via via(curl, "maps.tiles")` before the transfer (`libs/net`). A part that needs the internet gets a line in `libs/net/net/endpoints.hpp`; never a plain curl
  transfer. Not installed: direct; installed and down: refused. Plugins go through it too: `Net`, and mpv by a password proxy (`libs/net/net/proxy.*`); `tools/app-host/outside.*` then locks
  `stillwater-app` out of the network in the kernel, so what an app opens for the person goes through `Outside::start`, never a fork of its own. After a transfer: `via.done(rc)`, before the handle's cleanup
  (Settings' "Record"). The log (`system/net/usage.*`, 35 days, host and bytes only) and the switches: Settings > Connections > Stillwater network (`pages/system_network.cpp`, `net_broker.*`); Data usage learns whose the broker's bytes are by `net::Watch`. Headless sessions have none (`STILLWATER_NET_SOCKET=-`).
  Rules for hosts and addresses: `libs/plugins/plugins/net_rule.*`, shared by both. Which way (`system/net/ways.*`: sw0, one interface, a proxy, not on metered), another server for a part of ours (`net::urlFor`; the endpoint's `replace`), root's `/etc/stillwater/network.json`: `policy.hpp`.
  Devices on the local network: `libs/net/net/mdns.*`, asked by the dialer (`FIND`). `sw0` (`system/net/adapter.sh`, off as shipped: `stillwater-system-setup sw0 on|off|status`) is an interface of its own for seeing this traffic apart; it must never cost a connection nor make the machine a router.
  Tests: `system/net/tests/daemon.py`, `accounts.sh`, `adapter.sh`, `sw0_systems.sh` (podman), `tools/app-host/tests/outside.py`.
- An app's own protocol (docs/plugins.md "Sockets"; `sdk/wit/sockets.wit`, `tools/app-host/{sockets,endpoint_card}.*`): the system decides only where to, the manifest's
  `endpoints` (a known address, or `ask`: the person types it on the host's card, or with `find` picks one found on the network), kept in plugins.json; rule `tcp://host:port`. The host's own windows over an app are `HostWindow`s (`host_window.hpp`).
- App storage (docs/storage.md): each app's own encrypted space, the files folder id `"app"`. The images
  are LUKS2 files opened by root's `stillwater-storaged` (system/storage), unlocked at sign-in by
  `pam_stillwater_storage.so`, and handed over as descriptors (no path reaches them). Files opens one only
  to show its app's stack (never a place in the sidebar), and a udev rule keeps the images out of udisks (Nautilus). The installer is `stillwater-app --install IMAGE` (tools/app-host/installer.cpp).
  Sealed settings (docs/storage.md "Sealed settings"; `system/storage/settings.hpp`: the table of who may what; `libs/plugins/plugins/sealed_settings.*`): the agent's model, keys and history, the capture list. A setting another program would
  gain something by goes there, never into a plain file; locked is an error to say, never a reason for a default. Settings and the web agent are mode 711 for it: the interface learns who they are from the daemon (`exeOfPid`).
  Who may open one: only a process with a pass from the setgid `stillwater-storage-pass` (`storage_pass.cpp`), which
  stillwater-app and Files exec at start (`storage::becomeTrusted`, first in main); both are installed mode 711 (not
  readable, so not traceable): keep both. The interface's process has a pass too, for saved values' keys only,
  and only while it runs root's installed interface layer (`prove()` in plugin/split/process.cpp; also 711); with `interface=core` widgets can't save. Tests: `system/storage/tests/identity.sh`, `tests/setup.sh` (podman).
- Compiled plugins (docs/plugins.md "Compiled plugins"): never compile WASM in a long-lived process where the compile service's folder can be read
  (`swr_set_compiled_dir`; what it is asked for: `precompileEnabled` in tools/app-host/compiled.cpp): the compiler leaves hundreds of MB behind. Bars not in use
  sleep (`Host::Impl::sleeps`/`wake`, ext_host.cpp). Test: `scripts/probe/plugin_sleep.sh`.
- A package's icon and square picture (manifest `icon`, `preview`: shapes in the theme's colours and roundness; docs/plugins.md "Icon and preview"):
  `libs/plugins/plugins/preview.*` (`sw::plugin_preview`), used wherever packages are listed. Test: `scripts/probe/plugin_preview.sh`.
- Package signatures (docs/plugins.md "Signed packages"): `libs/plugins/plugins/signature.*` (Ed25519, member `SIGNATURE`),
  `image::signer` (checked, cached), `image::claim` (who may replace what: every install path asks it), plugins.json
  `publishers`; stillwater-app runs a signed app's checked bytes from a memfd (`checkedCode` in main.cpp) and the storage
  daemon keeps each space's key. Tests: `plugin_package_test`, `scripts/probe/plugin_imageedit_update.sh`.
- What flies past a bar (minimize, restore, a carried window) in that bar's glass: never blurred per frame. Its still is blurred once (`libs/shell_ui/shell_ui/base/glass_still.*`, a few
  sizes) and drawn along the flight on a canvas the core lays only into the bars' glass (ABI `glass_view`: ONLY for the stand-in, UNSEEN for the live window it stands for;
  `Fx::motion` in render/mod.rs). Users: `carry_icon` (drag, straight minimize), `ext_bar`'s flights (the bar's own mesh), `roles/glass_stills.cpp` (a window growing back; its clips as item_reveal springs them, in the item's px; pictured again at most every 50 ms when it draws on the way). A new
  flight over a bar needs one too. Test: `ONLY=flight scripts/probe/plugin_maclike.sh` (counts the blurs).
- A tiled window's drag, window -> card -> window (`roles/tile_drag.cpp`, `libs/shell_ui/shell_ui/base/carry_icon.*`): three things take over from one another (the window, the carried canvas, the window with
  the card's body over it, `landLook`), each from where the one before is, also half-way (`heroNow`, `CardHero.had`, `again_`: pressed again while it lands). `host.glassFrom(to, from)` hands
  the glass on, however far it had turned from one blur to the other (`Fx::glass_mix`, `Share` in render/mod.rs: as dense all the way). Never ask the core anything (`nodeTexture` of a new
  snapshot) between hiding one and showing the next: a question ends the batch, and the core may draw half a change (the bright flash). A canvas whose outline moves says it in its paint
  (`CarryIcon::outline`), not when it asks for one: a paint may wait a frame. Test: `scripts/probe/drag_glass.sh` (every frame recorded: `MYSHELL_CORE_HEADLESS_RECORD=DIR`, while `DIR/on` exists).
- A window's titlebar, every window of ours: `libs/ui/ui/kit/window_chrome.*` (round window buttons, tools in capsules, `barSlots`: what is left between them, `barGround`). Two styles: *split* (Files, Settings, a frame
  with `"split": true`, as Music: the side pane goes up to the window's top in the shelf's material, the bar over the content alone; folded to a rail the bar runs over it) and *shelf* (the bar over all: other frames, the shell's own titlebars).
  Where the buttons are is `Theme::windowButtons` (`util/window_buttons.*`; `[WindowButtons] layout` in TelemetryService.conf, GNOME's syntax; Settings > Windows > Window buttons), followed live: never assume the right end, ask
  `windowButtonsEnd()`. settingsd (`svc/window_buttons.cpp`) keeps GNOME's `button-layout` and KDE's kwinrc the same, whoever changes one; GNOME's shipped `appmenu:close` isn't taken over. Tests: `window_buttons_test`,
  `tools/settingsd/tests/window_buttons.py`, `scripts/probe/window_buttons.sh`.
- Titlebars of ours (`roles/decoration.cpp`; a window that asks xdg-decoration for the server's side): 52 px over the window (`shell_ui/base/window_frame.*`, drawn with the kit as Files' and Settings' are),
  and nothing else of it ours: the bar alone has glass, in the theme's `windowBar` at `surfaceOpacity.bar` (`Theme::titlebarOpacity`), a clear slab under both casts the one shadow, the window is square under the bar
  (ABI `item_frame`: the px over it that are its bar, a radius per corner). Maximized the bar stays, square (a floating one is placed by `decorationMaximized`); in full screen it goes. In flight the bar rides the
  window (`decorationRide`: attached, cut by the same reveal); a carried or minimized window's picture has it drawn on (`decorationCarry` -> `CarryIcon::titlebar`). A box of such a window is its content's (`windowBox`) or the
  two's (`decorationOuter`): say which. On a plugin's own window motion the bar comes back as it lands. Test: `scripts/probe/titlebars.sh`.
- Tiling: `plugin/stillwater/roles/lanes.hpp` (the model; no dependency but `ms_rect`): a workspace is a row of lanes, each a
  stack of tiles (columns; rows on a portrait screen; `flipped`). `fits()` is asked by everything (`place`, `dropAt`, `refit`,
  dividers), so no tile gets smaller than the cell or its window's own min size (ABI `window_min_size`, `ownSizes_`). New windows
  fill Comfortable. `roles/tile_tree.hpp` (`TileTree`, one per workspace and extra monitor) adds the space it's in and the stash
  (it reads the old dwindle stash too). A drag (`roles/tile_drag.cpp`) asks `dropAt()` for the whole layout a drop would leave:
  the outlines travel to it (`dragPreview` → `dragOutlines`; overview and monitor previews the same way) and the drop commits
  that very one (`TileTree::take`). `msg plugin tiles` prints `|1|2,3|` (columns) or `=1=2,3=` (rows).
  Tests: `lanes_test`, `tile_capacity_test`, `scripts/probe/tile_lanes.sh`.
  The core's own `layout.rs` is still dwindle: the no-plugin fallback only.
- Dwindle lab (`tools/dwindle-lab`, standalone, not installed): builds the session's `lanes.hpp` on a scale model of any screen
  (ultrawide, portrait...): try a tiling change here first. `drag_motion.hpp` copies the drag's motion (its header maps each part to
  the plugin's function), `model.hpp` is the lab's screen, limits and workspaces. Starts from the running session's screen, bar and
  limits (`--no-live`: defaults); `--text`, `--compare`, `--shot FILE.png`.
  `cmake -S tools/dwindle-lab -B build/dwindle-lab && cmake --build build/dwindle-lab`.
- Split lab (`tools/split-lab`, standalone, not installed): can the interface be painted by a process of its own (the plan: a compositor
  that loads nobody's code)? A stand-in core shows a kit-drawn bar and popout over glass, painted in place, on a raster thread (today) or by
  another process into the core's dmabufs with sync_file fences; late and stale frames, core CPU, a hang, a crash. `--check` compares pixels,
  `--window` shows it. Run its cases alone (they are timed). `cmake -S tools/split-lab -B build/split-lab && cmake --build build/split-lab`.
- Audio lab (`tools/audio-lab`, standalone, not installed): can a window's sound be heard where the window is, up and down too, on earphones? (`engine.*`: measured ears (HRTF, libmysofa),
  a screen 100 cm away in a room with first reflections, a push forward, tone, distance; the app's stereo from the window's own edges, what both sides share taken out band by band (`Splitter`) and heard from its middle; each cue a switch, P goes round the presets.) Listen test: blind, up, middle or down. Watch test: the window slides in view, did the sound go with it? That one says what the session needs.
  Teach (L): each answer (up or down; behind, in the head, in front) changes five things of the ears (`learn.*`), kept; its test (K) mixes those with the first ones, blind. All answers: `~/.local/share/stillwater-audio-lab/answers.jsonl`,
  a JSON line each (`--data DIR`: elsewhere, for runs that aren't the person's). `--check` measures the engine,
  `--volume 0` for runs nobody is to hear, `--file SONG`, `--sofa EARS.sofa` (more than one: E goes round). `cmake -S tools/audio-lab -B build/audio-lab && cmake --build build/audio-lab`.
- Sound follows its window (docs/spatial-audio-plan.md; as shipped on for speakers, off for headphones, a switch each: Settings > Sound, `soundWindows` in pages/sound.cpp; the media card's toggle, `PopoutPlayer::follow`; `msg plugin spatial [[speakers|headphones] on|off]`; all through GET_SPATIAL / SET_SPATIAL / SPATIAL_APP in
  `glue/spatial_glue.cpp`, which alone writes `[Spatial]` speakers, headphones, engine, leftOut in TelemetryService.conf): `stillwater-spatial` (`tools/spatial`, libpipewire,
  beside the core, started by the shell when there is something to place) makes a sink a stream and gives it to the sound engine; it lets go when the socket closes.
  **The engine is a package** (`parts.spatial`, docs/plugins.md "Spatial sound engines"): ours is `packages/spatial` (panning, height by EQ, a minimized window's muffle, measured ears and a room on headphones; its sliders are its own page under Settings' list of engines), run by `tools/spatial/engine.*`; `pan.hpp` is only what is left without one.
  How something sounds, and a setting for it, goes in the package, never in the program or Settings. A window filling the screen, and a minimized one with that slider at 0, is left as it is, to the bit. It hears everything, so it gets no exit of any kind. The shell only says where: whose
  window a stream is (a browser's web apps: by its MPRIS player's title as each starts, `matchAll`; `playerWindow` is the same rule for the media card and the bar), and its place (as the camera shows it, so narrower in the overview), are `parts/sound_places.*` (rules, no core), the program and what it was told `parts/spatial_part.*`, windows' rectangles `glue/spatial_glue.cpp`. Taking a stream over or letting go is ~40 ms of silence.
  Root starts a person's WirePlumber anew each time they come on screen, and where streams are sent goes with it: the program says it again to the next one (`metadataGone`, tools/spatial/main.cpp).
  Where the window is while it moves the core tells the program itself, a page of memory written with each frame (`host.placeShare`, `crates/compositor/src/plugin/places.rs`, `libs/spatial/spatial/where.hpp`; carried: the card, `spatialLive`): never a message a frame. A browser's
  picture-in-picture window has what plays (`browserPip`, `pictures` in sound_places.cpp). Test: `scripts/probe/spatial_live.sh` (its delay and its cost too).
  A minimized window's sound is the engine's to muffle (`SPATIAL_MINIMIZED`: people minimize to hear an app as it is, so the slider's 0 stays), never `SPATIAL_FREE`; an app that plays on with its window closed is plain, `SPATIAL_PLAIN` (Music: "Plays in the background").
  A stream's pid is its own claim, else its connection's (`onClient` in audio_pulse.cpp): mpv's PipeWire output, so Files, Music and the video player, names none. A window on the screen itself that moves without a window event says `spatial_.viewMoved()` (pip.cpp). Headless sessions have it only with `STILLWATER_SPATIAL` set, on a PipeWire of the test's own. Our sinks and streams (`stillwater.spatial`) are left out in `audio_pulse.cpp`. Tests: `sound_places_test`, `stillwater-spatial --check build/plugin-pkg/dev.stillwater.spatial` (measures an engine; `--render` for listening), `scripts/probe/spatial.sh`, `spatial_apps.sh` (the video player, Files, Music), `spatial_web.sh` (a real Chrome, the overview), `settings_spatial.sh` (all `SPLIT=1`),
  `scripts/probe/spatial_program.sh`, all on a PipeWire of their own (`pipewire_rig.sh`), never this machine's.
- The core as the display manager (docs/split-plan.md sections 15, 16; installed, off: `stillwater-system-setup display try|on|off`, `system/display`: `on` is GDM's or SDDM's
  autologin into it; Settings > Login screen, `tools/settings/pages/signin.cpp`, explains and types the command into its terminal): the core in an account
  of its own (`STILLWATER_DISPLAY`), the login screen and who signs in are `plugin/split/relay.cpp`'s, root's `myshell-userswitchd` answers `PERSON <user> <token>` with a socket
  to `stillwater-person` (`plugin/split/person.cpp`, as the person: starts the interface, their programs and Xwayland, hands their connections on; ABI `person_set`, `client_add`,
  relay only). There the core can't read a home folder: what it needs of one goes as an open file. Several people may be signed in: each has a desk
  (`crates/compositor/src/desks.rs`: their windows, scene, lock and a `PluginHost` with a relay of their own); the core's own desk is the login screen. What
  happens to one that is away goes through `on_desk(uid, ...)`; what is data is swapped, what is a device's setting the relay says again (`said`). A new thing in `State` or
  `PluginHost` is a desk's or the screen's: decide which. What tells of the screen (clipboard, window titles) asks `users::sees_screen`. Each person has an input method slot of their own (`on_input_method`, `input_methods_trade` in protocols.rs): who is away hears no typing, gets no keyboard grab and makes no keys (`ONLY=typing scripts/probe/display.sh`). An interface hears `onDeskShown` (`policy/coming_going.cpp`): what is the machine's (lights, idle, suspend) isn't for who is away; password requests wait while away or locked (`awaySync`), its lock lets go of the reader (`EVENT:ON_SCREEN`), and nothing done in the background may ask polkit; its scripts see
  `STILLWATER_PERSON` and `/run/myshell/on-screen`, and lights go through `msg backlight` (the core has the seat). Sound, cameras and i2c go to who is on screen, by root:
  `system/userswitch/devices.*` (`ONSCREEN`). "Switch user": the lock's button, `SWITCH_USER`, request `switch_user`. `msg plugin show NAME|login` (as the core's account). The login screen looks like the lock screen of whoever is picked: their interface
  hands over theme, clock and lock screen theme (`glue/login_look_glue.cpp`, `util/login_look.*`; a setting the lock is to know before sign-in must be added there), kept in
  `/var/lib/stillwater-display/people/<uid>`; no code of theirs runs there. It opens as the people page (`draw_page` in crates/lock-view, `--people`): a card each, who isn't in as their lock screen; who is signed in is
  shown live on it by the core (`desk_pictures.rs`, ABI `node_desk`, relay only: `PICTURES`, `open`, `close` in relay.cpp), grows into the screen when chosen and shrinks back; no pixel of it reaches the login screen's process. Tests: `scripts/probe/display.sh`, `scripts/probe/person_lights.sh`, `system/userswitch/tests/daemon.sh`, `system/display/tests/setup.sh`.
- A core that goes, on the display (docs/split-plan.md section 18): `stillwater-person` stays with everything it started, asks root for a new socket (`AGAIN`: only the process it
  started, only once its core has ended; 30 s, two in ten minutes) and is handed to the next core after the password. The interface's stash comes along (`P_KEEP`, `P_KEPT`; a first line
  `again`): of its lines only those named in `comebackLine` (`glue/comeback_glue.cpp`) are taken, so a new stash line that is no window's or handle's goes there too. Windows are matched to
  their old places by `parts/comeback.*`; what ended is on a card, Open again; what such an app left running in its scopes is stopped before it is opened (`comebackClears`; never a terminal's or an IDE's). `msg plugin comeback`. A new build of the core goes on with `stillwater-system-setup display restart`: log in, no reboot (it doesn't count as one of the two; `ONLY=restart`). What a program does when its core goes: `scripts/probe/core_again.py` (`KEEP=1`,
  `REOPEN=1`). In a session's setup, what lives by its Wayland connection is started again in `on_new_core` (`data/stillwater-autostart`).
  Tests: `comeback_test`, `ONLY="again" scripts/probe/display.sh` (also `places`, `enough`, `vain`; `AS=` for a second copy of a part), `system/userswitch/tests/daemon.sh`.
- The go-between (`crates/between`, `stillwater-between PROGRAM`; docs/split-plan.md section 18, step 5): keeps a program's windows over a new core. A Wayland server to the program, a client to the
  core; its own wire (`wire.rs`), the protocols' tables only from the wayland crates. `conn.rs` passes on and notes, `again.rs` says it all to the next core. A global not in `tables.rs` is hidden from these programs:
  **a new or changed protocol for ordinary apps goes there too**, its setters into `keep()`, what ends with a core into `over()`/`lost_one()`. New object numbers go to the core in order only (`say_new`).
  On the display only: satellite (`person.cpp`), Files' service (`data/stillwater-session`), every launch but Flatpaks and snaps (`keptCommand`, `parts/keep_apps.*`; `-id` in `~/.config/stillwater/keep_apps.conf` takes one out). A tool run in a terminal behind it, and any app's `wl-copy`/`wl-paste` (`clipboard_tool`), gets `tables::brief()` too (the clipboard, layer shell): its connection goes with the core. Windows' pids: `programBehind` in `xPidFix`.
  Tests: `cargo test -p stillwater-between`, `scripts/probe/between.sh` (the clipboard, what is hidden), `scripts/probe/busy_start.sh` (what an app listens for late is lost: a `wl_seat`'s listener goes on in the registry handler, as it's bound), `keep_apps_test`, `BETWEEN=1 scripts/probe/core_again.py [CASE...]` (`USE=1`: typed into and clicked; `MOVES=1 KEEP=1`: the graphics card; `TIMES=N` cores), `ONLY=again scripts/probe/display.sh`.
- What follows a file (settings, theme, packages, the app list, the tray, notifications, the login screen's look) and what is looked at now and then: one timer, `glue/housekeeping_glue.cpp`, never a
  repeating one of your own. inotify wakes it (`parts/file_watch.*`); it goes every second only while something is unfinished (`houseBusy`) or just changed, every 10 s at rest, every 30 s while another's desk is
  on screen. A new look goes into `houseTick()`, its files into `houseWatch()`, what it waits for into `houseBusy()`; `houseSoon(ms)` asks for one. The stash is made again only after a hook that may have changed it: one that runs often and
  changes nothing `stashState` writes says `quiet_ = true` as it ends. `msg plugin paints` counts timers (headless). Test: `file_watch_test`.
- Styles (docs/styles.md): how the kit's controls look and move is data: `libs/ui/ui/style.*` (`Style`: the hover effect, press, selection, state strengths, curves, corners, each button's colours), a JSON file in
  `data/styles` or `~/.local/share/stillwater/styles`, chosen by TelemetryService.conf `[Style] name`, followed live by all that load the theme (`Theme::style`, null: built in; `ui.style()`). `Style`'s defaults are the built-in one and
  `data/styles/stillwater.json` says them all (the test compares). A new control asks `ui.style()` for its corner, looks and strengths, hovers through `stateLayer`/`hoverRipple`, never with numbers of its own; what a style needs becomes a
  general word there, checked in `parse()`. It never moves, sizes or words anything. Cards that ask for a password or a yes, and the lock, have none (`Theme::plain()`, `Ui::plain`, `loadTheme(t, false)`). `stillwater-style --list|--use|--check|--draw` (tools/style);
  A package's (manifest `contributes.styles`, a bar's own `style`; Mac-like's): `glue/package_style_glue.cpp`: only a click on the system's card puts one on (`STYLE_ASK`, or its bar chosen), then
  the kit reads a copy of it. Choose by `style::choose`, never by writing the name: a style may say where the windows' buttons are (`window-buttons`), and the next one puts them back.
  Settings > Theme > Style (`pages/style.cpp`; samples drawn in a style that isn't in force: `Ui::Styled`).
  Tests: `style_test`, `scripts/probe/styles.sh`, `scripts/probe/plugin_style.sh`.
  Window buttons and title bars are the style's too (`Style::buttons`, `titleBar`; `windowButtonPlaces`, `windowButton`, `barMaterial` in kit/window_chrome.*): never a size or colour of your own there.
- An app's icon: `iconPathFor(app id)`; while a plugin's bar with `sealed.appIcons` is in use that is the pack's picture, else the app's own on a tile (`parts/icon_pack.*`, `glue/app_icons_glue.cpp`, `setIconStandIn` in
  util/icons.hpp; docs/plugins.md "App icons"). `iconPathOwn`: the app's own, for a card that asks something and for icon names that aren't an app's. None or unreadable: `kit::letterIcon`, never a gap. Mac-like's pictures are GPL-3 files made by
  `packages/maclike/icons.py`: change the list there; a package says whose they are in the manifest's `credits` (Settings' Licences card). Tests: `icon_pack_test`, `scripts/probe/plugin_maclike_icons.sh`.
- A surface's own glass (ABI `node_glass`, `Host::nodeGlass`, `ms_glass_look`: lens, colour split, rim light, blur, tone; nothing springs, said each frame): menus (`Style::Menu`, `kit/menu_motion.hpp`: `menuProgress`, `menuCorner`; the
  desktop's has real glass, `Desktop::menuGlass`) and a bar's own popouts (WIT `popout-look`, `flight-look`; `WasmBarView::lookOp`, `PopoutLook`). A blur under 1 is that node's own `LiveBlur` of all under it (`own_blur` in
  render/mod.rs; over half the screen: the session's). Values are clamped by whoever takes them from a file or a plugin. Mac-like's `glass-menus` switch goes for both (`menu.glass.setting`, `bySetting` in package_style_glue.cpp).
  Test: `scripts/probe/menu_glass.sh`.
- Animations that go on for as long as they are seen (playing bars, breathing blocks) ask with `ui.wakeIn(kSlowFrameMs)`, never `wake()`: a kit frame paints the whole window again, at a monitor's 60 to 165 Hz. The app host
  heeds it (`movingAt()`, `AppWindow::repaintAt`) and slows an app down that asks for frames that change nothing (`Window::nothingNew`); a window nobody sees gets no frame callbacks and its commits draw nothing
  (`Wm::on_screen`; a minimized one is only transparent, `tucked_away`). Test: `scripts/probe/hidden_windows.sh` (SPLIT=1).
- The world mirror is behind by what the interface asked for a moment ago, also over several loops when it's a process of its own: an index or count that arrives may be from before its last insert
  (`syncWorkspaceUids`, `wsSpliced_`). Keep a workspace by its uid, never by its index, over more than one hook.
- Split interface (docs/split-plan.md; as shipped; `interface=core` in core-session.conf keeps it in the core from the next sign-in, `data/stillwater-session`): the interface layer in a process of its own. The core loads
  `plugin/split/relay.cpp` as its plugin, which starts `process.cpp` (`stillwater-interface`), which loads the usual `.so`; `wire.hpp` is what they say
  (read first), made from `abi.def`: a new function or callback in plugin.h needs its line there (`count.cpp` doesn't compile without). The core never
  waits for the process; dead, silent for 3 s or talking nonsense it is started again (`Host::apart()`, `stashSync()` keeps the stash current). In the
  plugin `getpid()` isn't the core: `host.corePid()`. Any probe with `SPLIT=1` (`cmake -S plugin/split -B build/split` first).
  `/proc/self/exe` isn't the core either: a program installed beside it is `besideCore(name)`. The process calls itself `sw-interface`. No node outlives its process, so none goes into the stash
  (`skiaBarCarried`; test: `ONLY="bar plugbar" scripts/probe/split.sh`). A new build loads
  beside the running one and takes over once it has (`LOADED`); both sides must be built from the same wire (`kBuild`).
  It draws into buffers shared with the core (`plugin/split/canvas.*`, `src/plugin/outer.rs`). What the interface may cost the core has limits
  (`room_for`, `time_for` in render/blur.rs): a new texture of a size it names asks them first.
  What goes with the pointer or the fingers says which position it was worked out for (`host.nodeFollow` before every rectangle of a dragged node or
  window, `host.cameraFollow` before a following `camera()`), and the core carries it on by itself until the grab or swipe ends: a rectangle sent
  without it stops that. A new kind of drag needs it too.
  Test: `scripts/probe/split_session.sh` (the installed session, from `./install.sh --stage build/stage`), `scripts/probe/split.sh` (crash, hang, drag, float, swipe, flight, reload, lock, `hostile.cpp`: 4 parts at once at most, `ONLY=`), `split_drawing.sh` (the same pixels as in the core); `scripts/probe/split_count.sh` counts what crosses.
- Parts of the interface (`plugin/stillwater/parts/`; docs/split-plan.md section 19: the way to `sw-wm`, `sw-shell`, `sw-services`): a part owns its state and is given what it needs; new
  features go in one, not into `Interface`. The bar is `BarPart` (`skiaBar_`, still used as the pointer it was; `dynamic_cast` wants `.view()`): to rebuild it call `skiaBarRemake()`, never
  `skiaBarStop/Start` (all of the Skia UI). Made and not seen for 6 s it is made again (`skiaBarLook`); seen is the core's `canvas_shown`, a paint proves nothing in a process of its own.
  `msg plugin skiabar [restart]`. Tests: `ONLY=barpart scripts/probe/split.sh`, `scripts/probe/clipboard.sh`.
- `crates/compositor/src/plugin/`: the Rust host.
  - `mod.rs`: load, reload, fallback, replay, world diffing, timers, key hook, commands.
  - `host.rs`: what each `ms_host` function does.
  - `bridge.rs`: protocol XML to runtime `wl_interface`s, globals, objects, request/event marshalling.
  - `sockets.rs`: Rust-owned listeners and connections.
  - `abi.rs`: `#[repr(C)]` mirror of `plugin.h`.
- A core that hangs: `crates/compositor/src/watchdog.rs` ends it after 15 s without an answer from the main loop and writes the main thread's stack to `$XDG_STATE_HOME/stillwater-core/stuck.log`
  (seconds of disk or swap waits don't count; `STILLWATER_WATCHDOG=SECONDS`, 0 off). A crash is written down by `crash.rs` (reason, whose request, stack: the journal and `crash.log` beside it; whose: `server::serving()` in `vendor/wayland-backend`), and told by the next core's interface (`crashTell`, glue/comeback_glue.cpp).
  Test: `scripts/probe/crash.sh`, `ONLY=crash scripts/probe/display.sh`. smithay calls some handlers with the surface locked (`new_surface_feedback`): nothing there may call `with_states` or
  `get_parent`. Test: `scripts/probe/watchdog.sh`. Keeping apps over a new core: docs/split-plan.md section 18.
- The original compositor (the MyShell repo's `compositor/`) is the reference for behaviour: `src/ipc/ipc_server.cpp` for
  `myshell-wm.sock` (here: `plugin/stillwater/ipc/server.cpp`), `*_protocol.cpp` for the custom protocols (here:
  `plugin/stillwater/protocols/`, their XMLs in `protocols/`, handed to the bridge).

## Multiple monitors

The main output (`State::outputs[0]`, `ms_output_info.primary`) holds the strip, the bars and the
overview; every other output is one tiled desktop of its own (plugin `roles/extra_outputs.cpp`).
A window goes there with `item_set` space `MS_SPACE_OUTPUT(id)` (core: `Win::output`, drawn, hit
and scaled on that output only; `scene::build` per output, per-output blur pictures in `compose`).
In the overview each extra monitor also has a live preview beside the strip (`roles/output_previews.cpp`: SNAPSHOT
nodes, again after commits at 30/s at most, subsurfaces' too: ABI `window_content`, `onWindowContent`; an older core: every 250 ms): hover, click, carry on
and off; `outStandInAt` is the preview or symbol under a point. Never call `host.pointerFocus()` from `onGrabEnd` (the
core holds the pointer's lock: it hangs). Test: `scripts/probe/output_previews.sh`.
A numbered workspace can live on an extra monitor (`roles/output_workspaces.cpp`, `workspace_monitors.json`, Settings >
Display > Arrangement, `GET_WORKSPACE_MONITORS` / `SET_WORKSPACE_MONITOR <connector> <0-10>`, `msg plugin fixed monitor ...`):
Super+N takes the keyboard there and the pointer to its centre (ABI `pointer_warp`, `host.pointerWarp`: after the hook), any
other Super+number or Super+` brings both back; new windows open there while it has the focus; `fixedMonitor(n)` before
`ensureFixed(n)`, which refuses such a number. By direction (any monitor): Ctrl+Alt+Super+arrows focus, +Shift move with the focus
(`monitorKey`, `outputBeside`; shortcuts.conf actions `focus_monitor_*`, `move_to_monitor_*`). The world mirror still has a window where it was in the hook that moves it
(`lastUsedOn(..., but)`). Test: `scripts/probe/monitor_workspaces.sh`.
Positions, the main choice and each monitor's tile limit are in `~/.config/stillwater/monitors.json`
(`SET_MONITOR_POSITION/PRIMARY/MAX_WINDOWS`, the Settings' Arrangement card). Tile capacity
(`plugin/stillwater/roles/capacity.cpp`, `libs/util/util/tile_capacity.hpp`): each monitor tiles as many 640x480
logical cells as its tile area holds (a tile may squeeze to 90%; at most 16), within the person's per-monitor choice
(0 = Auto; the main monitor's caps every strip workspace, numbered ones too). That is the only limit: new windows, drops and
restores all go by it (the spawn limit and workspace_limits.conf are gone). On a scale/mode/usable-area/choice/min-size change
`enforceLimits()` rearranges a workspace that no longer fits, else sends its newest windows, each alone, to new workspaces
at the dynamic end. `msg plugin tiles` prints limit, grid, area and the windows' own sizes ("needs").
Settings shows it (`tools/settings/pages/desktop_preview.*`): a miniature of the monitor with that many windows, laid out by
`lanes.hpp` itself in the area `GET_TILE_AREAS` gives; keep its `Space` as `Interface::tileSpace`'s.
Tests: `tile_capacity_test`, `scripts/probe/tile_capacity.sh`. Headless tests:
`MYSHELL_CORE_HEADLESS_EXTRA=1280x800@1.25` adds `headless-2` to the main output's right;
`MYSHELL_CORE_HEADLESS_SHOTS=DIR` + `touch DIR/shot` saves each output as `DIR/<name>.png`;
`msg plugin outputs [move <id|focused> <output|0>]`.

Virtual outputs (`crates/compositor/src/backend/virtual_output.rs`): monitors with no screen, on any backend, the live
udev session too: `msg output create WxH[@Hz] [scale] [name]`, `msg output remove <name>`, `msg outputs` (IPC
`create_virtual_output` / `remove_virtual_output`; `is_virtual` in the monitor list; 8 at most). Drawn offscreen at their own
refresh, captured like any output (`grim -o virtual-1`, the share picker); never the main one while there's a real monitor
(unless chosen); not kept across sessions; not drawn while another VT has the screen. `MYSHELL_CORE_HEADLESS_EXTRA`'s are these.
Test: `scripts/probe/virtual_outputs.sh`.
With no output left (no monitor at start, the last one unplugged) one comes by itself, `stand-in`: the main monitor's size and
scale as last seen (else 1920x1080), gone when a real one is back (`sync_stand_in`, called first in `outputs_changed`).
Headless: `MYSHELL_CORE_HEADLESS_UNPLUG=FILE` unplugs the main output while FILE exists. Test: `scripts/probe/stand_in.sh`.

Display cards (`backend/udev.rs`): the primary GPU draws every output; any other card only shows (`Card`, surfaces keyed by
card + CRTC), from linear buffers of the primary's, else its own memory (`CardAllocator`). A card is opened once sysfs shows a
monitor on it, or on its first change event (a GPU without screens stays asleep). udev's add/change/remove come in
`udev_card_found/changed/removed`; events during a VT switch are made up for on return. Losing the primary GPU isn't handled.
Each output has its own `Dirty`: one whose frame is in flight draws the change after its vblank. No headless test: on hardware,
`sudo modprobe vkms` adds a card with a "Virtual-N" monitor (`sudo modprobe -r vkms` takes it away).

## How a hot reload works (don't break these)

- The compositor polls the `.so` (300 ms). Once it has changed and then held
  still for one poll, the compositor:
  1. copies it into sealed memory (`sealed_image`, a memfd no other program can write) and `dlopen`s that (RTLD_NOW);
  2. calls the old version's `unload()` (which stashes);
  3. calls the new version's `myshell_module_init(host, stash)`.
- If init fails, the old library, still mapped, is re-initialized with the
  same stash. A dlopen failure (half-written file, missing symbol) keeps the
  old version running untouched.
- These survive a reload because Rust owns them, and they are replayed to
  the new version:
  - socket connections, replayed through `socket_open` with their tag;
  - Wayland globals and protocol objects, replayed through `proto_object` with their tag;
  - the world. Window, layer, workspace and output events are diffs of a
    snapshot taken every loop iteration, so a replay is a diff from empty
    (everything arrives as `MS_ADDED`).
- These do not survive: the plugin's memory (unless stashed or tagged) and
  its timers (they die with the version that started them).
- Plugin rules:
  - only opaque `u64` handles;
  - strings are borrowed for one call;
  - one thread;
  - stop threads in `unload`;
  - no exceptions across the boundary (`plugin.hpp` guards them);
  - a crash in the plugin crashes the compositor.
- Build plugins with `-fvisibility=hidden` (only `myshell_module_init` exported).
  With GCC, also `-fno-gnu-unique`: STB_GNU_UNIQUE symbols make `dlclose`
  a no-op and bind the new version to the old one's statics. The starter's
  CMakeLists sets both.

## Extending the ABI (the only reason to touch Rust)

1. Append: add the field at the **end** of `ms_host` (or `ms_module`) in
   `plugin.h`. Never reorder; bump `MS_ABI_VERSION` only for an incompatible change.
2. Mirror it in `crates/compositor/src/plugin/abi.rs` (same order), implement
   it in `host.rs` (an `unsafe extern "C" fn h_...` that takes `st(ctx)` = the
   compositor `State`), and add it to `vtable()`.
3. Update the size and offset asserts in `abi.rs`'s test. Verify them with gcc:
   `printf sizeof/offsetof` over `plugin.h`, as was done when the test was written.
4. Add the C++ wrapper in `plugin.hpp`'s `Host`. For a new callback, add it to
   `stillwater::Plugin` and to `detail::fill`.
5. `cargo test -p stillwater-core`, then rebuild the starter.
6. Add it to `plugin/split/abi.def` with its treatment. The interface is to become a process of its own (docs/split-plan.md), so
   never wait for the core: what asks it to do something returns nothing (`Host`), what it knows goes in `ms_now` (told before
   every call, `plugin_now` in plugin/mod.rs) or in the event it belongs to, and a new thing's handle is `Host::pick()`'s.
   Nor may the core wait for the interface: a new key in `onKey()`'s chain also goes into `policy/key_rules.cpp` (`keyRulesSync`,
   `keyHas` for what is open; one not named there does nothing), and a new decision is a question of `ask`/`answer` (`asks.rs`).
   Test: `scripts/probe/key_rules.sh`; any probe with `STILLWATER_KEY_CHECK=1` (logs `key rules:`/`input rules:` in core.log),
   `STILLWATER_KEY_LATE=MS`, `STILLWATER_ASK_LATE=MS` (answers held back).

## Commands

```bash
# the core (Rust) — only when the ABI changed; binary stillwater-core
cargo build --release
# the interface layer
cmake -S plugin/starter -B build/plugin && cmake --build build/plugin
# the session's own (plugin/stillwater), in the main build: build/plugin/stillwater/libstillwater-interface.so
cmake --build build --target stillwater-interface
# run nested with it; rebuild the plugin any time, it reloads itself
target/release/stillwater-core --plugin build/plugin/libmyshell-interface.so
stillwater-core msg plugin status      # path, generation, globals, objects, connections
stillwater-core msg plugin reload      # force a reload
stillwater-core msg plugin ping        # anything else goes to the plugin's onCommand()
# third-party plugin runtime (wasmtime; docs/plugins.md) — not in default-members
cargo build --release -p stillwater-wasm   # target/release/libstillwater_wasm.so, C API in crates/plugin-runtime/include/stillwater/swr.h
crates/plugin-runtime/tests/run.sh         # end-to-end test (needs wasm-tools + wasm32 std; see the script)
stillwater-core msg plugin pkg list|enable <id>|disable <id>|log <id>|run <id>/<cmd>   # plugins in the interface layer
scripts/probe/plugin_pkg.sh                # build sdk/examples/wasm-hello into build/plugin-pkg/<id>/
scripts/probe/plugin_ext.sh <interface .so> # headless: rules, commands, desktop card, bar popout, reload
scripts/probe/plugin_bar.sh <interface .so> # headless: a plugin's bar style, its reload and its fallback
scripts/probe/plugin_sealed_bar.sh [<interface .so>] # headless: a third party's sealed bar (sdk/examples/sealed-bar): host-drawn content, and what the plugin can see
scripts/probe/plugin_layout_bar.sh [<interface .so>] # headless: a laid-out sealed bar (sdk/examples/layout-bar, Driftdock on the left): slots, placements, swell, scroll, clicks; confined: titles in, every exit refused
scripts/probe/plugin_feeds.sh [<interface .so>] # headless: feeds: Tidegauge publishes weather, Driftdock reads it: changes, a bad snapshot, an unlisted kind, withdrawn, turned off, the scope taken back
scripts/probe/plugin_background.sh [<interface .so>] # headless: a background app (sdk/examples/weathervane): interval and always, its feed read by Driftdock, restart, reload, permission taken back, no windows by itself
scripts/probe/plugin_tidebar.sh [<interface .so>] # headless: Tidebar (packages/tidebar), a whole bar drawn with egui: hover, clicks, scrolling apps, weather, at rest no frames, reload, desktop.read taken back (DARK=1)
scripts/probe/plugin_tidebar_popouts.sh [<interface .so>] # headless: Tidebar's own control, calendar and media popouts: opened from the bar, clicks, drags, wheel, keys, an unasked act refused, permissions taken back; settings timers (system part `timers`, `timer-cancel`) and the Home slot under a real settingsd (DARK=1, ONLY=control|media|timers)
scripts/probe/plugin_tidebar_desk.sh [<interface .so>] # headless: Tidebar's launcher, app, window and tray menus, notifications (DARK=1, ONLY=launcher|sheet|menus|notes)
scripts/probe/plugin_tidebar_place.sh [<interface .so>] # headless: Tidebar's order (idle pins, workspaces with their numbers, minimized), a minimize landing on its icon, hiding over maximized and full-screen windows (DARK=1, ONLY=order|hide)
scripts/probe/plugin_tidebar_motion.sh [<interface .so>] # headless: Tidebar's own minimize and restore: how it looks on the way, turned round, hidden from captures, the bar changed, permission taken back, a bar that crashes, hangs or is slow (DARK=1, ONLY=look|round|faults)
scripts/probe/plugin_tidebar_pour.sh [<interface .so>] # headless: Tidebar's popouts, launcher and menus pouring out and back, their glass, turned round, a reload on the way; the clipboard and the scratchpad window too, motion host (DARK=1, ONLY=look|round|host)
scripts/probe/plugin_maclike.sh [<interface .so>] # headless: Mac-like (packages/maclike), a bar in two parts (manifest `strip`: docs/plugins.md "Bars in two parts"): a bare strip on top, a glass dock: room kept, clicks, maximized, full screen, reload; floating (`floats`: "Bars that float"): the edge, swipe, Alt+Tab, drags, Settings (DARK=1, ONLY="look act cover host float summon carry settings media dock hide flight redraw"); media: what plays, in the strip's middle (`mediaButtons`: "Bars that show what plays")
scripts/probe/plugin_maclike_popouts.sh [<interface .so>] # headless: Mac-like's own control centre, calendar, media, launcher, menus, notifications (`fit-popout`), its windows drawn into the dock (DARK=1, ONLY="control panels launcher menus notes motion")
scripts/probe/plugin_maclike_menus.sh [<interface .so>] # headless: the focused app's menus on Mac-like's strip (`menus.read`, glue/strip_menu_glue.cpp: docs/plugins.md "Bars that show the app's menus") on real apps, drawn by the bar (`menus.control`, popout `app-menu`; HOSTED=1: by the host) (DARK=1, ONLY="nautilus chrome code calc few")
scripts/probe/plugin_maclike_icons.sh [<interface .so>] # headless: Mac-like's app icons: one it has, one it hasn't, broken, blank and gone ones, no icon at all, its switch, another bar; its licence in Settings; its window buttons (DARK=1)
scripts/probe/plugin_bar_starter.sh [<interface .so>] # headless: the bar starter (sdk/examples/bar-starter, what the skill teaches): bar, two popouts, its own widget, a window folding, at rest, desktop.read taken back (DARK=1, PKG=)
scripts/probe/plugin_runtime_update.sh [<interface .so>] # headless: a bar that needs a newer plugin runtime than the one loaded: said in Settings, there after the update and a reload
scripts/probe/plugin_sleep.sh [<interface .so>] # headless: bars not in use sleep: chosen, a command, a reload, not compiled yet, the compile service, memory
scripts/probe/plugin_confined.sh [<interface .so>] # headless: Driftdock with desktop.read, with it taken back (opaque slots, still confined), with net added (refused)
scripts/probe/plugin_bar_widgets.sh [<interface .so>] # headless: Tidegauge's snapshots in confined Driftdock's widget slot: moving on, the host's size, click to popout, flag off, a bar that isn't confined; Driftdock's launcher and popout frames
scripts/probe/plugin_egui.sh [<interface .so>] # headless: egui in a popout (sdk/examples/egui-popout, sdk/rust/stillwater-egui; canvas.draw-mesh): drag, clicks, keys, wheel, idle, frame times
scripts/probe/plugin_install_bar.sh [<interface .so>] # headless: Tideline.swplugin through the installer: the review names its bar, Install, Use this bar puts it in force
scripts/probe/plugin_style.sh [<interface .so>] # headless: styles from packages: Mac-like's asked about as its bar is chosen, no and yes, window buttons and back, an update, turned off, the installer, a broken one (DARK=1)
scripts/probe/menu_glass.sh [<interface .so>] # headless: menus' glass and motion: built in, Mac-like's desktop menu and control centre, its switch (DARK=1)
scripts/probe/plugin_preinstalled.sh [<interface .so>] # headless: a preinstalled Tideline: on, not in use; its author's update over it, a stranger's refused, Settings' Uninstall updates
scripts/probe/settings_plugin_bars.sh [<interface .so>] # headless: Settings > Desktop > Bar's list: Use, a bar's height, the built-in again, Turn on, Allow
scripts/probe/settings_signin.sh                  # headless: Settings > Login screen: each state of the display, what each button types into the terminal
scripts/probe/settings_bar_pages.sh [<interface .so>] # headless: the settings pages bars draw themselves (parts.settings, tools/settings/plugin_ui.*; docs/plugins.md "Drawn settings"): Mac-like's, Tidebar's, hostile and hanging ones (DARK=1, ONLY=maclike|tidebar|faults)
scripts/probe/plugin_preview.sh [<interface .so>] # headless: packages' icons and square pictures (manifest `icon`, `preview`) in Settings: the list, a page, bar styles, other colours and corners
scripts/probe/plugin_settings.sh <interface .so> # headless: Settings' Plugins page, consent, details, a schema page
scripts/probe/plugin_app.sh <interface .so>  # headless: stillwater-app (a plugin app in its own process), its bar opener
scripts/probe/plugin_scratchpad.sh <interface .so> # headless: the scratchpad package: default-enabled, PiP, morph, resize, find, palette, place, migration
scripts/probe/settings_bar_pins.sh <interface .so> # headless: Settings > Desktop > Bar shortcuts and a plugin's details page pin its shortcut
scripts/probe/plugin_shortcut_icon.sh [<interface .so>] # headless: a third party's bar shortcut with a picture icon (assets/), a refused symlink icon, the old "scratchpad" pin
scripts/probe/a11y_apps.sh [<interface .so>]     # headless: Files and Settings on the accessibility bus: tree, presses, text, dialogs, secrets, stale files (ONLY="settings files")
scripts/probe/files_keyboard.sh [<interface .so>] # headless: Files by keyboard alone: Tab stops both ways, F6, arrows, menus, dialogs, an item's page and terminal, the tree, settings, the viewer (DARK=1, ONLY="page folder menus more")
scripts/probe/settings_keyboard.sh [<interface .so>] # headless: Settings by keyboard alone, and its Accessibility page: stops, switches, a slider, the list of pages folded and not, the terminal, the shortcut card (DARK=1, ONLY="page window dialog")
scripts/probe/plugin_a11y.sh [<interface .so>]   # headless: Music by keyboard alone and as a screen reader finds it: names, presses, a list longer than the window, a row's menu, a dialog (needs packages/music/build.sh) (DARK=1, ONLY="read keys menu install")
scripts/probe/touch.sh [<interface .so>]         # headless: fingers and a pen: an app that knows them and one that doesn't, Settings' sliders and title bar, the shell, the lock, what the pen's buttons and eraser do (DARK=1, SPLIT=1, ONLY="pointer native ours shell edge lock pen feel")
scripts/probe/osk.sh [<interface .so>]           # headless: the on-screen keyboard: docked right, left, at the bottom, what an app hears, cards, the launcher, a reload, floating, coming by itself, plugins' popouts, passwords, the screen reader, the lock's own (DARK=1, SPLIT=1, ONLY="dock upright menu type german shell float lock settings auto fields popouts reader lockkeys lockplain")
scripts/probe/auto_rotate.sh [<interface .so>]   # headless: the screen turning with a made-up accelerometer: folded or not, flat, held, put right, locked, iio-sensor-proxy, Settings, by hand with no sensor (DARK=1, SPLIT=1, ONLY="turn held lock proxy settings hand")
scripts/probe/rotation.sh [<interface .so>]      # headless: a monitor turned, frame by frame: tiles, the lock (DARK=1, ONLY="desk lock")
scripts/probe/popout_keys.sh [<interface .so>]   # headless: the Control menu, notifications and shortcuts by keyboard alone; opened by the pointer typing is the window's (DARK=1, SPLIT=1, ONLY="control notes shortcuts")
scripts/probe/drag_drop.sh [<interface .so>]     # headless: drags over the bar's icons and buttons, the clipboard's rows, a WASM popout, an app's text area (LAYOUT=topbar: the bar's part on the top bar)
scripts/probe/plugin_folders.sh <interface .so>  # headless: folder grants: the host's picker, beneath-only file calls, read-only, revoke, Settings
scripts/probe/files_hostile.sh [<interface .so>] # headless: a hostile Files plugin, with and without the mounts permission; .so files in the home folder
scripts/probe/plugin_net.sh <interface .so>      # headless: http to listed hosts: approved list, redirects, caps, cancel, Settings
[BROKER=1] scripts/probe/plugin_sockets.sh [<interface .so>] # headless: an app's own protocol: plain, TLS, the address card, taken back, Topics (sdk/examples/mqtt) on a stand-in broker, Settings
scripts/probe/mqtt_broker.sh [<interface .so>] # headless: Topics on a real Mosquitto in podman, plain and TLS
BROKER=1 scripts/probe/plugin_net.sh [<interface .so>] # the same through a network broker of its own, the app locked in
tools/app-host/tests/outside.py                  # no session: what a confined app can still reach, mpv through the proxy (target app-outside-test)
[DARK=1] scripts/probe/system_network.sh [<interface .so>] # headless: Settings > Connections > Stillwater network: switches, a blocked server, recording an app's requests, the log cleared, no broker
scripts/probe/settings_noise.sh [<settings>]     # headless: shows the undrawn areas of Settings' partial redraws (MYSHELL_KIT_PARTIAL=0: none)
scripts/probe/plugin_stream_proxy.sh [<interface .so>] # headless: an app's stream in the system's player goes through that app's proxy, the next one's doesn't
scripts/probe/plugin_frames.sh <interface .so>   # headless: app window frames (four glass pieces, pages, fold, maximize, kept state) and plugin apps in the app list (zmyshell_apps_v1)
scripts/probe/plugin_images.sh <interface .so>   # headless: package images (.swapp in ~/Applications): stillwater-pkg pack/install, live replace and removal, broken images
scripts/probe/plugin_music.sh <interface .so>    # headless: the music package on a generated library: scan, playback (mpv ao=null), MPRIS + TrackList, bar "Up next", lifetime
scripts/probe/video_player.sh [<interface .so>] # headless: the system's video player: its window, clicks, keyboard, full screen, reload, owners, a crash, MPRIS, a stranger's package, turned off (SPLIT=1, ONLY="window full small life mpris")
scripts/probe/plugin_install.sh <interface .so>  # headless: the installer (stillwater-app --install) on Music.swapp, the app's own storage ("app"), music's side panes
scripts/probe/plugin_imageedit.sh <interface .so> [ImageEdit.swapp] # headless: Image Edit (../imageedit-app, built by its build.sh): installer, Files' "Edit 3 pictures", marquee, project, export, save beside
scripts/probe/plugin_imageedit_update.sh <interface .so> [ImageEdit.swapp] # headless: an update from Files (1.0.0 -> the built version): replaced at once, grants and storage kept; same version "installed already"; older asks; a stranger's or an unsigned one refused; a damaged unpacked copy
scripts/probe/plugin_videoedit.sh [<interface .so>] [VideoEdit.swapp] # headless: Video Edit (../videoedit-app): installer, Files' "Edit 2 videos", crop and trim, save beside, tracks, effect, library, split, projects with a missing video, disguised lists refused (DARK=1, GROUPS_="files quick tracks again library stacks page")
scripts/probe/busy_start.sh [<interface .so>]   # headless: Settings, Files and an app started behind the go-between while the core is busy: each has its pointer and keyboard (ONLY=, BINS=)
scripts/probe/key_rules.sh [<interface .so>]    # headless: the keys the interface says ahead it may want: none missing, late answers, typing right after a shortcut
scripts/probe/autocorrect.sh [<interface .so>]  # headless: autocorrect in a text field: only what was typed, prose only, whole words, Backspace's undo, the switch, a pack's own corrector (needs packages/lang-*/build.sh and sdk/examples/corrector-starter/build.sh)
scripts/probe/wasm_ime.sh [<interface .so>]     # headless: a WASM input method typed into: composing, Backspace to nothing, held keys, which keys the app gets, another source (needs sdk/examples/ime-starter/build.sh)
scripts/probe/pack_download.sh [<interface .so>]  # headless: a language pack's download in Settings: wrong, cut, missing, unencrypted and local ones refused, cancel, update, remove, the daemon loading the pack again
scripts/probe/sticky_keys.sh [<interface .so>]  # headless: sticky modifiers, Shift double tap -> Caps Lock, the Caps key's roles, Super double tap
scripts/probe/game_keys.sh [<interface .so>]    # headless: sticky keys off in games: Steam, Proton, GameMode, the list, shortcuts-inhibit, pointer lock
scripts/probe/brightness.sh [<interface .so>]   # headless: panel + fake DDC/CI monitor: socket, drags, keys on the main monitor, OSD, Settings
scripts/probe/osd.sh [<interface .so>]          # headless: the volume/brightness OSD: centred, above the keys, Settings' switches and preview (DARK=1)
scripts/probe/bar_control.sh [<interface .so>]   # headless: the built-in bars' right end: the Control menu's tabs, shortcuts and pins, the bell, status icons, Switch user (DARK=1, ONLY="bottom top")
scripts/probe/bar_apps.sh [<interface .so>]      # headless: app icons' menus on the bottom, top and side bar and the islands: place, switch, Force stop, minimize and restore (DARK=1, ONLY=)
scripts/probe/tray_icons.sh [<interface .so>]    # headless: white, black and coloured tray icons on seven bars, light then dark: which get a plate (ONLY=)
scripts/probe/spatial.sh [<interface .so>]       # headless: sound follows its window, on its own PipeWire: tiled, away, minimized, reload, the program killed, headphones, off (SPLIT=1)
scripts/probe/spatial_apps.sh [<interface .so>]  # headless: sound follows the video player (dragged, full screen), Files' page and Music (its window closed and opened again) (SPLIT=1, ONLY="film files music", JOBS=)
scripts/probe/spatial_web.sh [<interface .so>]   # headless: whose sound it is among a real Chrome's web apps, two at once, a new track, a reload; zoomed out (SPLIT=1)
scripts/probe/settings_spatial.sh [<interface .so>] # headless: Settings > Sound > Sound follows windows and the media card's toggle: speakers, headphones, the engine's page, another engine, an app left out (DARK=1, SPLIT=1)
scripts/probe/spatial_live.sh [<interface .so>]  # headless: sound with a window as it is drawn: a carried card, a real Chrome's picture-in-picture, how far behind the pointer it is, CPU (SPLIT=1, ONLY="drag lag chrome firefox")
scripts/probe/spatial_program.sh                 # no session: stillwater-spatial by itself: levels, clicks, let go, killed, sent elsewhere by hand; with engines: ours, another, broken, hanging, headphones, no ears (ONLY="plain engine"; needs packages/spatial/build.sh and sdk/examples/spatial-starter)
scripts/probe/islands.sh [<interface .so>]       # headless: the islands and the side bar: order, icon size and the column, a short screen, many shortcuts, popouts, the dock's menu, minimize, Settings' slider (DARK=1, ONLY=)
scripts/probe/launcher.sh [<interface .so>]      # headless: the launcher: its nine places, pins, the app menu by mouse and keyboard, search, all apps (DARK=1, ONLY=)
scripts/probe/settings_status_icons.sh [<interface .so>] # headless: Settings > Desktop > Status icons and the bar following (DARK=1)
scripts/probe/first_start.sh [STAGE/usr/local]   # headless: an empty account's first and second login from a staged install (./install.sh --stage build/stage)
scripts/probe/screenshots.sh [<interface .so>]    # headless: screenshots and recordings: saved, cut, drawn on, copied, read; a recording's picture, length, over a reload; stillwater-capture or ffmpeg missing, hung or lying (SPLIT=1)
scripts/probe/pictures.sh [<interface .so>]       # headless: pictures decoded outside the shell: good ones seen, broken ones refused, stillwater-pictures missing, dying, hanging or lying, a reload (SPLIT=1)
scripts/probe/screen_capture.sh [<interface .so>] # headless: who may capture, the share picker, grants, a window source, Settings > Screen capture
scripts/probe/input_grab.sh [<interface .so>] # headless: who sees the input method and virtual keyboard, no grab over the lock, CAPTURE_WINDOW for listed programs only
scripts/probe/command_gate.sh                     # headless: what `msg` may do on a live session, a too long line, closed memory, the lock PIN by the service
scripts/probe/secure_input.sh [<interface .so>] # headless: an overlay card's keys and clicks reach no client, made-up keys, CAPTURE_KEYS, captures get a box, the sealed plugin copy
scripts/probe/capture_hide.sh [<interface .so>] # headless: a window hidden from captures: under glass, overview, minimize, carry, close, reload, dialogs
scripts/probe/web_agent.sh [<interface .so>] # headless: the web agent with a script for its model: the card, a search, scrolling, pointing and clicking and what changed, asked before buying, hidden, somebody else's window, Stop, a reload; the person's own Chrome from the palette, the pill, pausing (SPLIT=1, ONLY="ask search far touch guard apart ends palette own closed room more page front menu talk reply voice")
scripts/probe/settings_agent.sh [<interface .so>] # headless: Settings > Automation > Agent: the model's server, its key in a keyring, Try it (needs gnome-keyring) (DARK=1)
scripts/probe/settings_agent_history.sh [<interface .so>] # headless: Settings > Automation > Agent > History: outcomes, a task opened, one going on, a broken file, delete, Clear (DARK=1)
scripts/probe/speech.sh [<interface .so>] # headless: a window read aloud, the screen reader in a real Chrome, the palette and Alt+Tab said, dictation with a stand-in microphone and engine, the machine's own Speech Dispatcher (SPLIT=1, ONLY="read reader shell cards lock dictate real")
scripts/probe/settings_speech.sh [<interface .so>] # headless: Settings > Input > Speech: voices, levels, Try it, engine and model, the reader's switch (DARK=1)
scripts/probe/web_agent_live.sh "TASK" [<interface .so>] # headless, not a test: the web agent with the real model on the real web (ALLOW=pictures, START=URL, APP=google-chrome: an everyday one)
scripts/probe/vrr.sh [<interface .so>] # headless: variable refresh on a made-up monitor: when it is on, the game's pace, the pointer over it, one that can't or refuses, Settings (DARK=1, ONLY="games no refuse settings")
scripts/probe/tear.sh [<interface .so>] # headless: tearing on a made-up monitor: who may, who sets the pace, with variable refresh, a driver that can't, Settings (DARK=1, ONLY="games no vrr settings")
scripts/probe/virtual_outputs.sh [<interface .so>] # headless: virtual outputs over the IPC: create, resize, capture, a window there, remove
scripts/probe/output_previews.sh [<interface .so>] # headless: the overview's monitor previews in both strip directions: hover, carry on/off/between, click, live, reload, unplug
scripts/probe/monitor_workspaces.sh [<interface .so>] # headless: a numbered workspace on an extra monitor: focus and pointer, new windows, moves, rules, unplug, Settings
scripts/probe/display.sh [<interface .so>] # headless: the core as the display manager: signing in and out, two people, each part killed, an update, the installed session script (ONLY=login|people|switch|back|looks|faults|page|often|typing|again|places|enough|restart|vain|session, CORE=, STAGE=)
system/display/tests/setup.sh                    # no root (podman): `display try|on|off|restart`: what each leaves, all back after off
scripts/probe/lock_screen.sh [<interface .so>] # headless: the lock: Horizon and Backlit, the eye, wrong, media, apps, power, switch user, two monitors, its drawing program killed, hung, missing, Escape held, Settings (DARK=1, ONLY="look backlit power switch two faults settings superl corner")
scripts/probe/stand_in.sh [<interface .so>] # headless: no monitor: the stand-in output at start, on unplug, while locked
scripts/probe/drag_glass.sh [<interface .so>] # headless: a dragged window frame by frame: no flash, no jump, dropped or picked up again half-way, glass and picture one (ONLY="opaque glass sopaque sglass")
[ONLY=desk|overview] [OLD=OLD.so] scripts/probe/tile_lanes.sh [<interface .so>] # headless: rearranging tiles by hand at 1:1 and in the overview, a divider's limit, a window's own min size, restore, reload (over the old tree with OLD)
scripts/probe/window_flights.sh [<interface .so>] # headless, frame by frame: tiled, floating, maximized and full screen, there and back, over several workspaces: nothing comes from off the screen, jumps or stops short; by random orders too (SEED=N, JOBS=4, ONLY="tiled1 tiled2 float1 float2 ssd1 ssd2 row1 row2 wild1 wild2 fwild1 s-tiled1 ...": s- is SPLIT)
scripts/probe/solo_workspaces.sh [<interface .so>] # headless: maximized and full-screen windows near the strip's end: order, back into the tile or beside, the tray, opened so, a game, a reload; where the view goes when a workspace loses its last window (SPLIT=1, ONLY="order back tray opens lost game")
scripts/probe/floating.sh [<interface .so>] # headless: full UI mode: workspaces tiled or floating each, heights, moved and resized by hand, dragged to the edge and onto the bar, the overview, the mode off and on, Settings (SPLIT=1, ONLY="strip stack hand edge number bar column zoom switch look settings button choice start left")
scripts/probe/floating_cost.sh [<interface .so>] # headless: what floating windows cost to draw, by how many there are: at rest, dragged, the lowest or the top one drawing (N="1 4 8")
scripts/probe/x11_places.sh [<interface .so>] # headless: X11 windows know where they are and open where they ask: menus, panels, dialogs, after a reload, moved by hand, at 1.5, a second monitor (ONLY="tiled floats scale monitor")
scripts/probe/maximized_motion.sh [<interface .so>] # headless, frame by frame over a maximized window: the popout comes with the bar and goes before it, on six bars; a window maximized, restored, turned round half-way; what the Control menu shows as it closes (ONLY="bottom top side islands tidebar maclike flight sflight closing")
scripts/probe/maximized_alone.sh [<interface .so>] # headless, two monitors: nothing opens on a maximized window's workspace (`holdsMaximized`, roles/capacity.cpp); one maximized on the other monitor leaves the bar alone (SPLIT=1)
scripts/probe/window_buttons.sh [<interface .so>] # headless: window buttons left, right or at both ends: Settings' card (side, switches, dragged), Files, Settings, Music and a bar of the shell's following (DARK=1, SPLIT=1)
scripts/probe/styles.sh [<interface .so>] # headless: a style chosen, changed, broken and gone while Settings and Files run; Settings' picker; a permission card has none (DARK=1, SPLIT=1)
scripts/probe/titlebars.sh [<interface .so>] # headless: titlebars of ours: only the bar is glass, corners, hover, maximized and back, minimized, dragged, the theme's opacity live, overview, closed (DARK=1, SPLIT=1)
scripts/probe/tile_capacity.sh [<interface .so>] # headless: per-monitor tile capacity: grid by scale, columns then rows, the chosen limit, overflow onto the strip
scripts/probe/remote_desktop.sh [<interface .so>] # headless: the RemoteDesktop portal with the real xdg-desktop-portal, xdpw and PipeWire
system/wasm-compiler/test.sh                     # no root: the compile service: who may write, bad requests, the confined compiler, load times
system/userswitch/tests/daemon.sh                # no root (podman): the sign-in daemon: its token, autologin root-only, START's sockets under a link swap, the lock PIN, silent clients
system/userswitch/tests/polkit.sh                # the polkit rule for who is on screen: their disks without a password, nobody else's
system/userswitch/tests/pam.sh                   # no root (podman): the PAM files setup writes, on Debian and Fedora, with a face that always matches; signin-password on|off
system/net/tests/adapter.sh                      # no root (podman): sw0's rules in namespaces: what goes by it, nobody's router, other firewalls, all gone after
system/net/tests/sw0_systems.sh [debian|fedora]  # no root (podman): sw0 as installed: systemd, ufw, Docker, firewalld, a restart, off
system/storage/tests/identity.sh                 # no root (podman): who may open app storage: the pass, every known way round it, publishers; sealed settings
system/storage/test.sh                           # as root (asks sudo): the encrypted app storage daemon end to end on its own folders
build/libs/plugins/stillwater-pkg pack|info|install|list   # package images (docs/plugins.md "Package images")
./install.sh --stage build/stage && scripts/dist/split-debuginfo.sh build/stage && scripts/dist/check-libs.sh build/stage  # portable-build check (docs/distribution.md)
PROFILE=release JOBS=3 scripts/dist/container.sh build   # the release tarball (EL9 container) in build/dist/
scripts/dist/smoke-test.sh build/dist/stillwater-*-x86_64.tar.xz   # install + headless session on six distributions (podman)
RUST_LOG=info,plugin=debug ...         # the plugin's host.debug() lines
```

## Testing

Run everything through `scripts/headless-shell.sh`; never touch the live session. It points
`STILLWATER_STATE_DIR` into the run folder: before that, headless runs wrote the real machine settings
(`/var/lib/stillwater/machine/input.conf` and friends).
It runs `target/release/stillwater-core`: build `--release` after core changes.
`scripts/probe/all.sh [PROBE ...]` runs every probe (or those named), three at a time (`JOBS=`), a failed one once more by itself;
outputs in `build/probe/all/`. Build nothing meanwhile: the sessions run the build tree and hot-reload the interface.
The NVIDIA shader cache is kept between runs (`build/probe/shader-cache`, a copy per session): without it each start compiles for 12 s.
A probe that runs inside a session sources `scripts/probe/in_session.sh` (starts itself headless, PASS/FAIL, `has`/`hasnt`).

## More notes (read before working in these areas)

- docs/frames-plan.md: full screen, variable refresh, tearing: the plan. Stage 1 is built: `crates/compositor/src/clock.rs`, a clock per monitor, the only place that turns a refresh rate into times: ask it (`next`, `shortest`, `refresh`), never a mode. Stage 2 too: a window at rest in full screen covers its monitor (`render/cover.rs`): nothing under it is drawn, its canvases aren't painted, its own buffer may go to the monitor (`udev_render`; `msg stats`: `full_screen`, `direct`, `drawn_*` say why not). A thing that must be seen over a game lies over it in z and isn't `Material::Desktop`. Test: `scripts/probe/full_screen.sh`. Stage 3, variable refresh, too (`crates/compositor/src/vrr.rs`; Settings > Display; monitors.json `vrr`; off as shipped; ABI `window_game`): untried on a real monitor. A new way to draw a frame asks `vrr_hold`. Test: `scripts/probe/vrr.sh`. Stage 4, tearing, too (`crates/compositor/src/tear.rs`; Settings > Display; monitors.json `tearing`: never, asked (as shipped), games): untried on a real monitor. Whoever sends frame callbacks for a monitor asks `tear_tells`, or a program that draws when told spins. Test: `scripts/probe/tear.sh`
- docs/upstream.md: what we changed in other people's code (`vendor/`), for telling its developers: a change there gets its entry in the same commit
- docs/spatial-audio-plan.md: a window's sound heard from its place on the screen: the plan. All its stages are built: see "Sound follows its window" above
- docs/split-plan.md: moving the interface layer into a process per person: the rules, the stages, the open problems
- docs/modes.md: the bar layouts and the strip's axis: what to ask instead of testing a layout
  (StripAxis, viewAimedOut/viewZoomedOut, the shared glass rule), the overview per mode; motion
  on the pixel grid (springs settle to ~0.02 px, land on whole pixels, windows drawn between pixels)
- docs/plugins.md: third-party plugins (feature packages, WASM on wasmtime, the WIT ABI in sdk/wit/):
  the design and phases; read before adding any extension point for others
- docs/distribution.md: prebuilt releases: the library check, debuginfo split, `[profile.dist]`, the
  rpath rules (the interface layer's is absolute: the core loads a copy), what still blocks a portable build
- docs/app-automation.md: the plan for automating apps (the app menu, then a description for agents, OCR, recipes): what is
  decided, the menu's known gaps, what comes later
- docs/network.md: the network broker, `sw0`; docs/storage.md: apps' encrypted storage; docs/install-log-fedora45.md: what a first
  install on a fresh machine ran into
- sdk/docs/apps.md: the guide for app authors

No document of their own; the file's own head comment says it: the scene, z, shadows and rims (`crates/compositor/src/scene.rs`),
the protocol bridge (`crates/compositor/src/plugin/bridge.rs`), canvases (`MS_NODE_CANVAS` in plugin.h, `libs/ui/ui/skia_gpu.hpp`), the system's
state (`libs/services/services/ui_service.hpp`), settingsd (`tools/settingsd/main.cpp`, a file a service in `svc/`), the session launcher
(`data/stillwater-session`), headless runs (`scripts/headless-shell.sh`). Comments elsewhere that name docs/scene.md, testing.md, session.md,
settingsd.md, core-abi.md, canvas.md, ui-service.md, updates.md, protocol-bridge.md or plugin-interface.md mean documents that no longer exist.
