# Stillwater Files (`stillwater-files-neo`) Plugin & App Development Guide

This guide covers building plugins for `stillwater-files-neo` (the interface the built-in Vault plugin uses) as well as developing applications for **Stillwater WM** (`stillwater-core`).

---

## 1. Stillwater WM Architecture

Stillwater WM splits the desktop into three layers:

1. **Compositor Core (`crates/compositor`, Rust + Smithay)**
   - Owns the Wayland display, client objects, input, EGL/GLES rendering (dual-Kawase blur, variable-penumbra shadows, rounded glass, rim/edge bloom), spring animations, sockets, and child processes.
   - Has no hardcoded desktop policy; every window is a generic scene item.
2. **Hot-Reloaded Interface Plugin (`plugin/stillwater`, C++)**
   - Loaded via `plugin/include/myshell/plugin.h` (`plugin.hpp` C++ wrapper) and hot-reloaded in place on rebuild.
   - Implements tiling/workspaces, tile drag, PiP, window decorations, key bindings, `myshell-wm.sock` IPC, and custom Wayland protocol semantics.
3. **Skia UI Kit & Native Applications (`libs/ui/ui/kit`, `tools/settings`, `tools/files-neo`)**
   - Wayland + EGL + Skia (`chrome/m157`) applications using `sw::ui_kit` (`stillwater::ui::kit`) for Material 3–style controls, spring motion, Lottie/Skottie glyphs, and frame-damage tracking.
   - `stillwater-settings` (`tools/settings`) serves as the reference starter application for `sw::ui_kit`.

---

## 2. Available Wayland Protocols for App Development

Stillwater WM exposes both standard Wayland protocols (via Smithay) and custom compositor protocols (bridged dynamically by `plugin/stillwater/protocols/` from `protocols/*.xml`).

### Standard & Desktop Protocols
| Protocol / Global | Purpose for Apps |
|---|---|
| `xdg_wm_base` (`xdg-shell`) | Standard toplevel windows, popups, move/resize requests, maximize/fullscreen |
| `zwlr_layer_shell_v1` | Panels, docks, popouts, overlays, and lock/OSD surfaces |
| `wp_viewporter` | Surface cropping and scaling |
| `wp_fractional_scale_manager_v1` | Crisp fractional DPI scaling (`1.25x`, `1.5x`, etc.) without bitmap stretching |
| `wp_cursor_shape_manager_v1` | Server-side cursor shapes without loading cursor themes manually |
| `zxdg_decoration_manager_v1` | Server/client-side window decoration negotiation |
| `zwp_text_input_manager_v3` | IME / text-input support (works with `zwp_input_method_v2` & `zwp_virtual_keyboard_v1`) |
| `zwp_tablet_manager_v2` | Stylus / drawing tablet input |
| `zwp_pointer_gestures_v1` | Multi-finger swipe, pinch, and hold gestures |
| `zwp_idle_inhibit_manager_v1` | Prevent screen dim/lock during media playback or active tasks |
| `zxdg_exporter_v2` / `zxdg_importer_v2` (`xdg-foreign`) | Cross-process parent/child window embedding (used by portals & file pickers) |
| `xdg_activation_v1` | Focus-stealing prevention and cross-app window activation tokens |
| `wp_presentation` | Frame presentation timing feedback |
| `wp_single_pixel_buffer_manager_v1` | Lightweight solid-color buffers |
| `ext_session_lock_v1` | Session lock screen surfaces |
| `zwlr_data_control_manager_v1` / `ext_data_control_manager_v1` | Clipboard managers and primary selection |
| `ext_foreign_toplevel_list_v1` | Taskbar / window switcher toplevel enumeration |
| `zwp_pointer_constraints_v1` / `zwp_relative_pointer_manager_v1` | Pointer lock/confinement and raw relative motion |
| `zwp_keyboard_shortcuts_inhibit_manager_v1` | Allow fullscreen apps/VMs to capture compositor shortcuts |

### Stillwater / MyShell Custom & Extension Protocols (`protocols/*.xml`)
| Protocol XML | Interface | Purpose |
|---|---|---|
| `ext-background-effect-v1.xml` | `ext_background_effect_manager_v1` | Request compositor background blur behind translucent app surfaces |
| `myshell-layer-shadow-v1.xml` | `zmyshell_layer_shadow_manager_v1` | Declare a custom rounded-rect shadow & blur region on a layer surface by namespace |
| `myshell-hero-v1.xml` | `zmyshell_hero_manager_v1` | Compositor-drawn hero/droplet/reveal transitions for popouts and menus |
| `myshell-settings-v1.xml` | `zmyshell_settings_v1` | Theme/look synchronization, glass/blur settings, decoration palette |
| `myshell-autocorrect-v1.xml` | `zmyshell_autocorrect_v1` | Autocorrect IME integration |
| `myshell-capture-monitor-v1.xml` | `zmyshell_capture_monitor_v1` | Screen capture / monitor blanking status |
| `kde-appmenu.xml` | `org_kde_kwin_appmenu_manager` | Export application menu bar (DBusMenu) to the shell top bar |

