# Native (C++) App Development Guide

This guide covers developing native applications for **Stillwater WM** (`stillwater-core`).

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

Stillwater has first-class PiP support implemented in `plugin/stillwater/roles/pip.cpp`:

- **Two PiP Modes**:
  1. **Window-based PiP (`roles/pip.cpp`)**: Any window with `app_id == "myshell-pip"`, any window belonging to `myshell-player`, or browser windows titled `"Picture-in-Picture"` / `"Picture in picture"` automatically leave tiling and float on every workspace at PiP z-level (`1.5`, above normal windows and chrome, below popouts).
  2. **The system's video player (`packages/player` + `tools/app-host/player.*`)**: a process of its own that D-Bus starts when an app calls `org.myshell.Player.Open`. `libmpv` runs there, the system package draws the picture and the controls, and the PiP role places its window. It goes on through interface reloads.
- **Overlay Controls Pairing**: A companion window with `app_id == "<video-app-id>-overlay"` from the same PID is automatically pinned to the exact rect and corner radius of its parent video window.
- **Persistence & Geometry**:
  - Defaults to `30%` of screen width (`16:9`) in the bottom-right usable corner (`24 px` margin).
  - Client move/resize requests (`xdg_toplevel.move` / `xdg_toplevel.resize`) keep aspect ratio and save geometry to `$XDG_CONFIG_HOME/myshell/pip.conf` (`x y w h`).
  - Automatically folds away into its center while the workspace overview is open.
- **CLI / IPC Control**:
  ```bash
  stillwater-core msg plugin pip     # what is in the PiP layer, and where
  # what plays is steered over D-Bus: org.myshell.Player, or org.mpris.MediaPlayer2.stillwater_video
  ```

---

## 4. Context-Aware App Menus (`myshell-wm.sock`)

Native and internal Stillwater apps can publish live, context-aware menus directly to the compositor's **menu pill** and the command palette's **`This App`** group over `myshell-wm.sock`.

When a helper connection is active for the focused window's PID:
- The menu pill and `This App` display the app's live menu tree directly (no AT-SPI walk needed).
- AT-SPI fallback controls, `Scan Menu Shortcuts…`, and `Generate Menu with AI…` are automatically suppressed.
- Searching inside `This App` matches every published control, and apps with `filter.supported = true` can receive live filter queries.
- Security: the plugin verifies the socket peer PID (`peerPid`/`pid`), so a connection can only publish menus for its own window PID. Disconnecting clears the menu automatically.

### Wire Protocol (single-line messages on `myshell-wm.sock`)

| Direction | Message | Meaning |
|---|---|---|
| App → WM | `HELLO internal_menu <pid>` | Identifies the helper connection |
| App → WM | `APP_MENU_STATE <json>` | Replaces the window's live menu & filter state (compact single-line JSON) |
| App → WM | `APP_MENU_CLEAR` | Withdraws the connection's menu |
| WM → App | `EVENT:APP_MENU_ACTION <id>` | User picked a menu item |
| WM → App | `EVENT:APP_MENU_FILTER <query>` | Filter query updated (or cleared with empty `<query>`) |

### Payload Schema (`APP_MENU_STATE`)

```json
{
  "pid": 12345,
  "app": "my-app",
  "context": "folder",
  "title": "Downloads",
  "filter": {
    "supported": true,
    "value": "",
    "placeholder": "Filter Downloads…"
  },
  "menus": [
    {
      "title": "File",
      "items": [
        { "id": "menu/new", "label": "New…", "icon": "add", "shortcut": "Ctrl+N", "enabled": true },
        { "type": "separator" },
        { "id": "menu/hidden", "label": "Show hidden", "icon": "visibility", "checked": 1 },
        { "id": "menu/delete", "label": "Delete…", "icon": "delete", "destructive": true }
      ]
    }
  ]
}
```

- `id`, `label`: required for non-separator items.
- `icon`, `shortcut`: optional display hints.
- `enabled`: optional bool (defaults to `true`).
- `destructive`: optional bool (defaults to `false`).
- `checked`: optional integer (`-1` none, `0` unchecked, `1` checked).
- `type`: `"separator"` for a divider row.

### Using `InternalMenuClient` (`sw::services`)

Link `sw::services` and include `services/internal_menu_client.hpp` (`libs/services/services/internal_menu_client.hpp`):

```cpp
#include "services/internal_menu_client.hpp"

stillwater::svc::InternalMenuClient wmMenu_;

// In constructor:
wmMenu_.setCallbacks(
    [this](const std::string &actionId) { handleMenuAction(actionId); },
    [this](const std::string &query)    { setFilterQuery(query); });

// In your poll() loop (0 extra threads; publish() deduplicates unchanged state):
wmMenu_.ensureConnected(nowMs);
wmMenu_.publish(buildInternalMenuState());
pollfd fds[] = { /* ..., */ {wmMenu_.fd(), POLLIN, 0} };
// After poll():
if (fds[menuIdx].revents & (POLLIN | POLLERR | POLLHUP)) {
    wmMenu_.pump();
    dirty_ = true;
}
```

- `ensureConnected()` retries at most once every 2 seconds if the socket is unavailable.
- `publish()` compares the compact serialized JSON against the last sent payload and sends nothing when unchanged.
- `isInternalMenuApp(appId)` (`libs/services/services/internal_menu.hpp`) marks built-in apps in `Settings > Automation > App menus` so they show as live built-in menus instead of custom-menu targets.

### Reference Implementations

- **`tools/files-neo/`** (`app.cpp`, `wm_menu.hpp`): switches live between `folder` (`Folder`, `Edit`, `View` + live filter), `context` (right-click popup entries), `page` (item page actions + folder/project/wine extras), and `viewer` (`MediaViewer` controls, `filter.supported = false`).
- **`tools/settings/`** (`app.cpp`): publishes one menu group per `settings::Group` (including dynamically registered plugin pages) with the active page checked, plus `View` and live search filtering into `query_`.

### Testing & Inspection

```bash
stillwater-core msg plugin appmenu config          # shows mode=internal, context, filter, indexed count
stillwater-core msg plugin appmenu search <query>  # searches the published controls
stillwater-core msg plugin appmenu filter <query>  # sends EVENT:APP_MENU_FILTER to the focused app
```

*(External apps without a helper connection use canonical `dbusmenu` when exported, or data-driven curated JSON configs in `$XDG_CONFIG_HOME/stillwater/app-menus/<app-id>.json` managed under `Settings > Automation > App menus`.)*

---

Plugins, for Files too, are WebAssembly packages (`docs/plugins.md`, "Files providers"): no Stillwater program loads
someone else's `.so`.
