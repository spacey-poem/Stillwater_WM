# preview-rs: working notes

This folder is a project root of its own: open it directly. It builds,
installs and tests with nothing outside it except the MyShell repository's
installed shell binaries (below). The MyShell repository, `~/Workspace/qtwayland_compositor` (called
"the MyShell repo" here), is a separate project: read it for reference, edit
it only when a change has to land on both sides (the shell binary, the
wlroots session, a protocol both use).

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

Nothing: the session no longer uses the MyShell repo
(`~/Workspace/qtwayland_compositor`, "the MyShell repo"). Everything it runs is built and
installed from here:
- `./install.sh`: the core, the plugin, the lock, the agent, settingsd, Settings, files-neo,
  the session script and its setup (`data/myshell-core-autostart`, once the MyShell repo's
  `myshell-autostart.sh`). It builds and stages (`build/install-tree`, or `--stage DIR`) with a
  manifest, then `scripts/install-tree.sh` installs the stage (changed files only, stale ones
  removed, the plugin last); that script is also a release tarball's `install.sh`.
- `system/install.sh` (or `./install.sh --system`): the machine's root services, each in its
  own folder with its own `install.sh`: `userswitch` (myshell-userswitchd: sign-in, sessions,
  the greeter's power menu; its PAM file, units and the person-session script), `charge-limit`,
  `fan`, `memory`, `tuned`, `netmon` (eBPF daemon), `scaphandre`, `storage`, `wasm-compiler` (compiles apps' WASM ahead of
  time: docs/plugins.md "Compiled plugins"). Each script stages its
  files (`system/lib.sh`: `PREFIX`, `DESTDIR`, a manifest per service) and
  `system/setup.sh` (installed as `stillwater-system-setup`) turns them on: units in
  `$PREFIX/lib/systemd/system`, PAM through authselect / pam-auth-update, never another
  package's file. The C++ daemons build with `cmake -S system -B build/system`.
Change these here, never in the MyShell repo (its copies are stale).

Left over, unused by default: the old Qt shell (`telemetry-service`, `myshell-popout`, the
`MyShell.Ui` QML modules) runs only with `shell=on` in core-session.conf; `shell/` and its
supervisor support are kept for that. Its file locations (`TelemetryService.conf`,
`~/.local/share/MyShell/TelemetryService`) are still where the plugin keeps people's settings.
The protocol XMLs in `protocols/` are this project's own.

## The core

The smithay core of the MyShell compositor, `myshell-core` (it began as a
smithay + iced preview; the iced shell is gone). The session
(`data/myshell-core-session`, installed by `install.sh` with the plugin and
the session entry) runs it with plugin/myshell, whose supervisor starts
telemetry-service; nested, `--shell telemetry-service`. The split, the
**plugin method**:

| Layer | Language | Rebuilt when | Owns |
|---|---|---|---|
| Compositor (`crates/compositor`) | Rust, smithay | rarely: only when the ABI lacks something | Wayland display and every client object, rendering, effects, animations, generic scene items (no roles; dwindle tiling only as the no-plugin fallback), input, sockets and their connections, protocol objects, child processes |
| Interface layer (`plugin/`) | C/C++, a `.so` | constantly: **hot-reloaded** | policy and the interfaces the shell negotiates: the `myshell-wm.sock` line protocol, the semantics of custom Wayland protocols, key bindings, window rules |
| Services (`telemetry-service`, the Qt Quick shell in the MyShell repo) | C++/QML | as usual | unchanged binary: it talks Wayland + `myshell-wm.sock` to whatever compositor runs; on the core it runs the core's own QML copy (`shell/`) |

**The core's shell QML is `shell/`**: a mirror of the MyShell repo's shell
layout (`main.qml`, root singletons, `UI/` with the directories the shell
reaches: appwidgets calendar components desktop files launcher media music
settings status topbar). It diverges from the wlroots `UI/`: two layouts
(islands, compact top bar), the core's Settings, drop-sheet popouts — all
unguarded, so any telemetry-service binary runs it (`MYSHELL_QML`). Edit
here, never in the MyShell repo's `UI/` for core behaviour. The session (data/
myshell-core-session) points MYSHELL_QML at this checkout's `shell/` when
readable (install.sh records it in $PREFIX/share/myshell-core/shell-source),
else the installed copy ($PREFIX/share/myshell-core/shell). The plugin
(`policy/shell_watch.cpp`) polls that folder each second: a save that held
still for a poll restarts the supervised shell; a plugin reload restarts it
too. Super+Ctrl+Shift+R restarts every component (verified headless with
`msg key 0x72 11`). The shell takes 10+ s to come up on the 8 GB machine
under memory pressure.