---

## 3. Picture-in-Picture (PiP) Player

Stillwater has first-class PiP support implemented in `plugin/stillwater/roles/pip.cpp` and `plugin/stillwater/glue/video_glue.cpp`:

- **Two PiP Modes**:
  1. **Window-based PiP (`roles/pip.cpp`)**: Any window with `app_id == "myshell-pip"`, any window belonging to `myshell-player`, or browser windows titled `"Picture-in-Picture"` / `"Picture in picture"` automatically leave tiling and float on every workspace at PiP z-level (`1.5`, above normal windows and chrome, below popouts).
  2. **In-compositor `libmpv` PiP (`glue/video_glue.cpp` + `libs/video/`)**: Renders `libmpv` (`vo=libmpv`) directly into a compositor `MS_NODE_CANVAS` with Skia overlay controls (`ui/video_controls.hpp`), surviving plugin hot-reloads via `video::Handoff`.
- **Overlay Controls Pairing**: A companion window with `app_id == "<video-app-id>-overlay"` from the same PID is automatically pinned to the exact rect and corner radius of its parent video window.
- **Persistence & Geometry**:
  - Defaults to `30%` of screen width (`16:9`) in the bottom-right usable corner (`24 px` margin).
  - Client move/resize requests (`xdg_toplevel.move` / `xdg_toplevel.resize`) keep aspect ratio and save geometry to `$XDG_CONFIG_HOME/myshell/pip.conf` (`x y w h`).
  - Automatically folds away into its center while the workspace overview is open.
- **CLI / IPC Control**:
  ```bash
  stillwater-core msg plugin video play <file|url> [start_sec]
  stillwater-core msg plugin video pause | resume | seek <sec> | volume <0-100> | stop | status
  ```

---

## 4. Writing a `files-neo` Plugin

`tools/files-neo/plugin.hpp` defines `files::FilesPlugin` (currently `kApiVersion = 2`: v2 appended `namedRoots()`, folders on disk the plugin names, such as a mounted vault, for the address bar and the navigation tree; plugins built for v1 still load), the same interface used by `VaultPlugin` (`tools/files-neo/plugins/vault_plugin.cpp`).

### Capabilities
- **Sidebar Places**: `sidebarSection()` + `sidebarPlaces()` add entries under `"Places"`, `"Devices"`, `"Cloud"`, or `"Shortcuts"`.
- **Virtual Filesystems**: `canHandle(path)` + `load(path, showHidden)` + `items()` + `crumbs(path)` + `refresh()` serve custom URI schemes (e.g. `gdrive://`, `sample://`).
- **Details Panel & Context Menu**: `panelExtras(...)`, `contextMenuItems(...)`, and `executeAction(...)` extend the right-hand inspector and right-click menu.
- **Settings Pages**: `settingsPages()`, `renderSettingsPage(...)`, `handleSettingsEvent(...)`, `settingsKey(...)`, and `settingsTextInput(...)` add pages directly inside `files-neo`'s Settings view using `sw::ui_kit`.
- **Modal Overlays**: `hasOverlay()`, `renderOverlay(...)`, `handleOverlayEvent(...)` for PIN/auth dialogs.
- **Service Startup**: `onServiceStart()` runs once when `stillwater-files-neo --service` starts at login (e.g. to mount signed-in cloud accounts).
- **Async Updates**: Call `wake()` from background threads to schedule a UI redraw, and `navigate(path)` to jump to a path.

### External `.so` Plugin Discovery
Export your plugin with `STILLWATER_FILES_PLUGIN(YourClassName)`:
```cpp
STILLWATER_FILES_PLUGIN(stillwater::sdk::SampleFilesPlugin)
```
`stillwater-files-neo` scans for `*.so` plugins in:
1. `$STILLWATER_FILES_PLUGINS` (colon-separated paths or directories)
2. `$XDG_DATA_HOME/stillwater/files-plugins` (default: `~/.local/share/stillwater/files-plugins`)
3. `/usr/local/lib/stillwater/files-plugins`
4. `/usr/lib/stillwater/files-plugins`

### Build & Install the Sample Plugin
```bash
# From this directory (sdk/examples/files-plugin):
make
make install

# Or from sdk/:
make files-plugin
make install-files-plugin
```