The user is a C/C++ developer and does not write Rust by hand. Put new
behaviour in the plugin. Change Rust only when the plugin cannot do
something through `plugin.h`. Then extend the ABI (below), keep the change
small and explain it in C/C++ terms.

The user builds and runs telemetry-service locally (Fedora 51, Qt 6.11). This
sandbox can't build it: Ubuntu has Qt 6.4, the shell needs Qt >= 6.5
(`QtQuick.Effects`), LayerShellQt and KF6WindowSystem, and download.qt.io is
blocked. Test the plugin here with small probes instead (see Testing).

## Where things are

- `plugin/include/myshell/plugin.h`: **the contract** (C ABI). Read it first:
  every host function and module callback, plus the reload rules.
- `plugin/include/myshell/plugin.hpp`: C++ base class `myshell::Plugin`. It has
  virtual hooks, a `World` mirror (windows, layers, workspaces, output) that is
  updated before each hook runs, `Host` with C++ types, `Args` for reading
  request arguments, `arg::` builders for events, exception guards and
  `MYSHELL_PLUGIN(Class)`.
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
  opaque handles, kinds, groups, flags; any edge, axis, scrolling; `WasmBarView::layoutOp`, docs/plugins.md "Laid-out bars"). A laid-out bar with no exits (only a shell part, no permission but wm-read: `plugins::offlineBar`) is
  offline: told app ids, titles and the real theme, its permissions masked, open-url refused (docs/plugins.md "Offline bars");
  granted plugin folders refuse hidden names (`hiddenRel`, tools/app-host/folders.cpp). Bar widgets with `"shareWithBars": true`
  publish one-way snapshots (`bar-widget-host.publish`) into offline bars' widget slots, whose size the host fixes
  (docs/plugins.md "Bar widgets in an offline bar"; sample sdk/examples/bar-feed). A sealed style may paint the launcher's
  backdrop and widget outlines (`sealed.frames`; `bar-layout.painting`; libs/ui `ui/frame_style.*`: recorded with the bar,
  never on opening; popouts/cards nine-sliced from one canonical size; docs/plugins.md "Frames: the launcher and widget outlines"). Every other non-system package's theme is blinded (a reference palette; `draw::unblind` on the paint canvas only).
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
- Sticky modifiers, Shift's double tap, the Caps Lock key (Settings > Keyboard > Typing): the core holds a lone-tapped
  modifier's release back until the next key/click/timeout (`crates/compositor/src/sticky.rs`, a pure state machine with
  tests; wired in `key_input` in input.rs, which also maps the Caps key; `key_deliver` is the old path). ABI: `ms_host.key_modes`
  (ms_key_modes), `ms_module.key_gesture` (MS_KEY_LATCHED / DOUBLE_TAP / CAPS). Plugin: input.conf `sticky_keys sticky_ms
  shift_caps caps_key` → `pushInput`; `onKeyGesture` in policy/keys.cpp (Super double tap or the Caps key → `launcherToggle`;
  the single-tap launcher is off while sticky is on); the pill is `libs/ui/ui/modifier_hint.*`, `msg plugin modhint`.
  Test: `scripts/probe/sticky_keys.sh` (`build/probe/key_probe` logs what a client gets; `msg realkey <evdev>` is a key the
  whole way, unlike `testkey`). In games they stand aside (`policy/game_keys.cpp`, input.conf `games_keys_off`): the
  person's list (game_apps.conf, GET_GAME_KEYS / SET_GAME_APPS), window flags MS_WIN_KEYS_INHIBIT / MS_WIN_POINTER_LOCKED
  (a lock counts until the focus leaves), Steam/Proton/GameMode environment markers (X11 windows by their real pid),
  `steam_app_<id>`, gamescope, `Categories=Game`; plain Wine is no game. The core itself skips sticky keys while the focused
  window holds shortcuts-inhibit. Test: `scripts/probe/game_keys.sh` (key_probe's PROBE_APP_ID / PROBE_INHIBIT / PROBE_LOCK).
  Stores/launchers are no games (`isGameStore`, a `Game;PackageManager;` entry); an environment marker counts only for an
  app whose desktop entry, if any, is a Game (a browser opened from a game inherits it).
- The game workspace (`roles/game_workspace.cpp`, input.conf `game_workspace`, Settings > Keyboard > Typing): fixed number
  11 (`util::kGameWorkspace`), the strip's last, Super+- (Super+` is home, 0). A window `gamePlaceReason` calls a game (the
  list, Steam/Proton, gamescope, GameMode, a Game entry; not keyboard holds or pointer locks) goes there; the newest wins
  (other processes' windows go out to the strip); nothing else opens there (`reservedAgainst`); no Super+Shift+-; it goes
  as soon as it's empty. Game mode (the focused window such a game): `ms_key_modes.game`, the core sends every key to the
  plugin then the game (no core bindings but VT, no sentence gestures, shortcut-inhibit too); the plugin takes only
  Super+1..0/`/- and the hardware controls (`gameModeKey`). Test: `scripts/probe/game_workspace.sh`. Reserved numbered
  workspaces (only their assigned apps open there): `workspace_reserved.json`, GET/SET_WORKSPACE_RESERVED,
  `scripts/probe/reserved_workspaces.sh`.
- Fingerprint: fprintd straight over the system bus, `libs/util/util/fprint.*` (a worker thread; compiled into
  the lock and Settings, not sw_util). Enrollment: Settings > Lock screen > Fingerprint (`pages/lock.cpp`). Unlock:
  the lock verifies itself (own account only, not the greeter or a switch; 5 misses, then the password; signals
  only from fprintd's unique name). The polkit prompt: pam_fprintd through the helper (`PolkitView::waiting()`,
  `scanMisses`), turned on with `stillwater-system-setup fingerprint on` or the switch under Settings' card
  (`tools/settings/fingerprint_pam.*` reads the PAM stack, pkexecs the tool; a help list sits below). Our own password
  checks (the lock's `lockpin::checkOwnPassword`, userswitchd's sign-in and unlock) set PAM_RHOST around
  `pam_authenticate` so pam_fprintd stands aside. Tests: `polkit_agent_test`, `settings-fingerprint-pam-test`,
  `scripts/probe/polkit_ui.sh`.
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
  account, not sandboxed: session lock, input method, virtual keyboard, data control, output power, security contexts),
  `unsandboxed` (layer shell, foreign toplevel list, screencopy). Plugin globals are hidden from sandboxed clients until
  `host.globalSandboxed(g, true)` (ABI `proto_global_sandboxed`; the plugin opens background-effect and appmenu only).
  `host.windowSandbox(id)` (ABI `window_sandbox`) gives engine/app id: launches match a Flatpak by it (it leaves our
  scope); `msg plugin launches` shows `sandbox=`. Test client: `build/probe/sandbox_probe` (lists plain vs sandboxed globals).
- Screen capture and sharing: no client captures unless listed. The core's capture globals (wlr-screencopy,
  `screencopy.rs`; ext-image-copy-capture with output and window sources, `image_capture.rs`, shm only, a frame at
  least every 1 s) are seen only by executables on the capture list (`users::capture_mode`, ABI `capture_clients`;
  `MYSHELL_CORE_CAPTURE_ALLOW` for test rigs: headless-shell.sh lists grim). xdg-desktop-portal-wlr is grant-only:
  it gets pictures only of sources picked for its pid (ABI `capture_grant`), gray otherwise. Its chooser
  (`data/xdpw.conf`, dmenu) is `tools/cast-picker` → `CAST_PICK` → the plugin's share picker
  (`glue/cast_pick_glue.cpp`, a card above clients' cards; the grant goes to the picker's portal ancestor; it ends
  when the portal's captures stop, unused after 60 s, or Stop sharing on the privacy card). Free tools:
  capture.conf, added only through an Allow card (Settings > Screen capture, `SET_CAPTURE_APPS`). Another account's
  process is known by argv[0] only: enough for grant-only, never free. Synthetic input over the core's IPC
  (`msg realkey/testkey/pointer/swipe`) works only off hardware or with `MYSHELL_CORE_TEST_INPUT=1`. No Screenshot
  portal (portals.conf). Zoom: `enableWaylandShare=true` in ~/.config/zoomus.conf. Test: `scripts/probe/screen_capture.sh`.
- Scroll capture (down, sideways or both; the start of a vision layer for a local LLM's map of a UI): `msg plugin scrollcap
  <id|focused|app:ID> <x> <y> [cap px] [here]` (window-local logical px; `status`, `cancel`) finds the scrolling area under
  the point, steps through it and saves `$XDG_PICTURES_DIR/Screenshots/scroll-<time>.png` + a `.json` (mode down/sideways/2d,
  area, steps, sticky bands, live regions). Glue: `glue/scroll_capture_glue.cpp` (timer-driven: a small sideways probe first
  (8 px: a push past a page's side is a browser's back/forward), then the downward one; then to the start, left then up, a
  measured step at a time (the first left step probe-sized), unless `here`; then down only: the Stitcher, as before; sideways:
  `vision::Scan`'s serpentine (down a column, right, up the next; the last column is the one a step right came short in, so
  nothing pushes past the right side) into a `vision::Mosaic` (body first-wins, each sticky band from the picture nearest its
  edge); after: back where it was by what was measured, sideways then down, one gesture each. Deltas are whole 1/256 px
  summing exactly; the gains are refined from every full-length step. Settles on
  no damage in the area, else two alike pictures; a click or cancel saves nothing). Measuring: `libs/vision` (Qt-free:
  row hashes in 4 column strips (every strip alike at ≥90% of rows first, else one may differ: a caret or
  video; a strip's row counts as detail only if it differs from its neighbours; the area's outer 16 px, where an overlay
  scrollbar shows, are left out), Sobel edges, flat-region snapping to the
  area's border, `registerVertical`, `findContainer`, `Stitcher`). Core: `window_probe.rs`, ABI `window_damage`
  (clients' damage per watched window: a hint only), `window_read` (pixels, offscreen too), `window_scroll` (finger
  axis to the surface under a point, the pointer doesn't move; MS_SCROLL_HOLD keeps the focus for a stream). Each scroll is a
  movement, not a flick: 8 shrinking deltas 16 ms apart, a 150 ms rest, then the focus goes back with **no axis_stop** (Chrome
  flings on any stop). Clients scale axis px (Chrome x12): a 24 px probe scroll measures the gain, later scrolls divide by it.
  `STILLWATER_SCROLLCAP_DEBUG=DIR` dumps the probe's (and a lost step's) pictures. Tests:
  `vision_test` (testScan2D: a frozen column, a header that moves sideways), `scripts/probe/scroll_capture.sh`
  (`build/probe/scroll_probe`, pixel-exact against its own dump; `PROBE_WIDE=W` scrolls sideways too, `PROBE_START=X,Y`).
  UI: the screenshot menu's third row (a long press on the bar's screenshot button) opens `ui/scroll_capture.*`: a
  picker over the screen (the window under the pointer outlined, Esc cancels), a click marks the point; the capture
  starts on a 30 ms timer after the click (the core refuses window_scroll while a button event is handled; a refused
  scroll is retried for 5 s). It goes straight into the screenshot editor (`ScreenshotEditor::openBusy`: tools, Save and
  Copy off, only Stop and Cancel; the picture grows in it, a borrowed view of the stitcher's rows, which hold room for the
  cap, or of the mosaic's body, given again after each picture as it moves when it grows; a tall picture scrolls in the
  stage, a wide one sideways) and `ready()` turns the tools on: nothing is saved unless the person saves.
  The editor covering the screen keeps the real pointer off the window (no hover in the pictures). Pop-ups that one
  picture had (a link's status bubble, a tooltip) are mended from the next step's overlap (`Stitcher::repair`). The
  `msg` path keeps its pill and auto-save (for the LLM map). The page is scrolled back where it was after. `msg plugin scrollcap ui [pick]`, `msg plugin shot` (busy, and where Stop is). Test:
  `scripts/probe/scroll_capture_ui.sh` (menu, pick, busy editor, no auto-save, Esc, Stop, the restored position).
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
  read of a selection), recorded by `plugin/stillwater/glue/clipboard_glue.cpp` (time-boxed, capped
  wl-paste on each `clipboard_owner`; our own copies go through `clipboardCopy(items, source)`),
  shown by the widgets popout's Clipboard tab. Test: `clipboard_history_test`.
- Drag and drop: the core asks whoever's canvas is under a drag (`ui::Dnd`, `DropTarget`/`DragSource` in
  libs/ui/ui/dnd.*; logical px). A text or file drag held 450 ms over the bar (`glue/drag_hover_glue.cpp`): a
  window's icon or home goes to its workspace as a carried window does (`iconWorkspaceAt`), the clipboard's or
  widgets button and a plugin's popout button open their popout. A refused drop sends no leave: the state ends
  with the button's release. Clipboard rows drag out (`WidgetsPopout::clipItems`). WASM: docs/plugins.md "Drag and
  drop of text". Test: `scripts/probe/drag_drop.sh`.
- The scratchpad is a plugin package (`packages/scratchpad`, `dev.stillwater.scratchpad`: app.wasm in
  `stillwater-app` on the PiP layer, shell.wasm for its palette group), enabled by default as a preinstalled
  package; the built-in one is gone. Preinstalled packages (`$PREFIX/share/stillwater/preinstalled`, the scratchpad
  and Tidebar; docs/plugins.md "Preinstalled packages"): shipped, never removed, but run as a third party's
  (blinded, sealed); only an image signed by the shipped copy's key and newer goes over one ("Uninstall updates").
  install.sh signs them with `.secrets/signing.key` (or `STILLWATER_SIGNING_KEY`). Build `packages/scratchpad/build.sh`, test
  `scripts/probe/plugin_scratchpad.sh`. Plugin palette groups, app `layer`/`place`, IME in apps:
  docs/plugins.md ("Command palette", "Apps").
- The music player is a plugin package (`packages/music`, `dev.stillwater.music`, off by default): the
  `media` interface (`sdk/wit/media.wit`) is played by `stillwater-app` (`tools/app-host/media.cpp`:
  libmpv, libavformat tags, covers; `mpris.cpp`: MPRIS + TrackList, its name held only while the queue
  has something). docs/plugins.md "Playback".
- Video (`sdk/wit/video.wit`) plays in the interface layer's own player (org.myshell.Player,
  `libs/services/services/player_bus.*` + `glue/video_glue.cpp`), which is also the stream's MPRIS
  (`org.mpris.MediaPlayer2.stillwater_video`, named after the owning app; none when Open gives
  `mprisName`). Test: `scripts/probe/video_mpris.sh`.
- The app SDK (`sdk/docs/apps.md`, the guide for authors with no checkout; `sdk/scripts/build-app.sh`,
  `stage-app-sdk.sh`; `sdk/examples/app-starter`): `make -C sdk app-sdk` packs it, install.sh installs it in
  `$PREFIX/share/stillwater-sdk`. Keep apps.md in step with any app-visible change. Test:
  `scripts/probe/app_sdk_standalone.sh`.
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
  `scripts/probe/files_app_stacks.sh` (Image Edit).
- Folder pages in Files (a folder's right-click page): `tools/files-neo/folder_page.cpp` (a small icon whose click is
  the Look popover; the menu's first group as buttons, the rest as icon buttons: `pageActions(..., compact)`; What's in
  it, Clean up, Largest, Recent, Inside), from one walk on its own thread, `folder_survey.*` (Qt-free: bytes by kind,
  top-level largest/recent, and for a downloads folder, by XDG name or contents, the clean-up groups: installers
  already installed (`Packages::inspectFile`), archives extracted beside them, stopped partials, byte-equal duplicates,
  unused 90 days; each file in one group; only ever moved to the trash). Other items keep page.cpp's hero layout.
  Tests: `folder_survey_test`, `scripts/probe/files_folder_page.sh` (CLICKS="x,y,name ..." window-relative,
  "k:CODE.CODE,name" types evdev codes).
  Its terminal, docked under the page: `tools/files-neo/page_terminal.cpp` (one shell per window, started on unfold,
  `cd`s to the folder shown only at an idle prompt with nothing typed; a click in it takes every key, a click elsewhere
  gives them back) on `kit::Terminal` (`libs/ui/ui/kit/terminal.*`, its own library `sw_ui_terminal` so the
  interface layer never links it: pty + reader thread, libvterm on the window's thread, Skia cells in fontconfig's
  monospace, scrollback, selection, Ctrl+Shift+C/V, alternate screen, mouse modes). libvterm 0.3.3 is vendored
  unchanged in `vendor/libvterm` (README.stillwater: source and checksum). Test: `terminal_test`.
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
- App storage (docs/storage.md): each app's own encrypted space, the files folder id `"app"`. The images
  are LUKS2 files opened by root's `stillwater-storaged` (system/storage), unlocked at sign-in by
  `pam_stillwater_storage.so`, and handed over as descriptors (no path reaches them). Files shows them
  under "Protected". The installer is `stillwater-app --install IMAGE` (tools/app-host/installer.cpp).
  Who may open one: only a process with a pass from the setgid `stillwater-storage-pass` (`storage_pass.cpp`), which
  stillwater-app and Files exec at start (`storage::becomeTrusted`, first in main); both are installed mode 711 (not
  readable, so not traceable): keep both. Test: `system/storage/tests/identity.sh` (podman).
- Package signatures (docs/plugins.md "Signed packages"): `libs/plugins/plugins/signature.*` (Ed25519, member `SIGNATURE`),
  `image::signer` (checked, cached), `image::claim` (who may replace what: every install path asks it), plugins.json
  `publishers`; stillwater-app runs a signed app's checked bytes from a memfd (`checkedCode` in main.cpp) and the storage
  daemon keeps each space's key. Tests: `plugin_package_test`, `scripts/probe/plugin_imageedit_update.sh`.
- `crates/compositor/src/plugin/`: the Rust host.
  - `mod.rs`: load, reload, fallback, replay, world diffing, timers, key hook, commands.
  - `host.rs`: what each `ms_host` function does.
  - `bridge.rs`: protocol XML to runtime `wl_interface`s, globals, objects, request/event marshalling.
  - `sockets.rs`: Rust-owned listeners and connections.
  - `abi.rs`: `#[repr(C)]` mirror of `plugin.h`.
- The original compositor (the MyShell repo's `compositor/`) is the reference for behaviour.
  - `src/ipc/ipc_server.cpp` is the full `myshell-wm.sock` protocol (about 77 commands).
  - `*_protocol.cpp` are the custom protocols.
  - `protocols/*.xml` (here) are the XMLs the plugin hands to the bridge;
    the MyShell repo's `protocols/` is the shell's copy.
  - The shell's side of the socket is the MyShell repo's `core/thumbnail_client.cpp` (class
    `WindowManagerClient`: what it sends, and every `EVENT:` it parses) and
    `core/compositorsocket.cpp`.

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
(0 = Auto; the main monitor's caps every strip workspace, numbered ones too; the old global
`maxWindowsPerWorkspace` is only the fallback before an output is known). Each Dwindle tree gets the grid
(`setGrid`): new windows add columns first on a landscape monitor (rows first on a portrait one), then rows in
the column with the fewest; splits so made keep their axis (stash `P`/`Q`), even splits are balanced by tiles
per axis, trees deeper than two levels get one divider per split (`SplitHandle::Kind::Node`), drag floor
400x300 logical. On a scale/mode/usable-area/choice change `enforceLimits()` sends the newest windows over the
limit, each alone, to new workspaces at the dynamic end. `msg plugin tiles` prints limit, grid and area.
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
  1. copies it to `$XDG_RUNTIME_DIR/myshell-core-plugin-<pid>-<gen>.so` and `dlopen`s it (RTLD_NOW);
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
   `myshell::Plugin` and to `detail::fill`.
5. `cargo test -p myshell-core`, then rebuild the starter.

## Commands

```bash
# the core (Rust) — only when the ABI changed; binary myshell-core
cargo build --release
# the interface layer
cmake -S plugin/starter -B build/plugin && cmake --build build/plugin
# run nested with it; rebuild the plugin any time, it reloads itself
target/release/myshell-core --plugin build/plugin/libmyshell-interface.so
myshell-core msg plugin status      # path, generation, globals, objects, connections
myshell-core msg plugin reload      # force a reload
myshell-core msg plugin ping        # anything else goes to the plugin's onCommand()
# third-party plugin runtime (wasmtime; docs/plugins.md) — not in default-members
cargo build --release -p stillwater-wasm   # target/release/libstillwater_wasm.so, C API in crates/plugin-runtime/include/stillwater/swr.h
crates/plugin-runtime/tests/run.sh         # end-to-end test (needs wasm-tools + wasm32 std; see the script)
myshell-core msg plugin pkg list|enable <id>|disable <id>|log <id>|run <id>/<cmd>   # plugins in the interface layer
scripts/probe/plugin_pkg.sh                # build sdk/examples/wasm-hello into build/plugin-pkg/<id>/
scripts/probe/plugin_ext.sh <interface .so> # headless: rules, commands, desktop card, bar popout, reload
scripts/probe/plugin_bar.sh <interface .so> # headless: a plugin's bar style, its reload and its fallback
scripts/probe/plugin_sealed_bar.sh [<interface .so>] # headless: a third party's sealed bar (sdk/examples/sealed-bar): host-drawn content, and what the plugin can see
scripts/probe/plugin_layout_bar.sh [<interface .so>] # headless: a laid-out sealed bar (sdk/examples/layout-bar, Driftdock on the left): slots, placements, swell, scroll, clicks; offline: titles in, every exit refused
scripts/probe/plugin_bar_widgets.sh [<interface .so>] # headless: Tidegauge's snapshots in offline Driftdock's widget slot: moving on, the host's size, click to popout, flag off, a non-offline bar; Driftdock's launcher and popout frames
scripts/probe/plugin_install_bar.sh [<interface .so>] # headless: Tidebar.swplugin through the installer: the review names its bar, Install, Use this bar puts it in force
scripts/probe/plugin_preinstalled.sh [<interface .so>] # headless: a preinstalled Tidebar: on, not in use; its author's update over it, a stranger's refused, Settings' Uninstall updates
scripts/probe/settings_plugin_bars.sh [<interface .so>] # headless: Settings' "Bar styles from plugins" card: Use, the dimmed Layout, height, Back to built-in, Turn on
scripts/probe/plugin_settings.sh <interface .so> # headless: Settings' Plugins page, consent, details, a schema page
scripts/probe/plugin_app.sh <interface .so>  # headless: stillwater-app (a plugin app in its own process), its bar opener
scripts/probe/plugin_scratchpad.sh <interface .so> # headless: the scratchpad package: default-enabled, PiP, morph, resize, find, palette, place, migration
scripts/probe/settings_bar_pins.sh <interface .so> # headless: Settings > Desktop > Bar shortcuts and a plugin's details page pin its shortcut
scripts/probe/plugin_shortcut_icon.sh [<interface .so>] # headless: a third party's bar shortcut with a picture icon (assets/), a refused symlink icon, the old "scratchpad" pin
scripts/probe/drag_drop.sh [<interface .so>]     # headless: drags over the bar's icons and buttons, the clipboard's rows, a WASM popout, an app's text area (LAYOUT=topbar: the bar's part on the top bar)
scripts/probe/plugin_folders.sh <interface .so>  # headless: folder grants: the host's picker, beneath-only file calls, read-only, revoke, Settings
scripts/probe/files_hostile.sh [<interface .so>] # headless: a hostile Files plugin, with and without the mounts permission; .so files in the home folder
scripts/probe/plugin_net.sh <interface .so>      # headless: http to listed hosts: approved list, redirects, caps, cancel, Settings
scripts/probe/plugin_frames.sh <interface .so>   # headless: app window frames (four glass pieces, pages, fold, maximize, kept state) and plugin apps in the app list (zmyshell_apps_v1)
scripts/probe/plugin_images.sh <interface .so>   # headless: package images (.swapp in ~/Applications): stillwater-pkg pack/install, live replace and removal, broken images
scripts/probe/plugin_music.sh <interface .so>    # headless: the music package on a generated library: scan, playback (mpv ao=null), MPRIS + TrackList, bar "Up next", lifetime
scripts/probe/video_mpris.sh [<interface .so>]       # headless: the system video player as MPRIS: an owner's stream, metadata, controls, Seeked, Stop, mprisName, no-owner play
scripts/probe/plugin_install.sh <interface .so>  # headless: the installer (stillwater-app --install) on Music.swapp, the app's own storage ("app"), music's side panes
scripts/probe/plugin_imageedit.sh <interface .so> [ImageEdit.swapp] # headless: Image Edit (../imageedit-app, built by its build.sh): installer, Files' "Edit 3 pictures", marquee, project, export, save beside
scripts/probe/plugin_imageedit_update.sh <interface .so> [ImageEdit.swapp] # headless: an update from Files (1.0.0 -> the built version): replaced at once, grants and storage kept; same version "installed already"; older asks; a stranger's or an unsigned one refused; a damaged unpacked copy
scripts/probe/sticky_keys.sh [<interface .so>]  # headless: sticky modifiers, Shift double tap -> Caps Lock, the Caps key's roles, Super double tap
scripts/probe/game_keys.sh [<interface .so>]    # headless: sticky keys off in games: Steam, Proton, GameMode, the list, shortcuts-inhibit, pointer lock
scripts/probe/brightness.sh [<interface .so>]   # headless: panel + fake DDC/CI monitor: socket, drags, keys on the main monitor, OSD, Settings
scripts/probe/first_start.sh [STAGE/usr/local]   # headless: an empty account's first and second login from a staged install (./install.sh --stage build/stage)
scripts/probe/screen_capture.sh [<interface .so>] # headless: who may capture, the share picker, grants, a window source, Settings > Screen capture
scripts/probe/virtual_outputs.sh [<interface .so>] # headless: virtual outputs over the IPC: create, resize, capture, a window there, remove
scripts/probe/output_previews.sh [<interface .so>] # headless: the overview's monitor previews in both strip directions: hover, carry on/off/between, click, live, reload, unplug
scripts/probe/monitor_workspaces.sh [<interface .so>] # headless: a numbered workspace on an extra monitor: focus and pointer, new windows, moves, rules, unplug, Settings
scripts/probe/stand_in.sh [<interface .so>] # headless: no monitor: the stand-in output at start, on unplug, while locked
scripts/probe/tile_capacity.sh [<interface .so>] # headless: per-monitor tile capacity: grid by scale, columns then rows, the chosen limit, overflow onto the strip
scripts/probe/remote_desktop.sh [<interface .so>] # headless: the RemoteDesktop portal with the real xdg-desktop-portal, xdpw and PipeWire
system/wasm-compiler/test.sh                     # no root: the compile service: who may write, bad requests, the confined compiler, load times
system/storage/tests/identity.sh                 # no root (podman): who may open app storage: the pass, every known way round it, publishers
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
It runs `target/release/myshell-core`: build `--release` after core changes.
Details: docs/testing.md.

## More notes (read before working in these areas)

- docs/modes.md: the bar layouts and the strip's axis: what to ask instead of testing a layout
  (StripAxis, viewAimedOut/viewZoomedOut, the shared glass rule), the overview per mode; motion
  on the pixel grid (springs settle to ~0.02 px, land on whole pixels, windows drawn between pixels)
- docs/plugin-interface.md: any file in plugin/myshell/, its roles and protocols; porting backlog
- docs/core-abi.md: host/module functions, or any change in crates/compositor
- docs/scene.md: z order, shadows, rims, light, the scene list
- docs/testing.md: headless runs, probes, damage and opaque-region checks
- docs/session.md: the session launcher, install.sh
- docs/updates.md: the phase 7 log (the compositor's own account, sign-in, per-person services); the A/B slots it describes are gone: install.sh installs in place and the plugin hot-reloads
- docs/protocol-bridge.md: custom Wayland protocols through the bridge
- docs/canvas.md: canvases (MS_NODE_CANVAS), the plugin's own GPU drawing (Skia)
- docs/ui-service.md: system state (battery, network, Bluetooth, MPRIS, audio, Tailscale) read by the plugin's own threads
- docs/plugins.md: third-party plugins (feature packages, WASM on wasmtime, the WIT ABI in sdk/wit/):
  the design and phases; read before adding any extension point for others
- docs/distribution.md: prebuilt releases: the library check, debuginfo split, `[profile.dist]`, the
  rpath rules (the interface layer's is absolute: the core loads a copy), what still blocks a portable build
- docs/settingsd.md: myshell-settingsd (tools/settingsd), the session's settings daemon: the settings
  files' store, ScreenSaver inhibit, low-battery guard, transfer hold, energy/net logs, sounds, fan,
  settings timers and schedules (the Settings app's System > Setting timers).
  Under it telemetry-service runs with MYSHELL_SETTINGSD set and leaves those parts alone
