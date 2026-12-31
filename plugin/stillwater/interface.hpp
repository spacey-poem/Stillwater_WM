// The MyShell interface layer: what the original compositor's
// ipc_server.cpp and *_protocol.cpp do, on the smithay core's generic
// items. The core draws and animates; everything that gives a surface a
// role (the shell's hidden pictures, its layer styles, tiles, popouts...)
// and every line of myshell-wm.sock is decided here.
//
// One class, its parts in folders:
//   ipc/        the myshell-wm.sock protocol (server.cpp: commands and
//               events; windows_json.cpp: GET_WINDOWS)
//   protocols/  the custom Wayland protocols, through the core's bridge
//   roles/      what a window is: tiled (lanes), ...
//   policy/     rules for layer surfaces and windows
//   util/       config files, JSON
#pragma once

#include "services/settingsd_client.hpp"
#include "services/color_scheme.hpp"
#include "services/scratch_store.hpp"
#include "ext/ext_host.hpp"
#include "util/session_apps.hpp"
#include "services/shell_bus.hpp"
#include "stillwater/plugin.hpp"
#include "plugins/lang_config.hpp"
#include "display/adaptive_brightness.hpp"
#include "display/monitor_brightness.hpp"
#include "roles/tile_tree.hpp"
#include "services/app_automation.hpp"
#include "services/apps.hpp"
#include "services/art_cache.hpp"
#include "services/app_menu.hpp"
#include "services/app_menu_config.hpp"
#include "services/app_menu_gen.hpp"
#include "services/app_menu_keys.hpp"
#include "services/app_menu_runner.hpp"
#include "services/app_menu_scanner.hpp"
#include "services/internal_menu.hpp"
#include "services/atspi_reader.hpp"
#include "services/browser_tabs.hpp"
#include "services/dbusmenu.hpp"
#include "services/notify_daemon.hpp"
#include "services/sni_watcher.hpp"
#include "services/tray_store.hpp"
#include "services/notify_store.hpp"
#include "services/player_bus.hpp"
#include "services/storyboard.hpp"
#include "services/polkit_agent.hpp"
#include "services/palette_controller.hpp"
#include "services/palette_model.hpp"
#include "services/palette_native.hpp"
#include "util/account.hpp"
#include "util/json.hpp"
#include "services/ui_service.hpp"
#include "util/gradient.hpp"
#include "util/shortcuts.hpp"
#include "util/workspace_assignments.hpp"
#include "util/usage.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/palette.hpp"

#include <functional>
#include <initializer_list>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>

#include "glue/x11_clients.hpp"
#include "parts/bar_part.hpp"
#include "parts/file_watch.hpp"
#include "parts/bar_right.hpp"
#include "parts/clipboard_part.hpp"
#include "parts/spatial_part.hpp"
#include "parts/shell_words.hpp"
#include "parts/osk_part.hpp"
#include "services/accelerometer.hpp"
#include "parts/speech_part.hpp"
#include "parts/comeback.hpp"
#include "parts/icon_menu_part.hpp"
#include "parts/media_line.hpp"
#include "parts/shortcuts_part.hpp"
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace stillwater::bar {
class BarStyleRegistry;
}
namespace stillwater::desktop {
class DesktopWidgetPlugin;
}
namespace stillwater::ext {
class Host;
class Env;
}
namespace stillwater::ui {
struct Theme;
struct NoticeSpec;
struct PopoutFrame;
struct BarModel;
struct TrayMenuAction;
struct Rgba;
class Gpu;
struct FrameSpec;
class WindowFrame;
class CarryIcon;
class BarView;
class CalendarPopout;
class MediaPopout;
struct PopoutPlayer;
class ControlPopout;
struct ControlAction;
struct ControlConfig;
struct PopoutFrame;
namespace water {
class Stage;
}
class WidgetsPopout;
class ScreenshotEditor;
class ShortcutMenu;
class NotifyBanners;
class PolkitPrompt;
class CriticalOverlay;
class NoticeContent;
class NotifyCenter;
class TrayMenu;
struct NotifyAction;
class ScreencastOverlay;
class ScrollCaptureOverlay;
struct ShotAction;
class Dnd;
class MenuPill;
struct MenuAction;
class StartPanel;
class BuiltinDisplayOsd;
class AgentCard;
class AgentPill;
class ModifierHint;
class SwitcherUi;
class CommandPalette;
struct DockWindow;
struct ShellAction;
class Desktop;
struct DesktopAction;
}  // namespace stillwater::ui

namespace stillwater::svc {
class DesktopFiles;
struct DesktopSnapshot;
struct PolkitView;
}  // namespace stillwater::svc

namespace stillwater::ui { class SessionEndContent; }
namespace stillwater::iface::capture { struct Fd; struct Picture; struct Heard; }
namespace stillwater::iface {

struct WebAgent;  // glue/web_agent_glue.cpp
struct AgentApp;
namespace webagent {
struct Change;
struct Box;
}  // namespace webagent

// xwayland-satellite or Xwayland: the process behind every X11 window (glue/x11_glue.cpp).
bool isWindowServer(uint32_t pid);

// What a connection on myshell-wm.sock said it is (HELLO <role> <pid>).
struct Client {
    std::string role;  // "shell", "component", "popout", ... ("" before HELLO)
    uint32_t pid = 0;
    int64_t lastPongMs = 0;  // the heartbeat (policy/supervisor.cpp)
    std::string component;   // the supervised component it belongs to
    uint32_t uid = 0;        // its account (roles/user_switch.cpp)
    uint32_t peerPid = 0;    // the socket's own pid, as the core saw it connect (not HELLO's word)
    std::string exe;         // that process's program, read as it connected (kept over a reload)
    bool exeVerified = false;  // `exe` is the kernel's word (its exe link), not the process's own argv[0]
    // SHELL_CAPS compositor_input: it runs its bar's handlers on the core's
    // EVENT:SHELL_OPEN, so the Skia bar may take the pointer (ui/topbar_glue.cpp).
    bool compositorInput = false;
    // When a new connection opened (0: replayed after a reload), and whether its
    // shell's dark-mode replay was seen (ipc/server.cpp SET_UI_DARK).
    int64_t openedMs = 0;
    bool darkReplaySeen = false;
};

// ---- instant user switching (roles/user_switch.cpp) ----
// An account the helper may switch to (its LIST).
struct UserInfo {
    std::string name, display;
    uint32_t uid = 0;
    bool unlocked = false;
};

// A settings-v1 request kept to be replayed (its strings copied).
struct SavedRequest {
    uint32_t opcode = 0;
    std::vector<ms_arg> args;
    std::vector<std::string> data;
};

// A switch in flight: its lock, and where it is.
struct PendingSwitch {
    uint32_t uid = 0;
    std::string name;
    ms_handle lock = 0;      // the myshell-lock process
    ms_handle lockConn = 0;  // its myshell-wm.sock connection (SWITCH_READY)
    bool waitingDesktop = false;
    ms_handle holdTimer = 0;
    bool fromLock = false;   // asked for from the lock screen's account tiles (no switch-lock process)
};

// SET_LOCK_PIN's password check, run on a thread (ipc/session.cpp).
struct PinJob {
    ms_handle conn = 0;
    uint32_t uid = 0;  // whose PIN
    std::string result;
    std::atomic<bool> done{false};
};

// One slow request to myshell-userswitchd, run on a thread.
struct HelperJob {
    enum Kind { Start, Logout } kind = Start;
    uint32_t uid = 0;
    std::string name;
    std::string token;  // userTokens_'s
    bool ok = false;
    std::string answer;
    std::vector<int> fds;
    std::atomic<bool> done{false};
};

// A supervised process of the shell (policy/supervisor.cpp).
struct Component {
    enum State { Starting, Running, Restarting, Hung, Failed };
    std::string name, cmd;
    int64_t hangMs = 15000;
    ms_handle process = 0;
    uint32_t pid = 0;
    State state = Starting;
    int64_t startedMs = 0;
    int restartDelayMs = 0;
    std::deque<int64_t> recentExits;
    bool givenUp = false, restartRequested = false;
    ms_handle restartTimer = 0, killTimer = 0;
};

// The settings the shell sets and reads back (persisted like the
// original's, in $XDG_CONFIG_HOME/myshell, so both compositors share them).
struct Settings {
    int islandIcon = 32;  // the islands' app icons (px, 20-44): the column is as wide as they need
    int sideIcon = 42;    // the side bar's (px, 28-64): the bar is 12 px more
    int dockWidth = 42;   // the bottom bar's breadth
    std::string shellLayout = "sidebar";  // sidebar | topbar | bottombar
    int shellCompact = 0;                 // 0, 1 compact, 2 ultra
    // The sidebar layout's look (shell_layout.conf's words after the layout): its islands, or one
    // edge-to-edge bar on the right or left edge (shell_ui/bar/sidebar.cpp).
    std::string sideStyle = "islands";    // islands | bar
    std::string barEdge = "right";        // right | left (the sidebar bar's)
    // An installable bar style's id (styles/bar_style_registry.hpp); empty: the built-in the
    // words above name. The words above are kept in step with it (the nearest built-in family),
    // so everything that asks topBarLayout() and the like treats it as that family.
    std::string barStyle;
    int barStyleHeight = 0;  // the height the person chose for barStyle (0: its own; `height=` on the line)
    bool barShrink = false;      // windows shrink straight to their icon, whatever the bar draws (`shrink` on the line)
    std::string barBuiltin;       // the built-in in force before the plugin style: "islands:right" (SET_BAR_STYLE builtin goes back to it)
    bool barStyleFloat = false;  // it floats (a style that can; `float` on the line)
    int uiDark = -1;
    std::map<std::string, std::string> input;  // InputPrefs key=value
    // The keyboard backlight's idle tier (policy/kbd_idle.cpp).
    int kbdIdleSeconds = 30;  // the original's default; SET_KBD_IDLE, 0 = off
    int mediaFocus = 0;       // SET_MEDIA_FOCUS: 2 s while engaged
    int64_t activePlayerWindow = 0;
};

// What layer-shadow said about a namespace's surfaces (the original's
// layer_shadow_protocol.cpp state): the box inside the buffer that casts the
// shadow and bounds the blur, the blur, the height.
struct LayerGlass {
    bool hasShape = false;
    ms_rect shape{};
    uint32_t radius = 0;
    uint32_t alpha = 255;  // shadow strength, 0-255
    bool blur = false;
    float level = -1.f;    // height level (1 window, 2 popout); <0: by layer
};

// The shell's heights (myshell-settings set_shadow_heights): z of level 1
// (windows) and level 2 (popouts); levels in between and above follow.
struct Heights {
    float window = 1.0f;
    float popout = 1.5f;
    float zFor(float level) const;
};

// What myshell-settings-v1 said about the look (the original's
// WindowFrameConfig, BlurConfig, ...). The core's globals are set whole, so
// the plugin keeps every value (defaults = the core's config.rs).
// The compositor's look as TelemetryService.conf holds it (protocols/settings.cpp, appearanceRead):
// [0] light, [1] dark where a value has one per mode.
struct AppearanceFile {
    int radiusPx = 12;
    uint32_t focusedArgb[2] = {0xFF6750A4u, 0xFFD0BCFFu}, unfocusedArgb[2] = {0xFFCAC4D0u, 0xFF49454Fu};
    int windowHeightPct = 100, popoutHeightPct = 150, ambientPct = 40, receiverPct = 45;
    int bloomStrengthPct[2] = {25, 25}, bloomBackPct[2] = {100, 100}, bloomReflectPct[2] = {100, 100}, bloomSizePx = 5, bloomTailPct = 50;
    bool bloomAllSides = false;
    int temperatureK = 6500, contrastPct = 100, gammaPct = 100;
    bool invert = false, blurWindows = true, blurPopouts = true, blurDock = true;
    int blurRadius = 5, blurPasses = 2, blurTonePct = 50;
    uint32_t motionStyle = 0;
    std::string rulesJson;
    int cursorSize = 24;
    std::string cursorTheme;
    std::string darkCursorTheme;
    bool damageOverlay = false;  // Settings > Experiments: the core's windows damage tracker over the screen
    bool blurBoxesOverlay = false;  // Settings > Experiments: the regions the core's blurs cache, over the screen
    // [Blur] lens* (Settings > Windows > Glass lens; applied live by `msg plugin lens`). Absent:
    // the core's own lens stands.
    bool lensInFile = false;
    int lensBandPx = 14, lensBendPx = 10, lensCurveTenths = 22;
    bool lensRgbSplit = false;
    // [PaperGrain] (Settings > Display; the core keeps no copy of it).
    bool grainEnabled = false;
    int grainStrengthPct = 25, grainSizePx = 1, grainTexturePct = 35;
};

struct Look {
    ms_shadow_params shadow{24.f, 8.f, 0.45f, 0.4f};
    ms_rim_params rim{0.55f, 5.f, 0.45f, 0.45f, 0.16f, {0.816f, 0.737f, 1.f}, 0.25f, 5.f, 0.5f, 1.f, 1.f, 0u};
    ms_blur_params blur{5.f, 2, 0.02f, 0.9f, 0.9f, 1.1f};
    bool blurWindows = true, blurPopouts = true, blurDock = true;
    float windowRadius = -1.f;  // <0: the core's
    bool heightsSet = false;    // until then windows keep the core's heights
    uint32_t motionStyle = 0;   // glide, brisk, bouncy
    // set_window_frame's ring colours (RGBA): the edge cover wears them.
    float frameFocused[4] = {0.816f, 0.737f, 1.f, 1.f};
    float frameUnfocused[4] = {0.5f, 0.5f, 0.55f, 1.f};
};

// A Settings > Glass windows rule (add_window_rule, _edge, _app_blur).
struct WindowRule {
    bool blur = false;
    float opacity = 1.f;
    int edgeInset = 0;
    bool appBlur = true;  // honour the app's own ext-background-effect
};

// A popout's hero (myshell-hero-v1), by namespace: its two ends and the
// run in flight (a node standing in for the hidden popout).
struct Hero {
    ms_handle manager = 0;
    float fill[4] = {0.15f, 0.15f, 0.17f, 1.f};
    float durationScale = 1.f;
    bool hasOrigin = false, droplet = false, hasPanel = false;
    ms_rect origin{};  // output-local (a drop's: surface-local)
    ms_rect panel{};   // surface-local
    std::string imageScope;  // the layer surface the button is drawn on
    float originRadius = 0.f, panelRadius = 0.f;
    // Waiting for the popout to map.
    bool pendingExpand = false, pendingHold = false;
    uint32_t pendingSerial = 0;
    // The run.
    ms_handle node = 0, timer = 0, surface = 0;
    ms_rect from{}, to{};  // screen (a morph's: surface-local)
    // A morph (every hero from a button): the popout's own item cut to a
    // box springing between the ends (item_reveal), content in place.
    bool morph = false;
    ms_rect surfaceAt{};  // the popout's output rect when the run started
    bool expanding = false, holding = false;
    float progress = 0.f;
    uint32_t serial = 0;
    // A drop (the compact top bar): the panel hangs from the strip, its box
    // growing down out of the strip's edge under the button, joined to the
    // strip by fillets (item_reveal_outline). `fromRound`: it took over
    // another drop's sheet, so it starts at that sheet's shape.
    bool drop = false, openLanded = false;
    // The button is on the popout's own surface (a top-bar segment that
    // opens into its panel): closing parks the sheet in the strip instead
    // of hiding the surface, and the join spans the whole strip so the row
    // stays inside the content cut whatever its width.
    bool ownButton = false;
    int outputWidth = 0;
    // The surface a drop landed open on: its sheet follows the shape the
    // shell declares for it there (a card opening in the status strip).
    ms_handle restSurface = 0;
    float fromRound = 0.f;  // its corners' share of the radius at `from`
    int stripEdge = 0;  // the strip's edge, surface-local
    // A drop's close began (steady ms), and whether it's held where it is
    // for another drop opening from the same click to take over.
    int64_t collapseAt = 0;
    bool held = false;
};

// A tile drag in progress (roles/tile_drag.cpp).
// A card growing into its window, as the original's HeroBox runs it (card -> window): the box
// springs from the card to the window's box on the hero curve, the window's content shown only
// inside it, zooming 0.92 -> 1 about its centre; the card's icon grows with the box and is gone
// by 30 % of the way. The launch splash (roles/window_motion.cpp) and the tile drag's drop
// (roles/tile_drag.cpp) both end in one.
struct CardHero {
    ms_handle card = 0, icon = 0;  // the card's body (RECT) and its icon (a canvas, or an ICON node)
    ms_handle tick = 0, timer = 0;
    uint32_t ws = 0;
    ms_rect from{}, to{};  // the card and the window's box, in its workspace's px
    float iconPx = 0;      // the icon's size on the card
    double start = 0;      // steady clock, ms: when the current motion (emerge or hero) began
    float had = 0;         // a drop: how much it was still the window (picked up a moment before), 0 the card
    ms_rect pic{};         // ...and where all of the window's picture was then (w 0: as from the card)
    bool heroing = false;  // growing into the window (else: the card, waiting for it to map)
    bool mapped = false;   // splash: mapped while the card was still emerging (the hero waits for it)
    std::string app;       // splash: the app its icon was made for
};

struct Drag {
    enum Phase { Idle, Armed, Dragging, Landing } phase = Idle;
    enum Target { None, Arrange, Minimize, Workspace, Gap, Desktop, Output, Convert } target = None;
    // Carried off an extra output (its id; roles/extra_outputs.cpp), 0: off the strip.
    uint32_t fromOutput = 0;
    bool fromPreview = false;  // ...off its preview in the overview (roles/output_previews.cpp)
    // Output: the extra output the drop puts it on (the pointer on that
    // monitor, or over its symbol in the overview).
    uint32_t targetOutput = 0;
    // Arrange (its own workspace), Workspace and Output: the tiles as the drop leaves them, the
    // outlines' and what it commits (none: back to its own tile).
    std::vector<Lanes> place;
    uint64_t win = 0;
    uint32_t ws = 0;
    std::pair<double, double> press{};
    ms_handle card = 0, icon = 0, landTimer = 0;
    // Picking up: the window's snapshot, shrinking into the card (the live window is hidden).
    ms_handle picture = 0;
    int pictureW = 0, pictureH = 0;  // its size on the card: 85 % of the window's box
    // Skia carry: the whole pick-up drawn on one canvas (drag_.icon), the window's capture zooming
    // and un-revealing into the card under the fading-in symbolic; the plugin ticks its progress.
    bool carry = false;
    ms_handle pickTimer = 0;
    double pickStart = 0;  // steady clock, ms
    float pickT = 0, pickFromT = 0;  // pickFromT: where it began (picked up again as it landed), 0 the window
    std::pair<float, float> pickG{};  // where in the window it was picked up (the symbolic's start)
    float pickW = 0;     // the window's width on screen then
    // Which way it goes: 1 the card, 0 the window again (over a workspace whose windows float), then at `zoom` of its
    // size (what it will have there, and the strip's zoom).
    float pickTo = 1, zoom = 1, zoomFrom = 1, zoomTo = 1;
    std::pair<double, double> grip{0.5, 0.5};  // where in the window the pointer has it, in parts of its size
    // Full UI mode, at 1:1: held at an end of the strip the next workspace came (stepped; held on, the strip zooms
    // out); held on the bar's empty part its workspace is shown the other way (convert), and dropped so it is.
    bool stepped = false, convert = false;
    bool escaped = false;  // Escape: back where it was, whatever the pointer does until the grab is gone
    ms_handle barTimer = 0;
    ms_rect pickFrom{};  // the window's box on screen when picked up (the canvas's size)
    // Picking up: the window's own box still closing in on the card (the
    // card node takes over when it lands).
    bool picking = false;
    // Zoomed out over the workspaces (held at the top/bottom edge).
    bool zoomed = false;
    float camera = 0.f;          // the workspace the zoomed camera centres
    ms_handle dwellTimer = 0;
    // Zoomed out, near either end of the strip: the camera glides that way
    // (the original's edge stepping, continuous), faster the deeper in.
    ms_handle edgeTimer = 0;
    int edgeDir = 0;
    double edgeDepth = 0;  // 0 at the band's inner edge .. 1 at the screen's
    uint32_t targetWs = 0;       // Workspace: where the drop puts it
    // That workspace as the drop would leave it: an outline per window
    // (in its space, springing from tile to tile as the target moves within
    // it), and those of a target left behind, fading out.
    uint32_t outlinesWs = 0;
    std::map<uint64_t, ms_handle> wsOutlines;
    std::vector<ms_handle> fadingOutlines;
    ms_handle gapHandle = 0;     // a core without strip_slot: the handle across the gap
    uint32_t gap = 0;            // Gap: a new workspace goes in here (zoomed out)
    // The slot the strip opens for it (strip_slot): before this workspace
    // (0: none), and the new workspace's symbolic in it: its frame and the
    // carried window's tile filling it from the middle.
    uint32_t slot = 0, slotShut = 0;  // slotShut: the last one left, still shutting (its symbolic with it)
    ms_handle slotFrame = 0, slotFill = 0, slotShutFrame = 0, slotShutFill = 0;
    // At 1:1, the workspace on screen: its own, or the one a bar icon held
    // under the pointer switched to (0: the home icon's desktop). The
    // icon's workspace under the pointer (-1: none) and its dwell.
    uint32_t view = 0;
    int iconHover = -1;
    ms_handle iconTimer = 0;
    bool toTray = false;  // Desktop dropped: the card flying into the tray
    // Dropped: the card flies into its tile (flyTimer: when it's inside), then grows into the window.
    CardHero hero;
    ms_handle flyTimer = 0;
};

// The overview (roles/overview.cpp): the tile drag's zoomed-out view with
// nothing carried, the original's TileDrag overview half.
struct Overview {
    bool open = false;
    float camera = 0.f;        // the workspace the view centres on
    uint64_t pressWindow = 0;  // the window a press in the view landed on
    bool pressed = false;      // a press in the view: its release is a click
    double wheel = 0;          // wheel notches not yet stepped
    // A sideways swipe scrubbing the zoom: progress 0 (1:1) .. 1, and its
    // speed (progress per second).
    bool swiping = false;
    float swipeP = 0.f, swipeV = 0.f;
    std::chrono::steady_clock::time_point swipeTime{};
    std::vector<ms_handle> frames;  // a tint per workspace (none on 0)
    ms_handle backdrop = 0;         // behind the desktop zoomed out
    ms_handle shadow[4] = {};       // 4 HiDPI edge-strip shadow nodes (top, bottom, left, right)
    ms_rect shadowRect[4] = {};
    // The backdrop's gradient as last rendered (size, palette), and
    // whether it's a picture (a core with node_pixels) or a flat RECT.
    int gradientW = 0, gradientH = 0;
    SplashPalette gradientOf;
    bool gradientPicture = false;
    int shadowW = 0, shadowH = 0;
    float shadowScale = 0.f;
    ms_rect shadowFrame{};          // the box the shadow is inset from (the screen, less any edge-to-edge bar)
    float chromeOpen = 0.f;         // how far the chrome was last drawn open
    int dockDragging = -1;          // EVENT:TILE_DRAG_DOCK's last flag
    // What the chrome last sent, so a frame that changes nothing sends nothing.
    bool backdropShown = false;
    ms_rect backdropSent{};
    struct FrameSent {
        float opacity = -1.f;
        bool active = false;
        ms_rect rect{};
        ui::Rgba color{};
    };
    std::vector<FrameSent> frameSent;
    // A numbered workspace's label (its number, top left in its tile area), per workspace.
    struct Label {
        ms_handle node = 0;
        uint32_t number = 0;   // what it shows (0: none)
        int64_t themeStamp = -1;
        int w = 0, h = 0;      // workspace px
        float opacity = -1.f;
    };
    std::vector<Label> labels;
    // The window the cross-axis arrows have picked on the workspace in view (Return goes to
    // it), and the ring around it.
    uint64_t selected = 0;
    ms_handle ring = 0;
    bool ringShown = false;
};

// Which way the workspace strip runs, and the questions every part that
// moves along it asks (the overview, the swipes, the tile drag, the scroll):
// a row under or over a horizontal bar, a column beside a side bar.
struct StripAxis {
    bool row = false;
    // The part of a point (or size) along the strip, and across it.
    template <class T> T along(T x, T y) const { return row ? x : y; }
    template <class T> T across(T x, T y) const { return row ? y : x; }
    // A point from its parts along and across.
    template <class T> void point(T a, T c, T &x, T &y) const { (row ? x : y) = a, (row ? y : x) = c; }
    int length(const ms_rect &r) const { return row ? r.w : r.h; }
    int breadth(const ms_rect &r) const { return row ? r.h : r.w; }
    // A rect from its start and size along, and across.
    ms_rect rect(int a, int c, int alongLen, int acrossLen) const {
        return row ? ms_rect{a, c, alongLen, acrossLen} : ms_rect{c, a, acrossLen, alongLen};
    }
    // The arrow keys (keysyms) that step back and forward along it, and across it.
    uint32_t backKey() const { return row ? 0xff51u : 0xff52u; }     // Left : Up
    uint32_t forwardKey() const { return row ? 0xff53u : 0xff54u; }  // Right : Down
    uint32_t crossBackKey() const { return row ? 0xff52u : 0xff51u; }
    uint32_t crossForwardKey() const { return row ? 0xff54u : 0xff53u; }
    // A scroll's part along the strip. A column takes the vertical part; a row takes the
    // larger of the two, so a sideways touchpad scroll moves it and a mouse wheel still does.
    double scroll(double dx, double dy) const { return row && std::abs(dx) > std::abs(dy) ? dx : dy; }
};

// The camera strip's geometry in effect (camera_params, or the core's own
// on a core without it): onScreen() mirrors the core's mapping with it.
struct StripGeometry {
    float gapRest = 24.f, gapOut = 32.f, zoomOut = 0.42f;
    float pivotX = -1.f, pivotY = -1.f;  // < 0: the output's centre
};

// A window changing shape between itself and a card (roles/window_motion.cpp):
// the box is the window's own (item_reveal), its content uncovered or
// covered in place by the box's edge, an icon scaling with it. No fades.
// A minimized window's way back (roles/tiling.cpp, the original's
// WorkspaceRestorePoint): minimized, a window leaves its workspace (parked
// on 0, the home workspace, where nothing is drawn), so an emptied
// workspace goes like any other.
struct RestorePoint {
    uint32_t ws = 0;          // its workspace; gone: where a new one goes in
    bool alone = false;       // the only window there
    bool gone = false;        // that workspace has been removed since
    uint64_t generation = 0;  // its tree's, just after it left: unchanged since, the exact tile is still there
    std::vector<Lanes> before;  // the tiles as they stood with it (none: not kept)
    // Its workspace went and another window that was there with it has
    // brought a new one back in its place: it joins that one (a plain
    // placement, the tree there being new).
    bool together = false;
    uint32_t fixed = 0;       // its workspace's fixed number (roles/fixed_workspaces.cpp), 0: a dynamic one
    std::vector<uint64_t> with;  // the windows that belong there with it (roles/solo_workspaces.cpp: familyOf)
    bool floats = false;         // windows lay over one another there (roles/floating.cpp)
};

struct WinMotion {
    enum Kind { Minimize, Restore } kind = Minimize;
    enum Phase { Run, Linger } phase = Run;
    ms_handle icon = 0, timer = 0;
    ms_handle fxTimer = 0;  // Minimize: when its glass and rim start fading; Restore: when it lowers
    bool lowered = false;   // Restore: settling to its resting height before it lands
    ms_rect screenBox{};   // Minimize/Restore: the window's box on screen (it flies in screen space)
    // Minimize with Skia: `icon` is the carry canvas (ui/carry_icon) drawing the whole flight, the
    // window's capture closing onto the tray tile under the fading-in symbolic; ticked by the plugin.
    bool carry = false;
    ms_handle tick = 0;
    double start = 0;            // steady clock, ms
    float t = 0;
    std::pair<float, float> g{};  // the anchor in the window (the tile's centre ends there)
    ms_rect target{};            // the tray tile (screen)
    // Out of the bar and back into it (the tile on a bar: ui::hero::Sheet's break-out): minimizing,
    // `snap` is the window's picture going back in as a drop that coalesces with the bar at its tile;
    // restoring, the window's own item comes out of the tile as a drop that grows into it. `icon`:
    // the app's icon the drop carries.
    std::shared_ptr<ui::hero::Sheet> sheet;
    ui::hero::Spec spec;  // the sheet's (a restore re-aims it when the window's box changes)
    ms_handle snap = 0;
    // Islands mode: down into water where it is / up out of it (shell_ui/bar/water.hpp, as the popouts beside
    // the islands), the stage drawing it; it lands when the stage says (waterLanded).
    bool water = false;
    // Drawn by a plugin's bar (WIT window-motion): its canvas; ticked as the carry is, over `flightMs`.
    ms_handle flight = 0;
    uint32_t flightMs = 0;
};

// A server-side decoration (roles/decoration.cpp): the titlebar's canvas, and the slab under it and
// the window that casts their shadow.
struct Decoration {
    ms_handle bar = 0, slab = 0;
    uint64_t openUntil = 0;  // host.timeMs() its window's open motion runs to: the frame keeps riding it
};

// A closed window's last picture shrinking and fading out
// (roles/window_motion.cpp): the SNAPSHOT node the core handed over.
struct WinClosing {
    ms_handle timer = 0;    // gone by then even if the fade's tail is still going
    Decoration frame;       // its server-side frame, fading with it
};

// r scaled by k about (cx, cy) (roles/decoration.cpp).
ms_rect scaled(const ms_rect &r, float cx, float cy, float k);

// A minimized window's tile in the dock's tray (SET_MINIMIZED_TILE):
// what its box lands on and leaves from, made to match.
struct MinTile {
    ms_rect rect{};  // output-local
    int radius = 0, iconPx = 0;
    float fill[4] = {0, 0, 0, 0};
};

// An app's menu address (kde-appmenu), per appmenu object.
struct AppMenu {
    ms_handle surface = 0;
    std::string service, path;
};

// A client capturing the screen (protocols/capture_monitor.cpp).
struct Capture {
    uint32_t pid = 0;
    ms_handle client = 0;
    std::string exe, appId;
    bool cursor = false, session = false, blanked = false;
    int64_t firstMs = 0, lastMs = 0;
    std::map<ms_handle, ms_handle> sessions;  // monitor -> its session object
    uint64_t window = 0;  // an ext-image-copy-capture of one window: its id
};

// The plugin's own state of an account that isn't on screen.
struct UserState {
    std::map<uint32_t, TileTree> tiles;
    std::map<uint64_t, RestorePoint> restorePoints, maximizeOrigins;
    std::set<uint64_t> maximized, tiledMapped;
    std::map<std::string, LayerGlass> glass;
    std::vector<uint64_t> focusOrder;
    std::vector<uint32_t> fixedShown;
    uint32_t soloShown = 0;
    std::map<uint64_t, ms_rect> freeRects;
};

class Interface : public Plugin {
public:
    Interface(const ms_host *h, std::string_view stash);

    void onUnload() override;
    void onWindow(uint32_t what, const Window &w) override;
    void onLayer(uint32_t what, const LayerSurface &l) override;
    void onWorkspaces(const ms_workspaces &ws) override;
    void onOutput(const ms_output &o) override;
    bool onKey(uint32_t sym, uint32_t mods) override;
    // policy/key_rules.cpp: which keys onKey() may take, told to the core as that changes.
    void onKeyPassed(uint32_t sym, uint32_t mods) override;
    void onHookDone() override;
    void keyRulesSync();
    std::string keysMsg() const;  // msg plugin keys: what the rules go by now (tests)
    uint32_t keyHas() const;
    std::array<uint32_t, 4> keyRulesSaid_{};
    uint32_t shortcutsGen_ = 0;  // shortcuts.conf read again
    bool keyRulesOff_ = false;   // unloading
    void stashSync();                          // interface.cpp
    void stashState(std::ostream &o) const;
    // The windows of a core that is gone (glue/comeback_glue.cpp).
    void comebackSave(std::ostream &o) const;
    bool comebackLine(const std::string &kind, std::istream &in);
    void comebackStart();
    void comebackWindow(uint32_t what, const Window &w);
    bool comebackPlace(const Window &w);
    void comebackMoving(const Window &w);
    bool comebackTimer(ms_handle t);
    bool comebackAct(uint32_t note, const std::string &key);
    std::string comebackMsg() const;
    // An app that ended with the last core may have left programs of its own running. True: they are being stopped, then it is launched.
    bool comebackClears(const svc::AppEntry &app, const std::string &placement, const std::string &more);
    bool comebackProcessExit(ms_handle p);
    void crashTell();  // what brought it down, as a notification
    std::string crash_;
    Comeback comeback_;
    bool comebackOn_ = false, comebackShown_ = false;
    std::map<uint32_t, uint64_t> comebackWs_;  // its workspaces then: their uid now
    std::set<uint64_t> comebackDue_;           // to be minimized or focused once shown
    std::map<uint64_t, std::pair<uint64_t, std::chrono::steady_clock::time_point>> comebackTile_;  // on their way to a workspace (its uid), until when
    ms_handle comebackTimer_ = 0;
    int comebackTries_ = 0;
    uint32_t comebackNote_ = 0;
    struct ProcOf { uint32_t pid = 0; uint64_t start = 0; std::vector<std::string> scopes; };
    mutable std::map<uint64_t, ProcOf> procStarts_;  // a window's process, its start and its scopes
    std::map<ms_handle, std::array<std::string, 3>> comebackStops_;  // what is stopped first: the app, placement and arguments to launch then
    std::string stashed_;
    uint64_t stashedAt_ = 0;
    ms_handle stashTimer_ = 0;
    bool stashNow_ = false;  // its timer has fired
    bool stashStale_ = true;  // a hook ran since that may have changed it
    bool quiet_ = false;      // this one didn't: said at a hook's end, nothing the stash holds is another
    void onKeyRelease(uint32_t sym, uint32_t mods) override;
    void onKeyUp(uint32_t sym, uint32_t mods) override;
    void onKeyGesture(uint32_t what, uint32_t mods) override;
    void onWindowContent(uint64_t window) override;
    uint32_t onDndOver(ms_handle node, double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) override;
    void onDndLeave(ms_handle node) override;
    void onDndDrop(ms_handle node, double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) override;
    void onDndEnd(bool dropped, uint32_t action) override;
    void onDndChanged(bool active) override;
    bool dndOn_ = false;  // a drag and drop is going on, anyone's
    // Drag and drop for the plugin's UI (shell_ui/base/dnd.hpp): every canvas's drops and drags go through it.
    ui::Dnd &dnd();
    // Such a drag held over a bar icon: its workspace, or its popout (glue/drag_hover_glue.cpp).
    class BarDrop;
    void barDropSync();     // the bar's canvas hears drags (after the bar is made, updated or gone)
    void barDropPointer();  // the pointer moved
    void barDropEnd();      // the drag is over
    bool barDropTimer(ms_handle t);
    std::string barDropAt() const;  // what the icon under the pointer would open ("" nothing)
    // The workspace of the window whose bar icon is there (0: the home icon's desktop), -1: none.
    int iconWorkspaceAt(double x, double y) const;
    void onActivity() override {
        const bool dark = kbdRolledDown_;
        kbdActivity();
        usageActivity();
        quiet_ = dark == kbdRolledDown_;
    }
    // Another person's desk came on screen, or ours is back (a core that is the display manager): policy/coming_going.cpp.
    void onDeskShown(bool on) override;
    bool deskShown_ = true;
    bool awayHeld_ = false;            // password requests wait (awaySync)
    void lockTellShown();              // EVENT:ON_SCREEN to our lock
    void awaySync();                   // the desk is away, a lock came or went
    ms_handle deskBackTimer_ = 0;
    bool deskBackTimer(ms_handle t);
    static bool canSwitchScreen();  // there are others to switch to: the login screen has them
    void switchScreen();
    // This person's look for the login screen there (glue/login_look_glue.cpp).
    bool loginLookLater_ = false;  // the core had no ear for it yet
    std::string loginLookStamp_;
    void loginLookSync();
    void onSettled(ms_handle item) override;
    void onFrame(uint64_t nowUs) override;  // emerging sheets (ui::hero::frameAll), one frame on
    void onPointer(double x, double y) override;
    bool onMoveRequest(uint64_t window) override;
    bool onGesture(const ms_gesture &g) override;
    void onGrabEnd(bool cancelled) override;
    bool onDecoration(uint64_t window, bool serverSide) override;
    void onButton(uint32_t button, bool pressed) override;
    void onCaptureFrame(ms_handle client, uint32_t pid, uint32_t protocol, ms_handle output, bool cursor) override;
    void onLuminance(const float *grid, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH) override;
    void onCamera(float position, float zoom, bool settled) override;
    void onTimer(ms_handle t) override;

    void onSocketOpen(ms_handle listener, ms_handle conn, uint32_t pid, std::string_view tag) override;
    void onSocketLine(ms_handle conn, std::string_view line) override;
    void onSocketClosed(ms_handle conn) override;

    void onProtoObject(ms_handle obj, std::string_view iface, uint32_t version, ms_handle client, std::string_view tag) override;
    void onProtoRequest(ms_handle obj, uint32_t opcode, const Args &a) override;
    void onProtoDestroyed(ms_handle obj) override;

    void onSurfaceCommit(ms_handle surface) override;
    void onProcessOpen(ms_handle process, uint32_t pid, std::string_view tag) override;
    void onProcessExit(ms_handle process, int32_t status) override;
    void onCanvasPaint(ms_handle node, const ms_canvas_target &t) override;
    void onCanvasShown(ms_handle node) override { skiaBar_.shown(node), quiet_ = true; }
    // msg plugin paints: canvas paints (and the px they redrew) and timer firings per owner, since
    // the last call (ui/topbar_glue.cpp, interface.cpp). Counting only; nothing changes behaviour.
    struct PaintStat { uint64_t n = 0, px = 0; };
    std::map<std::string, PaintStat> paintStats_;
    std::map<std::string, uint64_t> timerStats_;
    uint64_t paintStatsSince_ = 0;
    void statPaint(const char *who, const ms_canvas_target &t);
    void statTimer(const char *who) { ++timerStats_[who]; }
    std::string paintsMsg();
    bool onCanvasCompose(ms_handle node, const ms_canvas_target &t, const ms_canvas_backdrop &b) override;
    void onOutputCaptured(ms_handle request, const ms_capture *cap) override;
    void onClipboardOwner(std::string_view appId) override;
    void onWindowIcon(uint64_t window, std::string_view name, const uint8_t *rgba, int size) override;
    bool onTouch() override;
    bool onFullscreenMonitor(uint64_t window, uint32_t output) override;  // roles/output_workspaces.cpp
    bool onWindowActivation(uint64_t window, uint32_t kind, std::string_view token) override;  // roles/launches.cpp
    void onFdReady(ms_handle watch, uint32_t events) override;

    std::string onCommand(std::string_view cmd) override;

private:
    // ---- ipc/server.cpp ----
    void handleCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    void reply(ms_handle conn, const std::string &line);
    void broadcast(const std::string &line);
    void windowsChanged();
    void sendShellLayout(ms_handle conn);
    void normalizeShellLayout(const std::string &word);
    void sendSideStyle(ms_handle conn);
    void tagClient(ms_handle conn);
    // ---- policy/keys.cpp ----
    void powerInhibitStart();
    void powerInhibitStop();
    void powerInhibitSchedule(std::chrono::steady_clock::time_point pressTime);
    void kbdHwWatchStart();
    void kbdHwWatchStop();
    bool kbdHwFdReady(ms_handle watch);
    bool kbdFnSyncTimer(ms_handle t);
    bool razerFnKey(uint32_t sym);
    bool powerKey(uint32_t sym);
    bool lockKey(uint32_t sym);  // the lock key held: locks (policy/keys.cpp)
    void lockKeyUp(uint32_t sym);
    bool lockHoldTimer(ms_handle t);
    bool mediaKey(uint32_t sym);
    bool topRowKey(uint32_t sym);
    static bool isSuper(uint32_t sym);
    bool fullscreenShown() const;
    bool launcherKey(uint32_t sym, uint32_t mods);
    void launcherToggle();     // what tapping Super does: the palette or the shell's launcher (not over fullscreen)
    bool stickyKeysOn() const;  // input.conf sticky_keys, on a core that has them (a Super tap then holds Super)
    // Sticky modifiers stand aside for games (policy/game_keys.cpp).
    void gameAppsLoad();
    void gameAppsSave() const;
    std::string gameReason(const Window &w);  // why it is a game, "" not one
    std::string gamePlaceReason(const Window &w);  // the same by the signals that hold from its first commit (no keyboard hold, no pointer lock)
    bool gameKeysOff() const;                 // the focused window is a game and games_keys_off is on
    void gameKeysCheck(uint32_t what, const Window &changed);
    void gameKeysCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    void keyModesPush() const;  // input.conf's keyboard settings to the core, less what a game can't have
    std::set<std::string> gameApps_;            // game_apps.conf: the person's list
    std::map<uint32_t, std::string> gamePidWhy_;  // a process's environment, read once: "Steam", "Proton", "GameMode", ""
    std::map<uint64_t, bool> gameTold_;         // full-screen windows: what the core was told (window_game)
    void gameTell(const Window &w);
    std::string gameWhy_;                       // the focused window's reason, "" none
    std::string gameLastApp_;                   // the last focused app other than Settings (its "Add" button)
    uint64_t gameFocusId_ = 0, gameLockWin_ = 0;  // the focused window; it once it locked the pointer
    // The game workspace and game mode (roles/game_workspace.cpp).
    static constexpr uint32_t kGameFixed = stillwater::util::kGameWorkspace;
    static constexpr uint32_t kFollowNewMs = 150;  // before the view goes to a new window: a dialog may name its parent just after
    // ---- the agent's workspace (roles/agent_workspace.cpp) ----
    static constexpr uint32_t kAgentFixed = stillwater::util::kAgentWorkspace;
    std::map<uint64_t, bool> agentKept_;          // the windows kept there; whether tiled
    std::map<uint64_t, RestorePoint> agentFrom_;  // where each was
    std::map<uint64_t, uint32_t> agentOut_;       // or on which extra monitor
    bool agentTakes(const Window &w);             // glue/web_agent_glue.cpp: a new one of its
    bool agentBars(uint64_t win, uint32_t ws = ~0u) const;  // this window isn't moved (there)
    bool agentPlaceNew(const Window &w, bool quiet);
    void agentMoveIn(const Window &w, bool follow);
    void agentGather(const std::vector<uint64_t> &its, bool follow);
    void agentScatter(bool closing);
    void agentBack(uint64_t id, bool follow);
    void agentLeave(uint64_t win);
    bool agentRestored(const Window &w);
    uint64_t agentCalled_ = 0, agentFocus_ = 0;   // a window the agent has out of the tray, and who had the keyboard
    bool gameMode_ = false;                    // the focused window a game by gamePlaceReason, the setting on
    bool gameWorkspaceOn() const;              // input.conf game_workspace
    bool gameTakes(const Window &w);           // it goes to the game workspace (a game of its own, not a dialog)
    void gameEvict(const Window &game);        // other processes' windows on the game workspace: out, to the strip
    void gameMoveIn(const Window &w, bool follow);  // a window shown already: onto the game workspace
    void gameCheckAll();                       // after the list or the setting changed: games not there go
    bool gameModeKey(uint32_t sym, uint32_t mods, bool &taken);  // game mode: only workspace keys and controls
    void showHome();                           // Super+`: the home workspace
    // ---- policy/shortcuts.cpp: shortcuts.conf (Settings > Keyboard) ----
    void loadShortcuts();
    bool shortcutCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    bool captureKey(uint32_t sym, uint32_t mods);         // CAPTURE_KEYS: every press to the setter
    bool captureKeyRelease(uint32_t sym, uint32_t mods);
    bool userShortcut(uint32_t sym, uint32_t mods);
    void runShortcut(const shortcuts::Binding &b);
    void runShortcutAction(const std::string &id);
    std::vector<shortcuts::Binding> shortcuts_;
    ms_handle keyCapture_ = 0;  // the connection that asked CAPTURE_KEYS 1
    int shortcutDepth_ = 0;     // a remap presses another key: no loops
    // ---- policy/switcher.cpp ----
    void switcherWindow(uint32_t what, const Window &w);
    void switcherPromote(uint64_t id);
    void switcherForget(uint64_t id);
    std::vector<uint64_t> switcherList(uint64_t origin) const;
    void switcherBroadcast();
    void switcherStep(int dir);
    void switcherSelect(int index);
    void switcherCommit();
    void switcherCancel();
    bool switcherKey(uint32_t sym, uint32_t mods);
    void switcherKeyRelease(uint32_t sym);
    void switcherUiShow();
    void switcherUiHide();
    void switcherUiSync(const ui::Theme &theme);
    void switcherRingSync(bool shown);
    // ---- ipc/events.cpp ----
    void stateEvents(const ms_workspaces &ws);
    void minimizeEvents(uint32_t what, const Window &w);
    bool eventTimer(ms_handle t);
    void minimizeLanded(uint64_t id, bool iconComing = false);  // iconComing: a drop's icon still on its way (skiaTileIcon)
    // EVENT:SCROLL_STATE: `force` sends even when it hasn't moved by half a
    // pixel since the last one (the settled frame, a workspace count change).
    void scrollState(float position, bool force = false);
    void applyReservedArea();
    // ---- ipc/windows_json.cpp ----
    std::string windowsJson() const;
    // A workspace's uid for the shell: its own for life, not its index (the
    // docks key their icons by it, and an index shifts when a workspace
    // before it goes). Kept in step by insertWorkspace/cleanupWorkspaces;
    // a count the core changed alone is matched at the end.
    uint64_t workspaceUid(uint32_t index) const;
    void syncWorkspaceUids() const;
    void workspaceUidsSplice(uint32_t at, bool inserted);
    std::string usersJson();

    // ---- protocols/layer_shadow.cpp ----
    void layerShadowRequest(ms_handle obj, uint32_t opcode, const Args &a);
    void applyGlass(const LayerSurface &l);
    std::string layerGlassText(const std::string &ns) const;  // for `msg plugin layers`
    void applyGlass(const std::string &ns);

    // ---- protocols/settings.cpp ----
    void blurFlagsChanged();
    AppearanceFile appearanceRead() const;
    void appearanceApply(bool force);  // the look from TelemetryService.conf (protocols/settings.cpp)
    AppearanceFile appearanceLast_;
    bool appearanceApplied_ = false;
    int appearanceDark_ = -1;
    int64_t appearanceMtime_ = -2;
    // Everything that follows a file, on one timer (glue/housekeeping_glue.cpp).
    FileWatch files_;
    ms_handle houseTimer_ = 0, houseFiles_ = 0;
    uint64_t houseDue_ = 0, houseLast_ = 0;     // when the timer fires, when it last did (host.timeMs)
    uint64_t houseAsked_ = 0, houseUntil_ = 0;  // a look asked for by then (0: none); every second until then
    bool houseOn_ = false, houseChanged_ = true;  // houseChanged_: a watched file or folder did
    void houseStart();
    void houseStop();
    void houseSoon(uint32_t ms);
    void houseSync();
    bool houseBusy() const;
    bool houseTimer(ms_handle t);
    bool houseFdReady(ms_handle watch);
    void houseTick();
    void houseWatch();
    static std::string inputConfPath();
    // The colour palette (ui/theme_sync.cpp): app_theme.json's schemes from the seed keys, and
    // the decoration and splash palettes pushed from them (protocols/settings.cpp).
    void themeSync(bool force);
    int accountDarkFlag();  // the account on screen's own isDarkMode (-1: none recorded)
    void lookPalettePush(uint32_t islandArgb, uint32_t textArgb);
    void lookSplashPush(const uint32_t colors[11], uint32_t strengthPct, uint32_t shadePct);
    std::string themeWallKey_, themeWallSeed_;  // the wallpaper's identity and the seed it gave
    std::string themePushed_;                   // the palettes last pushed
    void themeWatch();                          // app_theme.json changed by someone else: resync
    // ui/reminder_glue.cpp: the shell's Reminder, rung with no shell.
    void reminderSync();
    bool reminderTimerFired(ms_handle t);
    void reminderRing(bool missed);
    void reminderClose();
    std::string reminderSig_, reminderLabel_;
    int64_t reminderTarget_ = 0;
    ms_handle reminderTimer_ = 0;
    uint64_t reminderCard_ = 0;
    std::shared_ptr<ui::NoticeContent> reminderContent_;
    int64_t themeFileStamp_ = -2;               // its mtime after our last look
    void setColorAdjustment(uint32_t temperatureK, uint32_t contrastPct, uint32_t gammaPct, bool invert);
    void settingsRequest(ms_handle obj, uint32_t opcode, const Args &a);
    bool screensaverRequest(ms_handle obj, uint32_t uid, uint32_t opcode, const Args &a);
    void updateIdleInhibit();
    void pushLook() const;
    void setShadowHeights(uint32_t windowPct, uint32_t popoutPct);  // set_shadow_heights, msg plugin heights
    // ---- protocols/session_apps.cpp: plugin apps in the app list, zmyshell_apps_v1 ----
    void sessionAppsSync();
    void sessionAppsBound(ms_handle obj);
    void sessionAppsGone(ms_handle obj);
    void sessionAppsRequest(ms_handle obj, uint32_t opcode, const Args &a);
    std::string sessionAppIcon(const ext::AppInfo &a);
    ms_handle appsGlobal_ = 0;
    std::set<ms_handle> appsObjs_;                // bound zmyshell_apps_v1 objects
    std::vector<SessionApp> appsSent_;            // what they were last told
    bool appsIconPending_ = false;                // an icon waits for the GPU (extPoll retries)

    // ---- protocols/background_effect.cpp ----
    void bgEffectRequest(ms_handle obj, uint32_t opcode, const Args &a);
    void bgEffectGone(ms_handle obj);

    // ---- protocols/hero.cpp ----
    void heroRequest(ms_handle obj, uint32_t opcode, const Args &a);
    const LayerSurface *heroSurface(const std::string &ns) const;
    void heroLayerMapped(const LayerSurface &l);
    void heroLayerGone(const LayerSurface &l);
    void heroStart(const std::string &ns, Hero &h, const LayerSurface &l, bool towardPanel, uint32_t serial, bool held);
    float heroZ() const;
    void heroPlace(Hero &h, uint32_t curve);
    void heroArm(const std::string &ns, Hero &h);
    bool heroTimer(ms_handle t);
    bool heroSettled(ms_handle node);
    void heroLand(const std::string &ns, Hero &h);
    void heroDone(const std::string &ns, const Hero &h, uint32_t serial, bool expanded);
    void heroLandAll();
    bool heroDropFor(const Hero &h, const LayerSurface &l) const;
    void heroHoldForTakeover(const std::string &ns, const Hero &h);
    void heroFollowShape(const LayerSurface &l, const ms_rect &shape);

    // ---- roles/tiling.cpp ----
    static constexpr uint32_t kNoWorkspace = 0xffffffffu;
    static constexpr uint32_t kMaxWorkspaces = 32;  // the core's (wm.rs MAX_WORKSPACES)
    bool tiles(const Window &w) const;
    uint32_t tiledWorkspaceOf(uint64_t id) const;
    bool restoreExact(uint64_t id, const RestorePoint &p);
    void tilingWindow(uint32_t what, const Window &w);
    void placeNewWindow(const Window &w);
    bool followNewTimer(ms_handle t);
    void placeRestored(const Window &w);
    void shiftRestorePoints(uint32_t at, bool inserted);
    void layoutWorkspace(uint32_t ws, uint64_t moved = 0);
    ms_rect tileArea() const;
    std::vector<std::pair<uint64_t, ms_rect>> tileRects(const TileTree &t) const;
    std::vector<tiling::Handle> tileHandles(uint32_t ws) const;
    void layoutAll();
    void pruneTiles();
    void saveTiles(std::ostream &o) const;
    void loadTiles(std::istream &line);
    void loadRestorePoint(const std::string &kind, std::istream &line);

    // ---- roles/capacity.cpp ----
    const OutputInfo *mainOutputInfo() const;
    tiling::Size keyboardRoom() const;
    int mainLimit() const;                     // the most a strip workspace tiles: the main monitor's
    tiling::Space tileSpace(ms_rect area, int limit) const;  // that room, with every smallest size
    tiling::Space mainSpace(bool floats = false) const;
    tiling::Space outSpace(const OutputInfo &o) const { return tileSpace(outTileArea(o), outLimit(o)); }
    TileTree &tileTree(uint32_t ws);           // tiles_[ws], told the main monitor's room
    TileTree &outTree(uint32_t id);            // outTiles_[id], told its monitor's room
    bool holdsMaximized(const TileTree &t) const;
    bool roomOn(uint32_t ws, uint64_t win) const;  // the workspace tiles `win` too (or has it)
    void syncSpaces();
    void ownSize(uint32_t what, const Window &w);  // the window's own smallest size, as it changes
    void enforceLimits();                      // workspaces over their limit or sizes: rearranged, else the newest out onto the strip
    std::map<uint64_t, tiling::Size> ownSizes_;  // tiles' px, only those over the usual smallest
    bool limitsDue_ = false;                   // to enforce once the drag is over
    bool enforcing_ = false;

    // ---- roles/extra_outputs.cpp ----
    const OutputInfo *pointerOutput() const;               // the extra output under the pointer, null on the main one
    bool offMainAt(double x, double y) const;              // (x, y) (main px) is on an extra output
    ms_rect outTileArea(const OutputInfo &o) const;        // its tiles' area, its own px
    int outLimit(const OutputInfo &o) const;               // how many it tiles
    std::vector<std::pair<uint64_t, ms_rect>> outTileRects(uint32_t id, const TileTree &t) const;
    uint32_t outputOf(uint64_t win) const;                 // the extra output whose tree holds it, 0 if none
    uint32_t winSpace(const Window &w) const;              // its rect's item space: MS_SPACE_OUTPUT(id) or its workspace
    void layoutOutput(uint32_t id);
    void layoutOutputs();
    bool outputWindow(uint32_t what, const Window &w);     // tilingWindow's part: true if it was an extra output's
    bool moveToOutput(uint64_t win, uint32_t id, const Lanes *as = nullptr);
    void releaseFromOutput(uint64_t win, uint32_t ws);     // off its output, onto workspace ws (the caller tiles it)
    void outputToStrip(uint64_t win);                      // alone on a new workspace at the dynamic ones' end
    TileRects outPreview(uint32_t id) const;               // the outlines there for the drag as it stands
    void onOutputs() override;
    void onFinger(ms_handle node, uint32_t id, uint32_t phase, double x, double y) override;
    void onKeymap(std::string_view faces) override;
    void onPosture(uint32_t flags) override;
    void onTextField(uint32_t flags) override;
    // The overview's symbolic of the monitors (top right).
    ms_rect outSymbolsBox() const;                         // where it sits (main px), empty without extra outputs
    // The extra output whose symbol is there (0 if none), and where on it (that output's px).
    uint32_t outSymbolAt(double x, double y, double *lx = nullptr, double *ly = nullptr) const;
    uint32_t dragHome() const;                             // the carried window's own space (roles/tile_drag.cpp)
    ms_rect dragHomeScreen(const ms_rect &r) const;
    void outSymbolsSync();
    void outSymbolsClear();
    void outFlash(uint32_t id);                            // a drop there: its symbol lit a moment
    bool outTimer(ms_handle t);
    std::string outStatus() const;
    // ---- roles/output_previews.cpp: the extra monitors' previews beside the zoomed-out strip ----
    struct OutPreview {
        struct Win {
            ms_handle node = 0;                  // its picture
            ms_frect rect{};                     // on the preview (main px)
            float lift = 0.f;
            bool held = false;                   // carried: in the hand, not here
            bool dirty = false;                  // committed since its picture was taken
            std::chrono::steady_clock::time_point shot{};
        };
        ms_handle desk = 0, ring = 0, winRing = 0;  // the monitor, lit; its window pointed at
        std::map<uint64_t, Win> wins;
        std::map<uint64_t, ms_handle> outlines;  // a drop's tiles
        ms_frect box{};
        float open = -1.f;
        bool lit = false, winLit = false;
        int deskW = 0, deskH = 0;                // the wallpaper as painted: px, of which, or the gradient of
        uint32_t deskSerial = 0;
        SplashPalette deskOf;
    };
    std::vector<std::pair<uint32_t, ms_frect>> outPreviewBoxes() const;  // at rest, main px
    uint32_t outPreviewAt(double x, double y, double *lx = nullptr, double *ly = nullptr) const;
    uint32_t outStandInAt(double x, double y, double *lx = nullptr, double *ly = nullptr) const;  // a preview or a symbol
    std::vector<std::pair<uint64_t, ms_rect>> outShownWindows(uint32_t id) const;
    uint64_t outShownWindowAt(uint32_t id, double lx, double ly) const;
    ms_frect outPreviewRect(uint32_t id, const ms_rect &r) const;
    void outPointed(uint32_t &output, uint64_t &window) const;
    void outPreviewPointer();
    bool outPreviewClick(double x, double y, uint64_t pressed);
    void outWallLoad();
    void outDeskPaint(OutPreview &p, const ms_frect &box);
    void outPreviewsSync();
    void outPreviewDrop(OutPreview &p);
    void outPreviewsClear();
    void outPreviewsUnload();
    void outPreviewShot(uint64_t id, OutPreview::Win &w);
    void outPreviewCommit(ms_handle surface);
    void outPreviewDirty(uint64_t window);
    bool outPreviewTimer(ms_handle t);
    std::string outPreviewStatus() const;
    void saveOutTiles(std::ostream &o) const;
    void loadOutTiles(const std::string &kind, std::istream &line);

    // ---- roles/split_handles.cpp ----
    bool splitHandlesAvailable() const;
    void splitHandlesSync();
    bool splitPointer();
    bool splitButton(uint32_t button, bool pressed);
    bool splitGrabEnd();
    void splitUnload();
    void splitCursor(const char *name);
    // A new dynamic workspace at `at`, kept before the fixed ones: `at` is
    // where it went (moved back to the fixed ones' start if it was past it).
    bool insertWorkspace(uint32_t &at);
    bool insertWorkspaceAt(uint32_t at);  // exactly there (the fixed ones' own)
    bool workspaceOccupied(uint32_t ws) const;
    void cleanupWorkspaces();
    void scheduleCleanup();
    bool cleanupTimer(ms_handle t);
    void insertWorkspaceWithWindow(uint32_t at, uint64_t id);

    // ---- roles/pip.cpp ----
    bool pipMatches(const Window &w) const;
    bool browserPip(const Window &w) const;
    double filmShape(const Window &w) const;
    void filmFull(const Window &w, bool full);
    void pipOutput();
    uint64_t pipVideoFor(const Window &w) const;
    std::string pipConfPath() const;
    ms_rect pipBox(const Window &w) const;
    void applyPip(const Window &w);
    ms_rect pipRectNow(const Window &w);
    bool pipWindow(uint32_t what, const Window &w);
    void pipOverview();
    void pipFold(const Window &w, const ms_rect &r);
    bool pipSettled(const Window &w);
    bool pipMoveRequest(uint64_t id);
    void pipMovePointer();
    ms_rect pipHeld(uint64_t id, ms_handle surface, const ms_rect &r);
    void pipResizePointer();
    void hotCorner();
    void edges();
    bool edgeTop_ = false, edgeTopRight_ = false, edgeRight_ = false, edgeBottom_ = false;
    bool hotCornerArmed_ = true;
    bool onResizeRequest(uint64_t window, uint32_t edges) override;
    bool pipGrabEnd();
    std::string pipMsg() const;  // msg plugin pip: each PiP window, app or video, and its box
    void loadPip();

    // ---- roles/float_containers.cpp ----
    void onTopCheck(const Window &w);                // small X11 windows that ask for always-on-top: into a container
    bool onTopApp(const std::string &appId);         // not one the person took back out
    void onTopAppSet(const std::string &appId, bool on);
    bool floatContainersOn() const;                  // input.conf float_containers (default on)
    bool inContainer(uint64_t id) const;             // a PiP-layer app's or a person's floating window, in its container
    bool canFloatContain(const Window &w) const;     // may go in (a floating window of its own, main output)
    bool containerIn(uint64_t id);
    bool containerOut(uint64_t id);
    bool containerToggle(uint64_t id);               // the bar icon: show + focus, focus, or hide
    std::string containersMsg(std::string_view args);  // msg plugin containers [toggle|in|out <id>]

    // ---- roles/floating.cpp: full UI mode (experimental): a workspace is tiled or its windows lie over one another ----
    bool freeMode() const;                   // input.conf floating_windows
    bool floatsOn(uint32_t ws) const;        // that workspace's do
    bool startsFloating() const;             // a new workspace's do (input.conf floating_start)
    bool arrangeable(uint32_t ws) const;     // it can be either
    void layoutToggle();                     // the bar's button: the workspace in view the other way
    bool freeNumber(uint32_t n) const;       // that numbered one was left so, or starts so
    void freeNumberNote(uint32_t n, bool on);
    std::vector<uint64_t> byUse(std::vector<uint64_t> v, uint64_t first = 0) const;  // the one used last first
    Lanes tiledAs(uint32_t ws, uint64_t first, std::vector<uint64_t> &over) const;   // a floating one's windows as tiles
    TileRects floatingAs(uint32_t ws) const;                                         // a tiled one's floating
    TileRects layoutPreview(uint32_t ws, uint64_t first) const;                      // what layoutSet to the other would show
    void layoutSet(uint32_t ws, bool floats, uint64_t first = 0);
    ms_rect frameRect(const Window &w) const;  // a floating window's, frame and all, as it is now
    void gripSync(const Window &w, uint32_t curve);
    void gripDrop(uint64_t id);
    std::map<uint64_t, ms_handle> grips_;    // unseen, round each floating window: its edges
    void freeCarry();                        // moved by its title bar to a screen edge or the bar: carried from there
    bool isFree(const Window &w) const;
    ms_rect freeDefault(const TileTree &t, uint64_t id) const;
    ms_rect freeHeld(ms_rect r) const;
    std::vector<std::pair<uint64_t, ms_rect>> freeRectsOf(const TileTree &t) const;
    void freePlace(const TileTree &t);
    bool freeSyncNatural(const Window &w);   // lock in a floating window's committed natural size
    float windowZ(const Window &w) const;    // the height of a window and its frame at rest
    void stackSync();                        // heights, by which was used last
    bool freeGrab(uint64_t id, uint32_t edges);  // its title bar (0) or edges in the hand
    bool freeFollows(uint64_t id) const;
    void freeApply(const Window &w, const ms_rect &outer);
    void freePointer();
    bool freeGrabEnd(bool cancelled);
    ms_rect freeDropAt(uint64_t id, double x, double y) const;
    void freeModeChanged();
    uint32_t indexOfUid(uint64_t uid) const;
    std::string freeMsg(std::string_view args);
    std::map<uint64_t, ms_rect> freeRects_;  // frame and all, in its workspace
    std::set<uint64_t> freeNatural_;         // floating windows awaiting their own initial size (configure 0x0)
    std::map<uint64_t, float> stackZ_;       // the windows lying over one another now
    struct FreeGrab {
        uint64_t win = 0;
        uint32_t edges = 0;
        ms_rect from{};
        std::pair<double, double> press{};
        bool escaped = false;
    } freeGrab_;
    ms_rect freeDrop_{};                     // where the overview's drag would put it

    // ---- roles/decoration.cpp ----
    uint32_t gripEdges(uint64_t *id = nullptr) const;  // the edges the pointer is on, by a frame's grip
    std::string gripCursor_;
    bool decorated(const Window &w) const;
    ms_rect decorationContent(const ms_rect &outer) const;
    ms_rect decorationOuter(const ms_rect &content) const;
    // MS_CURVE_WINDOW_OPEN: the window has just started the core's open
    // motion; the frame grows and fades in with it.
    void applyDecoration(const Window &w, uint32_t curve = MS_CURVE_DEFAULT);
    std::map<uint64_t, Decoration>::iterator makeDecoration(const Window &w);
    bool decorationRide(const Window &w, const ms_rect &content, float radius, uint32_t curve);
    void decorationLand(const Window &w);
    void decorationDrop(uint64_t id);
#ifdef MYSHELL_HAVE_SKIA
    ui::FrameSpec decorationSpec(const Window &w, int width) const;
#endif
    void decorationCarry(const Window &w, ms_handle node, float h);
    void decorationDraw(const Window &w, ms_handle bar, int width);
    void decorationsThemed();
    void decorationMaximized(const Window &w);
    void decorationDestroy(const Decoration &d);
    void decorationsUnload();
    Decoration takeDecoration(uint64_t id);
    const Window *decorationAt(float &x, float &y) const;
    void decorationPointer();
    bool decorationButton(uint32_t button, bool pressed);

    // ---- roles/window_motion.cpp ----
    void motionWindow(uint32_t what, const Window &w);
    bool motionSettled(ms_handle item);
    bool motionTimer(ms_handle t);
    bool rimBenchTimer(ms_handle t);                                          // policy/rim_bench.cpp
    std::string rimBenchMsg(std::string_view args);                           // msg plugin rimbench
    struct {
        std::vector<ms_handle> nodes;
        ms_handle timer = 0;
        uint32_t material = 0;
        bool rim = true;
        bool popout = false;  // at the popout height, not 3.5
        bool still = false;   // placed once along the top, not drifting
        uint64_t frame = 0;
    } rimBench_;
    bool onClosing(uint64_t window, ms_handle node) override;
    bool inMotion(uint64_t id) const;
    // Where r (workspace ws's px) is on screen now, zoom included (the
    // core's to_screen), and back: a screen point in ws's px.
    ms_rect onScreen(uint32_t ws, ms_rect r) const;
    // The same, with the camera at `position` and `zoom` (where a move is headed).
    ms_rect onScreenAt(uint32_t ws, ms_rect r, float position, float zoom) const;
    void toSpace(uint32_t ws, double sx, double sy, double &lx, double &ly) const;
    // The glass a translucent surface over `box` (screen px) wants, for every bar style and
    // popout alike: live where a window will be under it once the view settles (zoom and
    // camera included) or while a gesture moves things under it, else the cached desktop
    // picture (which the core reads back through the camera when zoomed out).
    uint32_t glassBehind(const ms_rect &box, bool gesture = false) const;
    // The same for a popout: none when its cards are opaque (beside the islands: always, as glassBehind).
    uint32_t popoutGlass(const ui::Theme &theme, const ms_rect &box, bool gesture = false) const;
    // Every drawn window's box on screen as the view will settle (glassBehind's input).
    std::vector<ms_rect> windowsOnScreen() const;
    // The theme's palette, reloaded when the theme file changes.
    const ui::kit::Palette &themePalette() const;
    mutable ui::kit::Palette themePalette_;
    mutable int64_t themePaletteStamp_ = -1;
    mutable bool themePaletteLoaded_ = false;
    // The top bar's strip (logical px from the top edge): the shell's compact strip, or an
    // installed top style's own thickness. 0 in any other layout.
    int topStripPx() const { return topBarLayout() ? (styleThickness_ > 0 ? styleThickness_ : kCompactStrip) : 0; }
    // A plugin bottom bar's part along the screen's top (BarStyleSpec::strip), else 0.
    int styleStripPx() const { return bottomBarLayout() && !settings_.barStyle.empty() ? styleStrip_ : 0; }
    // What a full-screen window covers, and a maximized one: all but that strip, which stays.
    ms_rect coverBox(const Window &w) const {
        const int s = w.fullscreen() ? 0 : styleStripPx();
        return {0, s, world.output.rect.w, world.output.rect.h - s};
    }
    int styleStrip_ = 0;
    // The plugin bar in force floats (BarStyleSpec::floats, the person's choice): it keeps no room.
    bool barFloats() const { return !settings_.barStyle.empty() && styleFloats_; }
    bool styleFloats_ = false;
    bool setBarStyleFloat(bool on);
    bool setBarStyleShrink(bool on);
    // A floating bar comes out for this long (a window on its way into it).
    void barSummon(uint32_t ms);
    uint64_t barSummonUntil_ = 0;
    ms_handle barSummonTimer_ = 0;
    // The workspaces run in a row (the overview, swipes, the camera): under the top bar, and
    // beside the bottom bar; an installed style says for itself (BarStyleSpec::horizontalWorkspaces).
    bool horizontal() const {
        if (!settings_.barStyle.empty() && styleRow_ >= 0) return styleRow_ != 0;
        return topBarLayout() || bottomBarLayout();
    }
    // The installed style's horizontalWorkspaces (barStyleAdopt); read only while settings_.barStyle
    // names it, so whatever goes back to a built-in (which clears that) needs no step here.
    int styleRow_ = -1;
    StripAxis axis() const { return StripAxis{horizontal()}; }
    // The compact top bar is the shell's chrome (else the bottom bar or the sidebar).
    bool topBarLayout() const { return settings_.shellLayout == "topbar"; }
    bool bottomBarLayout() const { return settings_.shellLayout == "bottombar"; }
    // The sidebar drawn as one edge-to-edge bar (either the standalone bottom bar, or Settings >
    // Desktop > Dock > Style = Bar).
    bool sideBarStyle() const { return bottomBarLayout() || (settings_.shellLayout == "sidebar" && settings_.sideStyle == "bar"); }
    // That bar's edge: 0 right, 1 left, 2 bottom (ui::BarModel::edge).
    // The thin bottom bar (ui::SideBar::thin): a dock icon's menu is the start panel's Dock tab.
    bool thinBottomBar() const { return bottomBarLayout(); }
    int sideBarEdge() const { return bottomBarLayout() ? 2 : settings_.barEdge == "left" ? 1 : 0; }
    // The sidebar as islands (the built-in bar's).
    bool islandsLayout() const { return !topBarLayout() && !sideBarStyle(); }
    int effectiveDockWidth() const {
        if (styleThickness_ > 0 && !topBarLayout()) return styleThickness_;
        if (islandsLayout()) return std::max(46, settings_.islandIcon + 14) + 8;  // (the islands' gap each side)
        return bottomBarLayout() ? std::clamp(settings_.dockWidth, 32, 42) : settings_.sideIcon + 12;
    }
    // Bar styles (styles/bar_style_registry.hpp, glue/bar_style_glue.cpp): the registry (built on
    // first use, the installable ones loaded then; it goes after the bar in skiaBarUnload), the
    // style in force, choosing one (false: no such style), and its thickness (0: a built-in's own).
    bar::BarStyleRegistry &barStyles() const;
    std::string barStyleId() const;
    bool setBarStyle(const std::string &id, const std::string &edge = {});
    void barStyleAdopt(const std::string &id);  // the words above from a style (no save, no restart)
    std::string barStyleMsg(std::string_view args);  // msg plugin barstyle [id [left|right]]
    mutable bar::BarStyleRegistry *barStyles_ = nullptr;
    int styleThickness_ = 0;
    // The compact top bar's strip, flush with the screen's top edge (the
    // shell's TopBarIsland barHeight).
    static constexpr int kCompactStrip = 34;
    bool compactTopBar() const { return settings_.shellLayout == "topbar" && settings_.shellCompact == 1; }
    void motionBody(const Window &w, uint32_t &material, float fill[4], bool filled = false) const;
    uint32_t windowGlass(const Window &w, float *opacity = nullptr) const;
    std::vector<ms_rect> appGlassBoxes(const Window &w) const;  // protocols/background_effect.cpp
    uint32_t glassFor(const Window &w) const;
    float windowRadius() const;
    float carriedZ() const;
    float restZ(const Window &w) const;
    ms_rect windowBox(const Window &w) const;
    void revealWindow(const Window &w, const ms_rect &box, float radius, const ms_rect &content, float contentRadius, uint32_t curve,
                      bool filled = false);
    void motionLand(uint64_t id);
    void motionArrive(uint64_t id);
    // The card -> window hero (CardHero): how far a firm spring on `curve` released from rest has
    // gone after `ms` (0..1); the window put on the card and sent growing into `to`; the icon's
    // frame (false once it has faded out).
    double springAt(uint32_t curve, double ms) const;
    double springTimeTo(uint32_t curve, double fraction) const;
    void heroFromCard(const Window &w, const ms_rect &to, const ms_rect &card, float cardRadius, const ms_rect *picture = nullptr);
    // What the bars' glass shows of a window growing into its place (roles/glass_stills.cpp).
    void growthStart(const Window &w, uint32_t space, const ms_rect &clip, float radius, const ms_rect &pic, const ms_rect &to, bool opens, uint32_t curve);
    void growthCard(uint64_t id, ms_handle node, const ms_rect &r, float radius, const float fill[4]);
    void growthStop(uint64_t id);
    bool growthTimer(ms_handle t);
    void growthDrew(ms_handle surface);  // a window's surface, or a part of it, has a new picture
    bool growthPaint(ms_handle node, const ms_canvas_target &t);
    void growthUnload();
    bool heroIconTick(CardHero &h);
    // The launch splash: the card with the app's icon in a new tiled window's tile from its first
    // commit, growing into the window when it maps (the original's Window splash, minus its hold).
    void splashShow(const Window &w, bool create);
    bool splashMap(const Window &w);
    void splashHero(uint64_t id);
    void splashLand(uint64_t id);
    void splashDrop(uint64_t id);
    void splashAbandon(uint64_t id);
    bool splashFollow(uint64_t id, const ms_rect &box);
    bool splashTimer(ms_handle t);
    bool splashSettled(ms_handle item);
    void splashUnload();
    // The popout morph (roles/window_motion.cpp): a plugin app's window started from a bar button
    // opens out of that button and closes back into it.
    void appMorphNote(const Window &w, const ext::AppPlace &a);
    bool appMorphOpen(const Window &w);
    bool appMorphClose(const Window &w, ms_handle node);
    bool appMorphSettled(ms_handle item);
    bool appMorphTimer(ms_handle t);
    void appMorphDrop(uint64_t id);
    struct AppMorph;
    void appMorphLand(ms_handle surface, AppMorph &m);
    void closingDone(ms_handle node);
    MinTile predictTile(const Window &w) const;
    void minimizeTileKnown(uint64_t id, int depth = 0);  // depth: through its dialogs (roles/dialogs.cpp)

    // ---- roles/tile_drag.cpp ----
    void dragPointer();
    void dragBegin(float from = 0.f);
    void placeCard(uint32_t curve);
    void dragTarget();
    bool dragKey(uint32_t sym);
    bool dragSettled(ms_handle item);
    void dragHandOver();
    void dragExpand();
    ms_handle carryIcon(const std::string &appId);
    bool carryPickup(const Window &w, const ms_rect &screenBox, float from);
    ms_handle pictureOf(const Window &w);
    void landLook();
    ms_handle carryCanvas(const Window &w, const ms_rect &screenBox, float gx, float gy, float cardW, float cardH, float cardRadius,
                          float iconPx, const float fill[4]);
    bool minimizeCarry(const Window &w, const ms_rect &box, const MinTile &t);
    bool flightStart(const Window &w, const ms_rect &box, const MinTile &t, bool minimizing);
    void flightTick(uint64_t id);
    ms_handle barFlight(const Window &w, const ms_rect &box, const MinTile &t, bool minimizing);  // glue/bar_menu_glue.cpp
    uint32_t barFlightMs(bool minimizing) const;
    bool barFlightStep(ms_handle flight, float t);
    void barFlightAim(ms_handle flight, const ms_rect &box, const ms_rect &tile);
    void barFlightClose(ms_handle flight);
    bool minimizeBreak(const Window &w, const ms_rect &box, const MinTile &t);
    bool restoreBreak(const Window &w, const ms_rect &box, const MinTile &t);
    bool restoreFollow(uint64_t id, const ms_rect &box);  // a restore out of the bar: aimed at its new box
    // Islands mode (shell_ui/bar/water.hpp): a window going under / coming up in place, from and toward
    // `from` (its tile, its button). False where it can't (another layout, framed, fullscreen...).
    bool waterSpec(const Window &w, const ms_rect &box, const ms_rect &from, ui::hero::Spec &s) const;
    bool minimizeWater(const Window &w, const ms_rect &box, const MinTile &t);
    bool restoreWater(const Window &w, const ms_rect &box, const MinTile &t);
    void waterLanded(ms_handle h, int state);  // the stage's run for item / node `h` landed (1 open, 2 shut)
    void minimizeCarryTick(uint64_t id);
    void minimizeCarryPlace(const Window &w, const WinMotion &m);
    void carryTick();
    void carryPlace();
    void carryAim(bool window, float zoom);
    float carryZoom() const;
    void carryToIcon();
    ms_frect pictureBox(float x, float y) const;
    void dragIconDestroy(ms_handle node);
    bool carryPaint(ms_handle node, const ms_canvas_target &t);
    void carryUnload();
    bool dragTimer(ms_handle t);
    void dragFinish();
    void dragEdge();
    bool dragStep(int dir);                          // the next workspace on screen, a new one if need be
    int stripEndAt() const;                          // the pointer at an end of the strip that is a screen edge: -1, 1; 0
    bool barAt(double x, double y) const;            // on the bar (or, where it takes no room, at its edge)
    bool barEmptyAt(double x, double y) const;       // ... where nothing takes a carried window
    void dragEdgeGlide();
    void dragZoomIn(uint32_t ws);
    void dragEnterZoom();
    void dragIcons();
    void dragMinimizeNow();
    void clearWsOutlines();
    void fadeWsOutlines();
    void dragOutlines(uint32_t ws, const std::vector<std::pair<uint64_t, ms_rect>> &rects);
    void dragSlot(uint32_t before);
    void slotSymbolic(uint32_t gap, ms_handle &frame, ms_handle &fill, bool open, uint32_t curve);
    uint32_t dragGapAt(double &gapPx) const;
    std::vector<Lanes> dragPlace(const TileTree *t, const tiling::Space &s, double lx, double ly) const;
    TileRects dragPreview(const TileTree *t, const tiling::Space &s, bool own) const;
    ms_rect cardIn(uint32_t ws, const ms_rect &box) const;

    // ---- roles/overview.cpp ----
    // The zoomed-out view, the overview's and a carried window's (the
    // original's chromeRestZoom).
    static constexpr float kViewZoom = 0.5f;
    void setupOverview();
    void overviewParams();
    bool ensureBackdropShadow();  // true: the strips were (re)made
    void openOverview();
    void closeOverview(int ws = -1);
    void toggleOverview() { ov_.open || (!ownsOverview_ && world.workspaces.overview) ? closeOverview() : openOverview(); }
    bool overviewShown() const { return ownsOverview_ ? ov_.open : world.workspaces.overview != 0; }
    // The view, as every part that looks different zoomed out asks it (glass, PiP, the bars,
    // the split handles):
    //  - aimed out: the camera is headed zoomed out or held there (the overview open, a carried
    //    window's view); the plugin's own state, so it holds from the call that zooms, not a loop
    //    later as the core's world.workspaces.overview does;
    //  - zoomed out: any of the view is off 1:1 now, opening, or still closing.
    bool viewAimedOut() const { return ownsOverview_ ? ov_.open || drag_.zoomed : world.workspaces.overview != 0; }
    bool viewZoomedOut() const { return viewAimedOut() || overviewShown() || cameraZoom_ < 0.999f; }
    void overviewSelect(int dir);   // the cross-axis arrows: the next window that way in view
    void overviewRing();            // the ring around the picked window (none: gone)
    void overviewLabels(float open);
    ms_rect backdropFrame() const;  // the box the backdrop's inset shadow lines
    uint64_t overviewWindowAt(double x, double y) const;
    int overviewWorkspaceAt(double x, double y) const;
    bool overviewButton(uint32_t button, bool pressed);
    void overviewPress(double x, double y);
    void overviewClick(double x, double y);
    bool overviewKey(uint32_t sym, uint32_t mods);
    void overviewStep(int dir);
    void overviewSwipeBegin();
    void overviewSwipeMove(double d);
    void overviewSwipeCamera();
    void overviewSwipeEnd();
    void overviewChrome();
    void overviewLayer(const LayerSurface &l);
    void overviewEvents();
    void overviewUnload(std::ostream &o);
    void dockDragging();
    float viewProgress() const;
    bool onAxis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source) override;

    // ---- ipc/lock_controls.cpp ---- (what the lock screen shows and does through the plugin)
    bool lockClient(ms_handle conn) const {  // the lock screen, of the compositor's own account
        auto c = clients_.find(conn);
        return c != clients_.end() && c->second.role == "lock" && c->second.uid == primaryUid();
    }
    bool lockControlCommand(ms_handle conn, const std::string &cmd, const std::string &rest);
    void lockAppsSync(ms_handle only = 0);   // EVENT:LOCK_APPS likewise, to the locks that asked
    void lockMediaSync(ms_handle only = 0);  // EVENT:LOCK_MEDIA to the lock, when it changed (`only`: to it, always)
    bool lockPowerProcessExit(ms_handle process, int32_t status);
    svc::NativeRows paletteSessionRows();
    void paletteSessionActivate(const std::string &action);
    // ---- ipc/session.cpp ----
    void lockSession(ms_handle conn, bool awake = false);  // awake: "Lock and stay awake"
    bool lockProcessExit(ms_handle process, int32_t status);
    void killApps(uint32_t except);
    void setScale(float scale);
    std::string sceneText() const;
    void scrollBy(double px);
    void scrollSnap();
    void captureWindow(ms_handle conn, uint64_t id);
    bool scrollTimer(ms_handle t);
    double swipeSensitivity() const;
    void swipeUpdate(double dx, double dy);
    void swipeEnd();
    void fullscreenSwipeUpdate(double dx, double dy);

    // ---- policy/supervisor.cpp ----
    void loadComponents();
    void startSupervisor();
    void startComponent(Component &c);
    void setComponentState(Component &c, Component::State s);
    void onComponentExit(Component &c, int32_t status);
    bool restartComponent(const std::string &name);
    void restartAllComponents();
    void componentHello(ms_handle conn);
    void supervisorTick();
    bool supervisorTimer(ms_handle t);
    // ---- policy/heartbeat.cpp ----
    void startHeartbeat();
    bool heartbeatTimer(ms_handle t);
    void heartbeatCheck(uint64_t id);
    void onWindowPinged(uint64_t window, int64_t waited) override;
    void heartbeatWindow(uint32_t what, const Window &w);
    void setHang(uint64_t id, bool hung, bool closePending);
    void closeWindow(uint64_t id);      // host.close() and watch for a hung app
    bool forceQuitWindow(uint64_t id);  // SIGKILL to its client
    bool windowHung(uint64_t id) const;
    bool windowClosePending(uint64_t id) const;
    std::string componentsText() const;
    void sendComponents(ms_handle conn);

    // ---- protocols/appmenu.cpp ----
    void appMenuRequest(ms_handle obj, uint32_t opcode, const Args &a);
    void appMenuGone(ms_handle obj);
    std::string appMenuEvent() const;
    void refreshAppMenu();
    // ---- protocols/autocorrect.cpp ----
    void autocorrectRequest(ms_handle obj, uint32_t opcode, const Args &a);
    bool autocorrectKey(uint32_t sym, uint32_t mods);
    void autocorrectKeyRelease(uint32_t sym);
    bool autocorrectCommitText(const std::string &text);
    std::string autocorrectMsg(std::string_view args);  // msg plugin autocorrect [on|off|toggle]
    void autocorrectWatch();  // input.conf's key: the daemon started or stopped with no shell
    int64_t autocorrectConfStamp_ = -2;
    bool autocorrectOn_ = true;

    // ---- policy/languages.cpp ----
    void langInit();
    void langWatch();
    void langApplyKeymap(const plugins::ResolvedInputSource &src);
    bool langShouldRunAutocorrect() const;
    void langSyncAutocorrectProcess(bool wantRun);
    bool langUse(std::string_view id, bool showOsd = false);
    bool langUseUi(std::string_view id);
    std::string langNext();
    bool langSetImeMode(std::string_view mode);
    std::string langMsg(std::string_view args);
    bool langCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    svc::NativeRows paletteLanguageRows();
    svc::NativeRows paletteAgentRows();  // glue/web_agent_glue.cpp
    void paletteAgentActivate(const std::string &item, const std::string &action);
    void paletteLanguageActivate(const std::string &action);
    plugins::LanguageConfig langCfg_;
    std::vector<plugins::ResolvedInputSource> langSources_;
    std::vector<plugins::ResolvedUiLanguage> langUis_;
    std::string langActiveId_ = "default";
    std::string langUiId_ = "default";
    std::string langImeMode_ = "stillwater";
    std::string langStamp_;

    // ---- protocols/capture_monitor.cpp ----
    void startCaptureMonitor();
    std::string appIdOfPid(uint32_t pid) const;
    void announceCapture(ms_handle monitor, Capture &c);
    bool captureTick(ms_handle t);
    void captureMonitorBound(ms_handle monitor, ms_handle client);
    void captureRequest(ms_handle obj, uint32_t opcode, const Args &a);
    void captureObjectGone(ms_handle obj);

    // ---- glue/cast_pick_glue.cpp: who may capture the screen, the share picker, grants ----
    // The capture list (host.captureClients): xdg-desktop-portal-wlr grant-only, plus the
    // tools in capture.conf (an executable path a line, captures anything).
    void castClientsPush();
    // CAST_PICK <json array of xdpw's dmenu labels>: from stillwater-cast-picker, which
    // xdg-desktop-portal-wlr runs for each ScreenCast request. The card shows; the pick is
    // granted to that portal process and the label goes back (EVENT:CAST_PICKED <label>).
    void castPickRequest(ms_handle conn, const std::string &labelsJson);
    void castPickAnswer(ms_handle conn, const std::string &action);
    void castConnClosed(ms_handle conn);
    bool shareTimer(ms_handle t);
    void castFrameSeen(uint32_t pid);   // a frame from a process holding grants: in use
    void castSessionEnded(uint32_t pid);  // its frames stopped: its used grants end
    void castRevoke(uint32_t pid);      // 0: every process's grants (Stop sharing)
    bool castSharing() const { return !castGrants_.empty(); }
    std::string captureAccessMsg(std::string_view args);  // msg plugin capture: what is allowed and granted
    struct CastTarget {
        std::string label;   // xdpw's line, sent back as is
        std::string target;  // connector name (output) or window identifier (window)
        uint32_t kind = 0;   // MS_CAPTURE_SRC_*
        uint64_t id = 0;     // output info id / window id
    };
    struct CastPick {
        uint32_t grantPid = 0;
        std::vector<CastTarget> targets;
        std::shared_ptr<ui::NoticeContent> content;
        uint64_t card = 0;
        ms_handle timer = 0;
    };
    struct CastGrant {
        uint32_t pid = 0, kind = 0;
        uint64_t id = 0;
        int64_t sinceMs = 0;
        bool used = false;
        std::string what;    // "Firefox", "Screen HDMI-A-1": for the privacy card
        std::string target;  // connector name / window identifier (for restore_data)
    };
    // GET_CAPTURE, SET_CAPTURE_APPS add|remove <path>, STOP_SHARING (Settings > Screen capture).
    // Adding a tool asks the person on a card first: no process adds itself.
    void captureCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    bool captureListed(ms_handle conn) const;  // may CAPTURE_WINDOW
    std::string captureStateJson() const;
    void captureConfirmAnswer(const std::string &action);
    struct CaptureConfirm {
        ms_handle conn = 0;
        std::string path;
        std::shared_ptr<ui::NoticeContent> content;
        uint64_t card = 0;
    };
    CaptureConfirm captureConfirm_;
    // A package's style (glue/package_style_glue.cpp): the card that asks, and the one in force kept as its package has it.
    void packageStyleAsk(ms_handle conn, const std::string &id);
    void packageStyleAnswer(const std::string &action);
    void packageStyleForBar(const std::string &bar);
    void packageStyleLook();
    void appIconsLook(bool remake = true);  // glue/app_icons_glue.cpp
    struct StyleAsk {
        ms_handle conn = 0;
        std::string id, package, text;
        std::shared_ptr<ui::NoticeContent> content;
        uint64_t card = 0, askedMs = 0;
    };
    StyleAsk styleAsk_;
    std::string iconsSeen_ = "-", iconsPackage_, iconsList_, iconsInForce_;
    int64_t styleSeen_ = 0;     // the packages as last looked at for it
    uint64_t styleGoneMs_ = 0;  // since when no package that is on has it
    std::map<ms_handle, CastPick> castPicks_;
    std::vector<std::shared_ptr<ui::NoticeContent>> castRetired_;
    std::vector<CastGrant> castGrants_;
    ms_handle castGrantTimer_ = 0;
    std::vector<std::string> captureApps_;  // capture.conf, as the person allowed it on our card
    bool captureAppsKnown_ = false;         // read (a session's first load), or carried over a reload
    std::string castPortalExe_;  // xdg-desktop-portal-wlr's path, canonical ("" if not installed)

    // ---- glue/remote_desktop_glue.cpp: apps that control the pointer and keyboard ----
    using RemoteKey = std::pair<ms_handle, uint32_t>;  // the backend's connection, its session id
    struct RemoteSession {
        std::string appId, name;
        uint32_t devices = 0;      // the portal's bits: 1 keyboard, 2 pointer
        uint32_t persistMode = 0;  // 0 none, 1 while running, 2 permanently
        bool allowed = false;      // else waiting / its card is up
        bool restored = false;     // approved via a restore token from SelectDevices
        bool restoreUsed = false;  // ScreenCast auto-pick already consumed for this session
        bool restoreFailed = false;
        uint32_t restoreDevices = 0;
        uint32_t restoreKind = 0;  // 0 none, 1 output, 2 window
        std::string restoreTarget;
        int64_t since = 0;         // allowed at (us, wall clock)
        uint64_t askedMs = 0;
        std::shared_ptr<ui::NoticeContent> content;
        uint64_t card = 0;
        ms_handle timer = 0;
    };
    bool remoteCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);  // REMOTE_*: true
    void remoteRestore(const RemoteKey &key, uint32_t devices, uint32_t persistMode, uint32_t sourceKind,
                       const std::string &appId, const std::string &target);
    bool remoteAutoPickCast(ms_handle conn, uint32_t portalPid, const std::vector<CastTarget> &targets);
    void remoteAsk(const RemoteKey &key, uint32_t devices, const std::string &appId, uint32_t persistMode);
    void remoteAnswer(const RemoteKey &key, const std::string &action);
    void remoteInputLine(const RemoteSession &s, std::istringstream &args);
    bool remoteStreamRect(uint32_t source, double sx, double sy, ms_rect &out) const;
    void remoteEnd(const RemoteKey &key, bool tell);
    void remoteEndAll(ms_handle conn = 0);  // 0: every session (Stop), and the backend is told
    bool remoteControlled() const;
    bool remoteAsking() const;
    bool remoteTimer(ms_handle t);
    bool overlayRemoteHeld(bool keyboard) const;  // a remote event the overlay must not act on
    std::string remoteMsg() const;                // msg plugin remote
    std::map<RemoteKey, RemoteSession> remotes_;

    // ---- glue/web_agent_glue.cpp: a language model that browses in a window of its own (parts/web_agent.*) ----
    bool webAgentCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);  // WEB_AGENT_*: true
    void webAgentAsk(ms_handle conn, const std::string &request);
    void webAgentAnswer(uint64_t serial, const std::string &action);
    void webAgentBegin(const std::string &action);  // the yes: "pictures" or text only
    void webAgentEnd(const std::string &why, bool closeBrowser);  // why "": it isn't told
    void webAgentDo(uint32_t n, const std::string &request);
    // What it says to the person and what they answer (glue/web_agent_talk.cpp).
    void webAgentTalk(uint32_t n, const std::string &request);
    void webAgentTalkTick();
    void webAgentTalkOpen(bool reveal = true);         // its card, with the keyboard
    void webAgentTalkClose(WebAgent &a, bool quiet);
    void webAgentTalkPill();
    void webAgentHeard(uint64_t serial, const std::string &what, const std::string &text);
    void webAgentDictated(const std::string &text);
    void webAgentPillPressed(bool cross);
    bool webAgentCardShown() const;
    bool webAgentRests() const;      // it said what came of its task: the window is the person's again, a reply starts it anew
    std::string webAgentTalkMsg(const std::string &arg);
    void webAgentRun(bool agreed);
    void webAgentRefuse(const std::string &why);
    std::string webAgentBarred();
    std::string webAgentHeld();    // why it waits: the person uses the window, or it lacks the keyboard
    uint64_t webAgentOwnWindow();  // the one window of an app of the person's own
    bool webAgentMay(const Window &w);
    void webAgentGather();
    bool webAgentOpen(const svc::AppEntry &app);
    // More than one window (glue/web_agent_windows.cpp).
    void webAgentMove(bool agreed);
    void webAgentList();
    void webAgentGo(AgentApp next, const std::string &step);
    void webAgentOpening(bool there);
    bool webAgentFallBack();
    bool webAgentGivable(const Window &w);
    void webAgentCard(ui::NoticeSpec spec);  // about an act
    void webAgentVeil();             // the sheet over its window that keeps the person's input out (glue/web_agent_glue.cpp)
    bool webAgentVeiled(uint64_t win) const;
    void webAgentVeilPressed();
    bool webAgentKey(uint32_t sym, uint32_t mods);
    struct {
        ms_handle node = 0;
        uint64_t win = 0;
        int w = 0, h = 0;
    } veil_;
    uint64_t webAgentOpened(const Window &w) const;
    void webAgentPill();             // what it is doing, on screen; off when there is none
    void agentPillShow(const std::string &step, bool paused, const std::string &button = "Stop", bool cross = false);  // glue/topbar_glue.cpp ("": away)
    std::string agentPillMsg() const;
    bool webAgentWindow();
    void webAgentTick();
    void webAgentRead();
    bool webAgentScrolled(webagent::Change &c, int dy);
    webagent::Change webAgentBoth(const webagent::Change &c);
    void webAgentSay(const webagent::Change &c, const webagent::Box &again);
    bool webAgentTimer(ms_handle t);
    void webAgentFound(const std::string &list);
    std::string webAgentLearn();
    bool webAgentCan(const Window &w);  // whether it may be given that window's app
    bool webAgentTab(const Window &w);  // a browser window the person has open, whose page it may be given
    void webAgentPageOnly();            // that window shows the page alone while the agent is in it, and no longer
    bool webAgentBare() const;          // it does by now
    uint64_t webAgentFrontTab(const std::string &app);  // the browser window used last (of `app`, if any)
    void webAgentStart(const std::string &app, const std::string &task, const std::string &how, uint64_t win = 0);
    bool webAgentProcessExit(ms_handle process);
    bool webAgentLive() const;
    ms_handle webAgentConn() const;
    int64_t webAgentSince() const;
    std::string webAgentTask() const;
    std::string webAgentMsg(std::string_view arg);  // msg plugin webagent
    std::shared_ptr<WebAgent> webAgent_;
    std::shared_ptr<ui::AgentCard> talkRetired_;  // the last card: it may be in its own callback as it goes
    std::string talkStep_;
    uint64_t webAgentSerial_ = 0;
    ms_handle webAgentMine_ = 0;  // the agent the palette started: what the person asked for there is its permission
    uint64_t webAgentMineWin_ = 0;               // the browser window it was asked for on, 0: none
    uint64_t pageOnly_ = 0, pageOnlyMs_ = 0;     // the window told to show its page alone, and when
    std::string webAgentMineApp_, webAgentMineTask_;
    std::vector<ms_rect> webAgentDamage_;

    // ---- display ----
    void startAdaptiveBrightness();
    void updateLuminanceWatch();

    // ---- policy/windows.cpp ----
    bool shellAppWindow(const Window &w) const;
    void applyWindowLook(const Window &w);
    void applyWindowLooks();
    void applyEdgeCover(const Window &w);

    // ---- policy/display_frame.cpp ----
    bool screenCovered() const;
    void displayFrame();
    void displayFrameUnload();

    // ---- policy/layers.cpp ----
    void applyLayerRules(const LayerSurface &l);
    void setHitbox(const std::string &ns, bool enabled);

    // ---- util/config.cpp ----
    void loadSettings();
    void saveDockWidth() const;
    void saveIslandIcon() const;
    void saveSideIcon() const;
    void saveShellLayout() const;
    bool setBarStyleHeight(int px);
    // A plugin style asked for before its package is running (the installer's "Use this bar"):
    // taken when the style joins the registry, within 30 s (barStylesFromPlugins).
    std::string pendingBarStyle_;
    std::chrono::steady_clock::time_point pendingBarStyleUntil_{};
    void saveInput() const;
    void pushInput() const;

    // ---- roles/user_switch.cpp ----
    static bool helperCall(std::string request, std::vector<std::string> &lines, std::vector<int> *fds, int timeoutMs);
    uint32_t primaryUid() const;
    uint32_t ownerUid() const;
    void refreshUsers();
    std::string userName(uint32_t uid) const;
    std::string userDisplay(uint32_t uid) const;
    bool onScreen(ms_handle conn) const;
    void requestSwitch(const std::string &name);
    void requestLogout(const std::string &name);
    void startSwitchLock(const std::string &name, uint32_t uid, bool prompt);
    void switchReady(ms_handle conn, uint32_t uid, const std::string &token = {});
    // "<verb> <name> <token>": what myshell-userswitchd asks for to act as a signed-in account.
    std::string helperRequest(const char *verb, uint32_t uid) const;
    void switchSocketsReady(bool ok);
    void switchGo();
    void completeSwitch(uint32_t uid);
    void userLayerMapped(const LayerSurface &l);
    bool userSwitchTimer(ms_handle t);
    bool userSwitchProcessExit(ms_handle process);
    void helperAsync(HelperJob::Kind kind, uint32_t uid, const std::string &name);
    void helperPollTick();
    void updateAudioFocus();
    uint32_t objectUid(ms_handle obj) const;
    void recordSetting(uint32_t uid, uint32_t opcode, const Args &a);
    void replaySettings(uint32_t uid);
    static bool settingIsRule(uint32_t opcode);
    static bool settingIsRuleReset(uint32_t opcode);
    static bool settingKept(uint32_t opcode);
    void saveUsers(std::ostream &o) const;
    bool loadUsers(const std::string &kind, std::istream &f);
    std::string lockCommand() const;
    bool haveLock() const;
    // Phase 7 (docs/updates.md): the session runs as the compositor's own account
    // (MYSHELL_GREETER, data/myshell-core-session). Its only UI is the lock as the greeter:
    // no bar or desktop of its own, and the lock is kept up whenever nobody is on screen.
    bool greeterMode() const;
    void greeterEnsure();
    int64_t greeterSpawnMs_ = 0;
    bool lockPinSet(uint32_t uid);  // asks myshell-userswitchd, which keeps the PINs
    // Settings > Lock screen's sign-in rows (phase 7): GDM's autologin into the compositor's
    // account (through the switch helper; administrators only) and back to GDM's own screen.
    void signInCommand(ms_handle conn, const std::string &cmd, const std::string &rest);
    void lockPinCommand(ms_handle conn, const std::string &cmd, const std::string &rest);
    bool lockPinTimer(ms_handle t);
    void loadShellLayout();
    uint32_t layoutUid() const;

    void restore(std::string_view stash);

    // Protocol globals and objects, by interface.
    ms_handle wmSocket_ = 0;
    ms_handle tabsSocket_ = 0;
    std::set<ms_handle> browserTabsConns_;
    std::shared_ptr<svc::BrowserTabs> browserTabs_;
    ms_handle layerShadowGlobal_ = 0;
    ms_handle settingsGlobal_ = 0;
    ms_handle bgEffectGlobal_ = 0;
    ms_handle heroGlobal_ = 0;
    std::map<ms_handle, std::string> objects_;  // protocol object -> interface
    std::map<ms_handle, uint32_t> objectVersion_;
    ms_handle appMenuGlobal_ = 0, autocorrectGlobal_ = 0;
    std::map<ms_handle, AppMenu> appMenus_;
    std::string sentAppMenu_;
    std::map<ms_handle, uint32_t> choices_;  // autocorrect object -> choices on screen
    std::map<ms_handle, bool> undoArmed_;    // autocorrect object -> Backspace undoes (v3)
    std::set<ms_handle> autocorrectObjs_;    // all live zmyshell_autocorrect_v1 objects (v5 commit_text)
    bool heldAlt_ = false;                   // the Alt press held back for a pick
    ms_handle captureGlobal_ = 0, captureTimer_ = 0;
    std::map<ms_handle, ms_handle> monitors_;  // capture monitor -> its client
    std::map<std::pair<uint32_t, ms_handle>, Capture> captures_;  // by (pid, client)
    std::map<ms_handle, std::pair<uint32_t, ms_handle>> sessionCapture_;
    std::set<std::string> blankExes_;
    std::unique_ptr<AdaptiveBrightness> ab_;
    // ---- glue/brightness_glue.cpp: every monitor's brightness (backlight, DDC/CI) ----
    std::unique_ptr<MonitorBrightness> brightness_;
    ms_handle brightnessWatch_ = 0, panelTimer_ = 0, kbdTimer_ = 0;
    int panelTarget_ = -1, panelWritten_ = -1;  // the panel's level asked for, and last spawned
    uint64_t panelTargetAt_ = 0;
    int kbdTarget_ = -1, kbdWritten_ = -1, kbdLastOn_ = 100;
    uint64_t kbdTargetAt_ = 0;
    std::string kbdDevId_;
    void brightnessStart();
    void brightnessStop();
    void brightnessOutputs();
    bool brightnessFdReady(ms_handle watch);
    bool brightnessTimer(ms_handle t);
    std::string brightnessJson() const;
    bool setMonitorBrightness(const std::string &name, int pct);
    std::string keyBrightnessMonitor() const;
    int controlBrightness(std::string &name) const;
    void setControlBrightness(int pct);
    int controlKbdBacklight(std::string &name) const;
    void setControlKbdBacklight(int pct);
    std::string brightnessMsg(std::string_view arg);
    bool panelConnector(const std::string &name) const;
    int panelPercent() const;
    bool setPanelPercent(int pct);
    std::unique_ptr<svc::ColorScheme> scheme_;  // light/dark: the owner (services/color_scheme.hpp)
    void initColorScheme();
    void setDark(bool dark);                    // flips it and tells everyone
    std::set<ms_handle> lumWatchers_;  // WATCH_LUMINANCE connections
    std::string lastGridRows_;

    std::map<ms_handle, Client> clients_;
    ms_handle mediaKeyOwner_ = 0;  // CLAIM_MEDIA_KEYS
    std::map<ms_handle, uint32_t> screensaverInhibit_;  // settings objects inhibiting → their account
    bool idleInhibited_ = false;                        // what the core was last told
    std::chrono::steady_clock::time_point lastPowerPress_{};  // policy/keys.cpp debounce + pass-through window
    bool hasPowerPress_ = false;
    std::thread powerInhibitThread_;
    std::mutex powerInhibitMu_;
    std::condition_variable powerInhibitCv_;
    bool powerInhibitStop_ = false;
    bool powerInhibitWindow_ = false;
    uint64_t powerInhibitSeq_ = 0;
    std::chrono::steady_clock::time_point powerInhibitReleaseAt_{};
    std::chrono::steady_clock::time_point powerInhibitReacquireAt_{};
    ms_handle lockHoldTimer_ = 0;  // the lock key held (policy/keys.cpp)
    ms_handle kbdFnSyncTimer_ = 0;
    bool kbdFnUp_ = true;
    std::string kbdFnExtId_;
    std::thread kbdHwThread_;
    std::mutex kbdHwMu_;
    int kbdHwWakePipe_[2] = {-1, -1};
    std::atomic<bool> kbdHwStop_{false};
    std::atomic<uint64_t> kbdHwSeq_{0};
    uint64_t kbdHwHandledSeq_ = 0;
    std::string kbdHwId_;
    int kbdHwPct_ = 0;
    bool kbdHwUp_ = true;
    int kbdHwFd_ = -1;         // its thread has seen a change
    ms_handle kbdHwWatch_ = 0;
    std::map<std::string, Component> components_;
    ms_handle lockProcess_ = 0;
    // The real lock's connection (the one lockProcess_ made, checked by its peer pid at HELLO):
    // the only one besides a switch-lock whose SWITCH_READY counts (tools/lock's account tiles).
    ms_handle greeterLockConn_ = 0;
    std::map<ms_handle, bool> lockApps_;         // the locks told of the open apps; true: by name
    std::map<ms_handle, std::string> lockAppsLast_;
    std::string lockMediaBus_, lockMediaLast_;   // the player the lock was told of; the line it got
    std::string lockArtUrl_, lockArtFile_;       // its cover, and the small PNG of it the lock reads
    unsigned lockArtSeq_ = 0;
    ms_handle lockPower_ = 0, lockPowerConn_ = 0;  // the lock's systemctl, and who asked
    std::set<ms_handle> lockWaiters_;  // LOCK askers waiting for "LOCKED"
    // Where a launch's windows go (roles/launches.cpp): here | new (| offscreen: new, not followed).
    enum class Placement { Auto, Here, New };
    static Placement placementOf(const std::string &where);  // here | new | offscreen | else auto
    // A launch waiting for its windows, found by the window's pid -> its systemd scope, else by
    // its app id. The bare LAUNCH_PLACEMENT (no launch named) is one with neither: the next window's.
    struct PendingLaunch {
        std::string scope;                 // app-myshell-*.scope ("" without a user manager)
        std::vector<std::string> appIds;   // lowercased ids its windows may carry
        Placement placement = Placement::Auto;
        bool quiet = false;
        std::chrono::steady_clock::time_point until;  // dropped after
        uint64_t firstWindow = 0;          // its first window, once placed: later ones join it
        std::string token;                 // its xdg-activation token (XDG_ACTIVATION_TOKEN)
    };
    std::vector<PendingLaunch> pendingLaunches_;
    // X11 windows (all xwayland-satellite's, one client): the real X client's pid, put into the
    // world mirror at each window event (glue/x11_glue.cpp), so every w.pid reader gets it.
    void xPidFix(uint32_t what, const Window &w);
    std::unique_ptr<X11Clients> x11_;
    std::map<uint64_t, uint32_t> xPids_;   // window -> its X client's pid
    // ---- roles/x11_places.cpp: where X11 windows are, and where their apps want them ----
    struct XTop {
        uint32_t xid = 0;
        bool told = false;                 // the core, that it knows its place (x, y)
        int x = 0, y = 0;
        bool sizeInit = false;             // lastW/lastH recorded
        int lastW = 0, lastH = 0;          // last X geometry size seen (X px)
        std::chrono::steady_clock::time_point resizeHold{};  // ignore X size echoes right after our own resize
        std::chrono::steady_clock::time_point since{};
        int puts = 0;
    };
    struct XAsk {
        bool placed = false;
        int x = 0, y = 0, w = 0, h = 0;    // logical px in what is left of the main monitor
        bool bar = false;                  // it had a title bar of ours as it was put there
        ms_rect put{};                     // there, on a floating workspace (freeRects_)
    };
    X11Clients &xServer();
    double xScale() const;
    std::pair<int, int> xHome(uint32_t output) const;
    std::pair<int, int> xCorner(uint32_t output) const;
    uint64_t xMark(uint64_t id) const;
    void xKnow(uint32_t what, const Window &w);
    std::optional<ms_rect> xAskOf(uint64_t id, bool place) const;
    void xFloatAt(const Window &w);
    void xBarCame(const Window &w);
    std::optional<ms_rect> xSpot(const Window &w);
    void xPlaces();
    bool xFdReady(ms_handle watch);
    bool xFloats(const Window &w) const;
    uint32_t xWorkspace(const Window &w, uint32_t target, bool &inserted);
    std::string xMsg() const;
    std::map<uint64_t, XTop> xTops_;       // window -> its X window
    std::map<uint64_t, int> xTopTries_;
    std::map<uint64_t, XAsk> xAsks_;       // what it asked for as it opened
    ms_handle xWatch_ = 0;
    int xWatchFd_ = -1;
    std::map<uint64_t, uint32_t> behind_;  // window -> the program behind the go-between
    std::string keptCommand(const std::string &desktopId, const std::string &exec) const;  // glue/shell_actions.cpp
    std::map<uint64_t, int> xTries_;       // window -> lookups that found nothing
    std::string xPidNote(uint64_t window) const;
    PendingLaunch *anonymousLaunch();      // the bare LAUNCH_PLACEMENT's, if live
    void addLaunch(const std::string &scope, std::vector<std::string> appIds, const std::string &placement, const std::string &token = "");
    // A new window's launch: its placement and whether the view stays; `with` = a window of the
    // same launch it should join (0 if none).
    struct LaunchMatch {
        Placement placement = Placement::Auto;
        bool quiet = false;
        uint64_t with = 0;
    };
    LaunchMatch takeLaunch(const Window &w);
    std::string launchesStatus();          // msg plugin launches
    // Dialogs and their app (roles/dialogs.cpp): each floating window's owner, the window it
    // belongs to: its xdg parent, else a window of its own process, of the process that started
    // it (in the same launch), or of its launch with the same app id. It opens on the owner's
    // workspace before it is shown, and a dialog of its parent or process follows it there.
    enum class OwnerBy : uint8_t { None, Parent, Process, Ancestor, Scope, Launch };
    struct Dialog {
        uint64_t owner = 0;
        uint64_t parent = 0;               // the xdg parent it was resolved with
        OwnerBy by = OwnerBy::None;
        int tries = 0;                     // lookups that found no owner (the X11 pid may come later)
        uint64_t hideAsked = 0;            // the owner whose hiding from captures it took over
    };
    std::map<uint64_t, Dialog> dialogs_;
    std::set<uint64_t> windowsDown_;       // minimized windows, as last seen (their dialogs follow)
    std::set<uint64_t> dialogsDownWith_;   // dialogs minimized along with their owner
    bool ridesOwner(uint64_t id) const;    // a dialog held to its window (parent, process): not listed on its own
    const Window &rideRoot(const Window &w) const;  // the listed window it rides (itself if none): its tile, its icon
    void dialogsMinimize(const Window &w);
    // Back from the tray with its dialogs: the one used last gets the focus once they're all up.
    std::set<uint64_t> dialogsBack_;
    std::map<uint64_t, uint64_t> familyFocus_;  // a minimized window -> its family's one used last
    ms_handle dialogFocus_ = 0;
    bool dialogFocusTimer(ms_handle t);
    uint64_t findDialogOwner(const Window &w, OwnerBy &by);
    uint64_t dialogOwner(uint64_t id) const;
    bool captureHideWindow(uint64_t id, bool on);  // out of screen captures, with its dialogs (glue/cast_pick_glue.cpp)
    void dialogNote(uint32_t what, const Window &w);
    void placeDialog(uint32_t what, const Window &w, uint32_t wasTiled);
    bool pidUsable(uint32_t pid) const;    // a process of its own: not 0, not the X server's
    bool processOneApp(uint32_t pid, uint64_t except = 0) const;
    bool appFocused(const Window &owner, const Window &dialog) const;
    static const char *ownerByName(OwnerBy by);
    float cameraPos_ = 0.f;     // where the camera is (onCamera)
    float sentScroll_[2] = {-1.f, -1.f};  // the last SCROLL_STATE sent: offset, total
    mutable std::vector<uint64_t> wsUids_;  // per workspace (workspaceUid)
    mutable uint32_t wsUidsSeenCount_ = 0;  // world.workspaces.count they were last matched to
    mutable std::deque<std::pair<uint32_t, std::chrono::steady_clock::time_point>> wsSpliced_;  // the counts after our own changes, not told back yet
    mutable uint64_t nextWsUid_ = 1;
    float cameraZoom_ = 1.f;    // and its zoom (below 1: the overview)
    float scrollTarget_ = -1.f; // SCROLL in progress: where it's headed
    // A 3-finger swipe in progress (roles/swipe.cpp).
    struct Swipe {
        bool active = false, locked = false, along = false, overview = false, launcher = false, scrolled = false;
        bool pluginLauncher = false;  // the bar's plugin draws the launcher: it opens or closes, no following
        bool fullscreen = false, exited = false;  // began over a fullscreen window; it's been let out
        double acc[2] = {0, 0};
        float start = 0.f;            // overview: where it began (0 shut, 1 open)
        double travel = 0, heading = 0;
        double towardX = 0, towardY = 0;  // toward the overview, for each px of the fingers' way
        int startWs = -1;
        int dirLock = 0;              // 0 = unlocked, +1 = locked forward, -1 = locked backward
    } swipe_;
    bool gestureActive_ = false;
    bool gestureSliding() const;
    ms_handle scrollSnapTimer_ = 0;
    // policy/usage.cpp
    void usageStart();
    void usageUnload();
    void usageSettle(uint64_t gone = 0);
    void usageActivity();
    void usageFlush();
    bool usageTimer(ms_handle t);
    std::unique_ptr<UsageTracker> usage_;
    ms_handle usageTimer_ = 0;
    // policy/kbd_idle.cpp
    int kbdIdleMs() const;
    void kbdIdleArm(int ms);
    void kbdRollUp();
    void kbdActivity();
    void kbdIdleChanged(bool mediaFocusWas);
    // Media focus: the shell's SET_MEDIA_FOCUS, or our own look (a fullscreen window of a playing MPRIS player).
    bool mediaFocusNow() const { return settings_.mediaFocus != 0 || mprisFocus_; }
    // Without a shell's SET_MEDIA_FOCUS: a playing MPRIS player whose window is fullscreen on the
    // active workspace (the shell's MediaFocusManager, policy/kbd_idle.cpp).
    void mediaFocusSync();
    bool mprisFocus_ = false;
    bool kbdIdleTimer(ms_handle t);
    ms_handle kbdIdleTimer_ = 0;
    bool kbdRolledDown_ = false;
    bool kbdMediaRolledDown_ = false;
    ms_handle mediaFocusConn_ = 0;  // the connection that engaged media focus
    std::chrono::steady_clock::time_point kbdLastInput_ = std::chrono::steady_clock::now();
    float scrollZoom_ = 1.f;    // the zoom a scroll runs at (the overview's, if open)
    bool cameraMoving_ = false;
    // Restored out of the bar while the camera was still on its way to the window's workspace: the
    // window stays where it landed on the screen until the camera is there (roles/window_motion.cpp
    // motionLand, restoreHeldCamera), not jumped by what the camera has left to travel.
    std::set<uint64_t> restoreHeld_;
    void restoreHeldCamera();
    // ---- roles/fixed_workspaces.cpp: the numbered workspaces (Super+1..0) ----
    static constexpr uint32_t kFixedCount = 10;
    uint32_t wsCount() const;                 // the core's count as of now (the world's catches up next loop)
    uint32_t firstFixed() const;              // index of the first fixed workspace shown (= wsCount() if none)
    uint32_t fixedOf(uint32_t ws) const;      // its fixed number, 0: dynamic
    uint32_t fixedIndex(uint32_t n) const;    // fixed n's index, kNoWorkspace while hidden
    uint32_t ensureFixed(uint32_t n);         // shown (inserted empty in its place if hidden): its index
    void showFixed(uint32_t n);               // Super+N
    bool moveToFixed(uint64_t id, uint32_t n);  // Super+Shift+N
    bool fixedKey(uint32_t sym, uint32_t mods);
    bool fixedKeepEmpty(uint32_t ws);         // cleanup: an empty fixed one that stays (being visited)
    void fixedRemoved(uint32_t ws);
    std::string fixedStatus() const;
    std::vector<uint32_t> fixedShown_;        // the fixed numbers shown, ascending: after the dynamic ones
    // ---- roles/solo_workspaces.cpp: maximized and full-screen windows, one each, before the game workspace ----
    static bool covers(const Window &w) { return w.maximized() || w.fullscreen(); }
    uint32_t firstSolo() const;
    bool isSolo(uint32_t ws) const;
    uint32_t insertSolo();                    // a new one, the last of them: its index, kNoWorkspace: no more
    uint32_t insertFor(const Window &w);      // a workspace of its own: one of these, else at the dynamic ones' end
    bool soloChanged(const Window &w);
    bool soloMoveIn(const Window &w, bool follow, bool out = false);
    void soloMoveOut(const Window &w);
    uint32_t soloBack(uint64_t id);
    void soloOrigin(uint64_t id, uint32_t ws, uint32_t fixed);
    void soloSend(const Window &w, uint32_t to);
    void soloSettle(uint32_t what, const Window &w);
    // One on its way there or back, with the camera: on the screen itself, over the other windows.
    struct SoloFlight {
        ms_handle timer = 0;    // landed by then, whatever the springs say
        bool settled = false;   // its box is there; the camera may not be
        bool there = false;     // the core has said its workspace is the active one
    };
    std::map<uint64_t, SoloFlight> soloFlights_;
    bool soloMayFly(const Window &w) const;
    void soloFly(const Window &w);
    bool soloFollow(uint64_t id, const ms_rect &box);
    void soloLand(uint64_t id);
    void soloLandAll();
    void soloFlightsView();
    bool soloFlightSettled(ms_handle item);
    bool soloFlightTimer(ms_handle t);
    std::vector<uint64_t> familyOf(uint32_t ws, uint64_t but) const;
    RestorePoint leaveTiles(uint32_t ws, uint64_t id);
    void rejoin(uint64_t id, const RestorePoint &p, uint32_t at);
    bool sameWithout(const TileTree &t, Lanes before, uint64_t id) const;
    uint32_t soloShown_ = 0;                  // how many
    struct SoloMove { uint32_t was; uint64_t uid; std::chrono::steady_clock::time_point until; };
    std::map<uint64_t, SoloMove> soloMoves_;  // sent, and the core hasn't said so yet
    uint32_t fixedHeld_ = 0;                  // summoned empty, kept until visited and left
    bool fixedHeldSeen_ = false;              // the camera has been on it
    std::vector<stillwater::util::WorkspaceAssignment> workspaceAssignments_;
    std::set<uint64_t> wsAssignedChecked_;
    void loadWorkspaceAssignments();
    bool saveWorkspaceAssignments();
    const stillwater::util::WorkspaceAssignment *matchWorkspaceAssignment(const Window &w) const;
    bool hasOtherAssignedMatch(const stillwater::util::WorkspaceAssignment &rule, uint64_t selfId) const;
    // Reserved numbered workspaces (util::reservedBit): closed to new windows no rule assigns there.
    uint32_t workspaceReserved_ = 0;
    bool saveWorkspaceReserved();
    // `ws` is a shown numbered workspace that is reserved, and `assigned` (a rule's number, 0 none) isn't it.
    bool reservedAgainst(uint32_t ws, uint32_t assigned) const;
    // ---- roles/output_workspaces.cpp: numbered workspaces that live on an extra monitor ----
    stillwater::util::MonitorWorkspaces monitorWorkspaces_;  // connector -> number
    const OutputInfo *fixedMonitor(uint32_t n) const;  // the extra monitor (there now) that number n is, else null
    uint32_t outputFixed(uint32_t id) const;           // extra output id's number, 0: none
    bool setMonitorNumber(const std::string &name, uint32_t n);  // 0: none
    uint32_t extraOutputOf(const Window &w) const;          // the extra output it is on (tiled or floating), 0: the strip
    uint32_t stripWorkspaceOf(const Window &w, bool current) const;  // its workspace on the strip, kNoWorkspace if not there
    uint32_t lastUsedStripWorkspace() const;              // the workspace of the last used window on the strip, 0 (home) if none
    uint64_t lastUsedOn(uint32_t output, uint32_t ws, uint64_t but = 0) const;  // the window used last on that output (0: on strip workspace ws), not `but`
    void focusOutput(uint32_t id, uint64_t but = 0);                     // the keyboard there: its last used window, else none
    void focusStrip(uint32_t ws);                      // ...on the strip's workspace
    void showOutput(const OutputInfo &o);              // Super+N, N on that monitor
    void enterStrip(uint32_t ws);                      // Super+N/` on the strip: the focus and the pointer come along
    void pointerToMain();                              // from an extra monitor to the main one's centre
    bool moveToNumberedOutput(uint64_t id, const OutputInfo &o);  // Super+Shift+N there
    void floatFullOnOutput(const Window &w, const OutputInfo &o);  // a floating window there: full screen, or back out of it
    bool placeOnOutput(uint64_t id, const OutputInfo &o);  // tiled there if there is room, floating at its centre
    uint32_t currentOutput() const;                    // the monitor in use: the keyboard's, else the pointer's; 0: the main one
    const OutputInfo *outputBeside(uint32_t from, int dx, int dy) const;  // the next monitor that way, null: none
    bool monitorKey(uint32_t sym, uint32_t mods);      // Ctrl+Alt+Super(+Shift)+arrows
    void focusMonitor(int dx, int dy);
    bool moveToMonitor(int dx, int dy);                // the focused window, the focus with it
    void outputToWorkspace(uint64_t id, uint32_t at);  // off its extra monitor onto strip workspace `at`
    const OutputInfo *outputForNew(const LaunchMatch &launch, uint32_t assigned, uint32_t blocked) const;  // a new window's, null: the strip
    void settleNumbered();                             // strip windows on a number that lives on a monitor: there
    void outQuietMapped(uint32_t what, const Window &w);
    void stripSwitched(uint32_t active);
    bool stripSwitchTimer(ms_handle t);
    std::string monitorNumbersStatus() const;
    std::set<uint64_t> outQuiet_;        // opened there unasked for (an offscreen launch): the focus goes back
    uint64_t stripUid_ = 0;              // the strip's workspace last seen active
    bool stripMovedItself_ = false;      // ...left because it emptied, nobody went anywhere
    ms_handle stripSwitchTimer_ = 0;
    uint32_t assignedFixedOf(const Window &w);  // the number its rule sends it to (0: none, or first-only spent)
    ms_handle cleanupTimer_ = 0;
    // New windows the view goes to once their grace is over (placeNewWindow): timer -> window.
    std::map<ms_handle, uint64_t> followNew_;
    ms_handle pingTimer_ = 0, supervisorStartTimer_ = 0;
    int64_t lastPingTick_ = 0;
    uint64_t pingSeq_ = 0;
    bool superTap_ = false;        // Super down, nothing else pressed since
    // policy/switcher.cpp: windows most recently focused first (stashed),
    // and the Alt+Tab walk while Alt is held.
    std::vector<uint64_t> focusOrder_;
    struct Switcher {
        bool active = false;
        std::vector<uint64_t> list;
        int index = 0;
        uint64_t origin = 0;  // focused when it opened, for Escape
    } switcher_;
    // What the shell was last told (ipc/events.cpp).
    int sentOverview_ = -1;
    int64_t sentActive_ = -1, sentCount_ = -1;
    ms_handle overviewSettleTimer_ = 0;
    std::set<uint64_t> minimized_;
    std::map<ms_handle, uint64_t> landTimers_;  // timer -> window
    Settings settings_;
    std::set<std::string> hitboxOff_;            // SET_LAYER_HITBOX ns 0
    std::map<std::string, LayerGlass> glass_;    // layer-shadow, by namespace
    Heights heights_;
    // ---- ui/shell_actions.cpp: what the Skia UI asks for, done here (else told to the shell) ----
    void shellOpen(const std::string &what, const std::string &arg);      // EVENT:SHELL_OPEN's verbs: the one door
    bool shellOpenHere(const std::string &what, const std::string &arg);  // false: the shell's to do
    bool runQuickAction(const std::string &action, bool held, const std::string &key);
    std::vector<std::string> barQuickActions() const;       // TopBar/quickPins, as stored
    // The quick actions as shown (the bar's quick row, its "quick:<n>" keys, the control centre's
    // pins): stored ids with an icon now; the scratchpad's old id read as its plugin's shortcut, and
    // a plugin's shortcut (ext:<pkg>/<widget>) only while that plugin is enabled.
    std::vector<std::string> shownBarActions() const;
    std::vector<std::string> shownBarActions(const std::vector<std::string> &stored) const;
    std::string quickIcon(const std::string &id) const;     // "" if no such action (or its plugin is off)
    std::string storedPin(const std::string &id) const;     // the id to toggle in TopBar/quickPins
    bool extShortcutRun(const std::string &id, const std::string &barKey);  // a plugin's shortcut, opened from that bar key
    std::string pinDesktopId(const std::string &appId) const;  // a bar pin key -> the dock pin's desktop id
    // Focuses the app's open window (most recently focused first) when it has one, else starts
    // it; newInstance (a "New window" command) always starts another.
    void launchApp(const std::string &desktopId, const std::string &placement, bool newInstance = false, const std::string &more = "");
    uint64_t openWindowOf(const svc::AppEntry &app) const;  // 0 if none
    void launchAppAction(const std::string &desktopId, const std::string &actionId);
    void showAppDetails(const std::string &desktopId);
    void openSettingsApp(const std::string &page);         // stillwater-settings ("" brings an open one up; accepts PAGE[#SECTION])
    void openSettingsApp(const std::string &page, const std::string &section);
    void setLaunchPlacement(const std::string &where);     // LAUNCH_PLACEMENT here|new|offscreen|auto
    void launcherSettingsChanged();                         // pins/counts written: the bar follows
    bool launcherTimer(ms_handle t);
    ms_handle appsSettle_ = 0;                              // a resync once the app list rescanned
    bool shellPresent() const;                              // a shell (HELLO shell) of the account on screen is connected
    // ---- ui/topbar_glue.cpp: the compact top bar drawn with Skia ----
    void skiaBarStart();
    void skiaBarStop();
    void skiaBarMake();  // glue/bar_part_glue.cpp: the bar without the rest
    void skiaBarRemake(bool broken = false);
    void skiaBarLook();
    void skiaBarTick();
    bool skiaBarMayDraw() const;
    void skiaBarSync();
    void skiaOpenStartBySwipe();  // the three-finger swipe opens the Skia launcher
    void skiaToggleStart();       // Super+Tab / app_grid toggles the Skia launcher
    // The shell's settings timers as it pushed them (SHELL_TIMERS), parsed into the popout's config on each sync.
    std::string timersRaw_, catalogRaw_;  // SHELL_TIMERS, from a shell that still pushes it (unused)
    // ---- ipc/timers.cpp: the settings timers, myshell-settingsd's (services/settingsd_client.hpp) ----
    std::unique_ptr<settingsd::SettingsdClient> timers_;
    ms_handle timersTimer_ = 0, timersWatch_ = 0;  // the reconnect; the connection's fd
    int timersFd_ = -1;
    void timersInit();
    void timersService();        // read, follow the fd, retry
    bool timersFdReady(ms_handle watch);
    void timersChanged();        // the palette's entries, the popouts
    void timersFeedPalette();
    bool timersTimer(ms_handle t);
    std::string timersAct(const std::string &verb, const std::string &args);  // DO timers <verb> <args>
    std::string timersMsg(std::string_view args);                             // msg plugin timers
    void skiaBarPointer(double x, double y);
    void skiaMenuEdge(bool in);      // the pointer reached or left the top-left corner (the menu pill's reveal)
    void skiaMenuStart();
    void skiaMenuStop();
    void skiaMenuSync(const ui::Theme &theme, float barTop);
    void menuBusTarget();            // the focused window's menu address to the dbusmenu reader
    void menuBusReady();             // its fd fired
    void paletteAtspiRead();          // the focused window's controls, as the palette opens
    std::vector<svc::NativeEntry> atspiRows(const std::vector<svc::AtspiItem> &items, const std::set<std::string> &inMenus,
                                            const std::string &app, svc::NativeRows &r);
    const svc::AtspiItem *atspiItem(std::string_view key) const;  // listed, or in an open menu
    void paletteAtspiEntered(const std::string &action);  // into a row that opens the app's menu
    void paletteAtspiSettle();        // backed out of it with nothing picked: the app's menu closes
    void atspiBusReady();            // the AT-SPI2 reader's fd fired
    // glue/app_menu_glue.cpp: the focused app's menu, made from all of that
    std::string appMenuName() const;
    void appMenuStoreEnsure();
    bool appMenuBuild();
    std::string appMenuRun(int id, bool allowConfirm = false);
    std::string appMenuShellAction(std::string_view action);
    std::string appMenuScrollAction(std::string_view action);
    std::string appMenuSendKeys(std::string_view keys);
    std::string appMenuScanStart(bool deep = false);
    void appMenuKeepShortcuts(const std::string &appId, const std::vector<svc::AppMenuShortcutItem> &found, const char *by);
    std::string appMenuGenerateStart();
    void appMenuMacroUpdated();
    bool appMenuMacroTimer(ms_handle t);
    bool appMenuKeysTimer(ms_handle t);
    bool appMenuScanTimer(ms_handle t);
    bool appMenuGenTimer(ms_handle t);
    bool appMenuOpen(int id);
    void appMenuClose();
    void appMenuPill(const ui::MenuAction &a);
    std::string appMenuMsg(std::string_view args);  // msg plugin appmenu
    // Internal app context-aware helper menus (myshell-wm.sock APP_MENU_STATE / APP_MENU_CLEAR)
    struct InternalAppMenu {
        ms_handle conn = 0;
        uint32_t pid = 0;
        svc::InternalMenuState state;
        svc::MenuTree tree;
        std::vector<std::string> actionIds;
    };
    const InternalAppMenu *internalMenuForFocused() const;
    bool internalMenuCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    void internalMenuClientGone(ms_handle conn);
    bool internalMenuSendAction(int id);
    bool internalMenuSendFilter(std::string_view query);

    // ---- roles/account_agent.cpp: another account's agent and its file mirror (docs/second-account.md) ----
    struct AgentAccount {
        ms_handle conn = 0;
        uint32_t uid = 0;
        std::string home;    // the mirror: $XDG_RUNTIME_DIR/myshell-accounts/<uid>/home
        bool ready = false;  // FILES_READY seen
        bool noteReady = false;  // its notification daemon owns the name (NOTE_READY)
        std::string realHome;    // its $HOME (AGENT_HOME): mirror paths in its commands become these
        int inotify = -1;
        ms_handle watch = 0;
        std::map<int, std::string> dirs;           // inotify wd -> relative folder
        std::map<std::string, std::string> known;  // relpath -> the content both sides have (no echo)
        // Its wallpaper (anywhere in its home, so not mirrored): fetched once per path (WALL lines).
        std::string wallSrc, wallLocal;
        bool wallBusy = false, wallReady = false;
        // Its desktop and shelf as it scanned them (DESKTOP), icons mapped into its view folder
        // (BLOB: files of its home the UI shows, at myshell-accounts/<uid>/view).
        std::shared_ptr<svc::DesktopSnapshot> desk;
        // A polkit request in its session (POLKIT): its agent is that session's authentication
        // agent, the prompt is drawn here while it is on screen.
        std::shared_ptr<svc::PolkitView> polkit;
        std::set<std::string> thumbAsked;  // freedesktop thumbnail names asked of it (THUMB)
    };
    void agentThumbsWanted(AgentAccount &a);  // its desktop's and shelf's thumbnails, asked (ui/desktop_glue.cpp)
    void agentThumbArrived(const std::string &md5, const std::string &flavor, const std::string &png);
    uint32_t polkitRemote_ = 0;  // the account whose request the prompt shows (0: the session's own)
    void polkitShowAgent();      // the account on screen's request, if any, in the prompt (ui/polkit_glue.cpp)
    bool uiViaAgent() const;   // the account on screen is read through its agent (its mirror)
    void agentIconFlush();     // the icons the UI couldn't find, asked of that agent
    void agentDesktopApply();
    void desktopRepaintHard();
    int desktopRedraws_ = 0;   // frames still to draw after another account's desktop arrived
    void skiaIconsChanged();   // the bar repaints its icons (ui/topbar_glue.cpp)  // its desktop snapshot onto the desktop and the shelf
    std::map<uint32_t, AgentAccount> agents_;
    bool agentCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);  // true: an agent's line
    void agentHello(ms_handle conn, bool replayed);
    void agentGone(ms_handle conn);
    bool agentFdReady(ms_handle watch);
    void agentWatchDir(AgentAccount &a, const std::string &relDir);
    void agentStopAll();
    AgentAccount *agentByConn(ms_handle conn);
    account::Paths accountPaths(uint32_t uid) const;  // the primary's, else its mirror's
    static bool ownerAgent();  // MYSHELL_OWNER_AGENT=1: the session's own account through an agent too
    void accountUiSwitch();  // the Skia UI rebuilt from the account on screen's files (or parked)
    // A file the plugin made in the mirror for the account on screen (a screenshot, a recording):
    // handed to its agent, which writes it into its home, and removed here. False: not one.
    bool agentHandOver(const std::string &path);
    const AgentAccount *agentReady(uint32_t uid) const;  // the account's mirror, when complete
    // The account's wallpaper `src` as a file the compositor can read: its own path for the
    // primary (or when readable), else a copy its agent sends; "" while that is on its way
    // (desktopSync runs again when it lands).
    std::string agentWallpaper(uint32_t uid, const std::string &src);
    std::string agentMsg(std::string_view args);            // msg plugin agents
    // A command run as that account: the primary's through the core, another's through its agent
    // (dropped, logged, when it has none). spawnUser: as the account on screen.
    void spawnAs(uint32_t uid, const std::string &cmd);
    void spawnUser(const std::string &cmd) { spawnAs(ownerUid(), cmd); }
    // The account on screen's clipboard text into `path`, then onProcessExit(handle, 0) as a
    // wl-paste process would: the primary's through the core, another's through its agent
    // (the handle is then a token, never a real process). 0: nothing started.
    ms_handle pasteInto(const std::string &path, const std::string &tag);
    std::map<ms_handle, std::string> agentPastes_;  // token -> the file it fills
    uint64_t agentPasteSeq_ = 0;

    // ---- ipc/shell_bus_glue.cpp: the session-bus services the shell hosted (services/shell_bus.hpp) ----
    void shellBusStart();
    void shellBusStop();
    bool shellBusFdReady(ms_handle watch);
    void shellBusEvent(svc::ShellBusEvent &e);
    std::string shellBusMsg(std::string_view args);  // msg plugin shellbus
    uint64_t windowForPid(int32_t pid, const std::string &hint) const;
    struct DbusProvider {
        std::string name;
        std::vector<svc::PaletteDbusItem> items;
        std::map<std::string, std::vector<svc::PaletteDbusItem>> context, children;
    };
    void dbusPaletteFeed(const std::string &pid);
    void dbusPaletteRefeed();
    void dbusPaletteOpened();
    bool dbusPaletteActivate(const std::string &pid, const std::string &item, const std::string &action);
    void privacyResolve(const svc::PrivacyUse &u, svc::PrivacyEntry &e, std::string &key) const;
    void privacyLog(const char *event, const svc::PrivacyEntry &e, int64_t time);
    void privacyRebuild();
    void privacyScreenshot(const Capture &c);
    bool privacyInUse(const char *kind) const;
    std::unique_ptr<svc::ShellBus> shellBus_;
    ms_handle shellBusWatch_ = 0;
    std::set<std::string> shellBusNames_;                 // the names this process owns now
    std::map<std::string, DbusProvider> dbusProviders_;    // palette providers registered over D-Bus
    std::vector<svc::PrivacyUse> privacyRaw_;             // PipeWire and /dev/video* uses
    std::map<std::string, svc::PrivacyEntry> privacyEntries_;  // "kind|app" -> merged entry
    // EVENT:SHELL_FLAG skia_privacy: the bar's status icons show the privacy pill (the bar draws
    // and this process owns org.myshell.PrivacyMonitor), so the shell's PrivacyIndicator stays shut.
    bool privacyFlag_ = false;
    bool privacyFlagWanted() const { return skiaFlag_ && shellBusNames_.count("org.myshell.PrivacyMonitor") > 0; }
    void skiaBarButton(uint32_t button, bool pressed);
    bool skiaBarAxis(double dy, int32_t v120y, uint32_t source);  // true: taken (a scroll over a status icon)
    bool skiaBarTimer(ms_handle t);
    bool skiaSettled(ms_handle node);  // a popout canvas's reveal came to rest
    bool skiaCalendarKey(uint32_t sym, uint32_t mods);  // Escape and the arrows while the clock's popout is up
    void skiaBarUnload(std::ostream &o);
    void skiaBarRestore(std::string_view rest);
    std::string skiaBarCarried(std::string_view stash) const;
    std::string skiaBarCommand(std::string_view arg);
    // The Skia bar's dock (either layout): a window's minimize target (its cell or tray tile), whether it draws
    // the dock (the shell's tile reports are then ignored), a minimize box landed on its tile.
    void skiaDockTile(uint64_t id, ms_rect rect, bool tray, int radius, int iconPx, const ui::Rgba &fill);
    bool skiaDrawsDock() const;
    void skiaTileLanded(uint64_t id, bool iconComing = false);
    void skiaTileIconComing(uint64_t id);  // a minimize's drop carries the icon to its tile: the bar holds its own back
    void skiaTileIcon(uint64_t id);  // a minimize's carried icon is on its tile: the bar's own in its place
    // A plugin shortcut's bar key: its pinned button, else the control square (glue/topbar_glue.cpp).
    std::string extShortcutKey(const std::string &id) const;
    // The scratchpad's package, only for carrying the old built-in's pages over (glue/ext_glue.cpp).
    static constexpr const char *kScratchpadPackage = "dev.stillwater.scratchpad";
    // The old scratchpad's pages (scratchpad.json) into the plugin's storage, once per account.
    void scratchpadMigrate();
    void skiaWidgetsToggle(const std::string &key);
    // The pinned action behind a bar key ("quick:N", "sc:..."; "" not one).
    std::string barQuickAction(const std::string &key) const;
    // The widgets popout out of its bar button, the bar's other panels closed: on its Clipboard
    // tab, or toggled as it was.
    void barOpenWidgets(const std::string &key, bool clipboard);
    void skiaWidgetsCommand(std::string_view args);
    bool skiaWidgetsGrabEnd();
    void skiaWidgetsClipboardOwner();
    void clipboardGrew();

    // The clipboard history's recorder and our own copies. Another account's clipboard is its own (data-control is the
    // primary's alone), and the greeter's is nobody's.
    // Sound follows its window (glue/spatial_glue.cpp).
    SpatialPart::Needs spatialNeeds();
    std::optional<SpatialPart::Live> spatialLive(uint64_t id) const;
    void spatialDrag();
    void spatialPrefsLoad();
    bool spatialSave(const std::string &key, const std::string &raw);
    bool spatialApp(const std::string &app, bool follows);
    std::string spatialPlayer(const svc::Player &p, ui::PopoutPlayer &card) const;
    void spatialPlayerToggle(const std::string &bus);
    bool spatialSettings(ms_handle conn, const std::string &cmd, std::istringstream &args);
    uint64_t playerWindow(uint32_t pid, const std::string &title, const std::string &artist = {}, bool sure = false) const;
    std::string spatialCommand(std::string_view arg);
    SpatialPart spatial_{host, spatialNeeds()};
    // Reading out and dictation (glue/speech_glue.cpp).
    SpeechPart::Needs speechNeeds();
    void speechLook();
    void speechReader(bool on);
    void speechSync();
    void speechShell();
    PopoutWords popoutWords_;
    CardTeller cardTeller_;
    void lockSpeech(ms_handle conn, const std::string &cmd, const std::string &rest);  // the lock's words, its Super+Alt+S
    std::vector<std::pair<std::string, bool>> lockSaid_;  // not said yet; true: after the one before
    int lockReader_ = -1;                                 // what the lock was told of the reader
    bool popoutKeyed_ = false;  // a key opens it: its first control has the keyboard
    PaletteWords paletteWords_;
    std::string switcherSaid_;
    enum class Spoken { None, Palette, Switcher, Popout, Card, Lock } spoken_ = Spoken::None;  // what of ours the reader is told of
    uint64_t switcherTook_ = 0;                                           // the window Alt+Tab ended on
    uint64_t spokenFrom_ = 0;                                             // the window in front as it came
    void speechPill();
    void speechPillShow(const std::string &step);  // glue/topbar_glue.cpp
    std::string speechPillMsg() const;
    void speechRead(uint64_t window);
    bool speechAct(std::string_view what);  // a shortcut's
    void speechStop();
    std::string speechCommand(std::string_view arg);
    SpeechPart speech_{host, speechNeeds()};
    // The on-screen keyboard (glue/osk_glue.cpp).
    OskPart::Needs oskNeeds();
    void oskToggle();
    void oskEmojiToggle();
    void oskLook();
    uint32_t oskField_ = 0;            // ms_field: the app's
    const void *oskWho_ = nullptr;     // whose field of the shell's, only to compare
    uint32_t oskPresses_ = 0;
    void oskSync(const ui::Theme &theme);
    void oskMenuSync(const ui::PopoutFrame &frame);
    void oskPicked(const std::string &where);
    std::string oskCommand(std::string_view arg);
    OskPart osk_{host, oskNeeds()};
    // The screen turns with the machine (glue/rotation_glue.cpp).
    void rotationStart();
    void rotationStop();
    void rotationSync();
    void rotationOutputs();
    bool rotationFdReady(ms_handle watch);
    bool rotationTimer(ms_handle t);
    void rotationCommand(ms_handle conn, const std::string &cmd);
    void rotationClick(const std::string &key);  // its shortcut
    void rotationMenu(const std::string &key);
    void rotationAutoToggle();
    void rotationTurn(int quarter);  // by hand
    void rotationHold(bool on);
    void rotationChanged();
    void rotationSaid(const std::string &name);  // Settings chose for that monitor
    bool rotationOn() const;  // it turns by itself, as the machine is now
    bool rotationLocked() const, rotationAuto() const;
    int rotationHand() const;  // 1 to 4; 0: not turned by hand
    int rotationSide() const;
    std::string rotationPanel() const, rotationTarget() const, rotationJson() const;
    std::unique_ptr<svc::accel::Reader> accel_;
    ms_handle accelWatch_ = 0, accelTimer_ = 0;
    bool accelReady_ = false, accelAsked_ = false, rotationWas_ = false;
    uint32_t posture_ = 0;     // ms_posture
    std::string rotationSet_;  // what the core was last asked for
    std::string rotationName_, rotationSensor_;
    int rotationSaved_ = 0, rotationNow_ = -1;  // quarter turns: as Settings has it, as it is while the menu is open
#ifdef MYSHELL_HAVE_SKIA
    void rotationMenuSync(const ui::PopoutFrame &frame);
    std::unique_ptr<ui::ShortcutMenu> rotationMenu_;
#endif
    uint64_t speechTurn_ = 0;  // the reading asked for last
    int speechIcon_ = 0;
    struct SpatialDrag {  // what a drag showed, as the sound knows it
        uint64_t win = 0;
        int phase = 0;
        ms_handle icon = 0, card = 0;
        bool heroing = false;
        float t = 0;
        bool operator==(const SpatialDrag &) const = default;
    } spatialDrag_;

    ClipboardPart clipboard_{host, [this] { return ownerUid() == primaryUid() && !greeterMode(); },
                             [this] { clipboardGrew(); }};  // an open Clipboard tab shows it now, the bar's glyph too
    // The volume and brightness OSD (shell_ui/prompts/builtin_display_osd.hpp), centred or above the keys: SHELL_OSD from the shell,
    // `msg plugin osd ...` by hand, its config from skiaBarSync.
    void builtinOsdCommand(std::string_view args);
    // No shell claimed the keys: their OSD values read here (ui/topbar_glue.cpp), as the shell's
    // SHELL_OSD show would have brought them.
    void osdKeyArm(const char *kind, const char *action, const std::string &kbdDeviceId = {});
    void osdShowKbd(const char *action, int value);
    bool osdKeyTimer(ms_handle t);
    ms_handle osdKeyTimer_ = 0;
    std::string osdKeyKind_, osdKeyAction_, osdKbdDeviceId_;
    bool osdKeyShown_ = false;
    std::string builtinOsdMsg(std::string_view args);
    void builtinOsdSync(const ui::Theme &theme);
    // Sticky modifiers on screen (shell_ui/prompts/modifier_hint.hpp): what the core holds, Caps Lock flipped.
    void modHintLatched(uint32_t mods);
    void modHintCaps(bool on);
    std::string modHintMsg() const;  // `msg plugin modhint`: the pill's state, what the core holds, the settings
    uint32_t latchedMods_ = 0;
    // The screenshot tool (ui/screenshot_glue.cpp): the editor and the button's menu, made with
    // the Skia bar; SHELL_SHOT from the shell, `msg plugin shot ...` by hand.
    void shotStart();
    void shotStop();
    void shotSync(const ui::PopoutFrame &frame, bool on);  // the screenshot menu in the popouts' frame
    void shotCaptureWindow(uint64_t id);  // 0: the focused one (none: the screen)
    void shotCaptureScreen();
    void shotAction(const ui::ShotAction &a);
    void shotCommand(std::string_view args);
    std::string shotMsg(std::string_view args);
    // ---- glue/capture_program.cpp: the program that does what is done with pixels (crates/capture), a job each ----
    struct CaptureJob {
        std::shared_ptr<capture::Fd> sock;
        ms_handle watch = 0;
        pid_t pid = -1;
        uint64_t since = 0;
        std::function<void(capture::Heard &)> done;
    };
    std::vector<CaptureJob> captureJobs_;
    std::vector<std::pair<pid_t, uint64_t>> captureGone_;  // programs let go, and since when (ms)
    void captureJob(const std::string &line, std::initializer_list<int> files, std::function<void(capture::Heard &)> done);
    void captureJobEnd(size_t i, capture::Heard &h);
    bool captureFdReady(ms_handle watch);
    void captureTick();
    void captureWait(int ms);
    void captureReap(bool now = false);
    void captureStop();
    // ---- glue/scroll_capture_glue.cpp: a tall picture of a window's scrolling area ----
    struct ScrollCaptureFree { void operator()(struct ScrollCapture *c) const; };  // defined in the glue
    std::unique_ptr<struct ScrollCapture, ScrollCaptureFree> scrollCap_;
    std::vector<ms_rect> scrollCapDamage_;
    std::string scrollCapLast_, scrollCapPath_;  // the last result, the last saved picture
    // Starts one (window-local logical px); "" or why not.
    std::string scrollCapStart(uint64_t win, double x, double y, int cap, bool here, bool ui = false);  // here: no trip to the start; ui: into the screenshot editor
    void scrollCapEditorAction(const std::string &verb);  // the editor's stop / closed while capturing
    void scrollCapPick(double x, double y);  // the picker's click (output px): starts just after it
    ms_handle scrollCapPickTimer_ = 0;
    // After a capture the page goes back where it was: the scroll back, lifted after this timer.
    ms_handle scrollCapRestoreTimer_ = 0;  // a movement's lift (capture steps and the way back)
    std::pair<double, double> scrollCapThen_{0, 0};  // a movement after this one's lift (the way back's second axis)
    uint64_t scrollCapStreamDone_ = 1;  // ms: the lift
    bool scrollCapMove(uint64_t win, double x, double y, double dxLogical, double dyLogical, double thenDx = 0, double thenDy = 0);
    void scrollCapLift();
    uint64_t scrollCapRestoreWin_ = 0;
    double scrollCapRestoreX_ = 0, scrollCapRestoreY_ = 0;
    double scrollCapPickX_ = 0, scrollCapPickY_ = 0;
    void scrollCapPickNow();
    ms_rect scrollCapWindowAt(double x, double y, uint64_t *win = nullptr) const;
    void scrollCapUiAction(const std::string &verb);  // stop, open, copy
    void scrollCapUiProgress();
    std::string scrollCapMsg(std::string_view args);
    bool scrollCapTimer(ms_handle t);
    // What is said between here and the capture's program (crates/capture/src/wire.rs).
    bool scrollCapSay(const std::string &line, int file = -1);
    bool scrollCapHear();
    bool scrollCapFdReady(ms_handle watch);
    void scrollCapBroke(const std::string &what);
    void scrollCapEnd(const std::string &why, bool keep, double x, double y, double backX, double backY, const capture::Fd &json);
    void scrollCapResult(const std::string &why, bool have, const capture::Fd &json);
    bool scrollCapSaving_ = false;  // over, its picture on the way to its file
    void scrollCapFinish(const std::string &why, bool keep = true);  // keep: save what was stitched
    void scrollCapButton(bool pressed);
    void scrollCapStop();
    bool shotPointer(double x, double y);  // true: the editor is up (nothing under it sees the pointer)
    bool shotButton(uint32_t button, bool pressed);
    bool shotAxis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source);
    bool shotPinch(const ms_gesture &g);
    bool shotKey(uint32_t sym, uint32_t mods);
    void shotKeyUp(uint32_t sym);
    bool shotTimer(ms_handle t);
    bool shotSettled(ms_handle node);
    bool shotPaint(ms_handle node, const ms_canvas_target &t);
    // The notifications (ui/notify_glue.cpp): the D-Bus daemon, the list, the banners and the
    // center, made with the Skia bar; SHELL_NOTIFY from the shell, `msg plugin notify ...` by hand.
    void notifyStart();
    void notifyStop();
    void notifyDrain();  // the daemon's fd is readable
    void notifyAct(const ui::NotifyAction &a);
    void notifyCenterCards();
    void notifyState();
    void notifySync(const ui::PopoutFrame &frame, bool on);  // the notification centre in the popouts' frame, the banners under the bar
    void notifyCommand(std::string_view args);
    std::string notifyMsg(std::string_view args);
    bool notifyPointer(double x, double y);
    bool notifyButton(uint32_t button, bool pressed);
    bool notifyAxis(double dy, int32_t v120y, uint32_t source);
    bool notifyKey(uint32_t sym, uint32_t mods);
    bool notifyTimerFired(ms_handle t);
    void notifyLook();
    std::string notifyIni() const;  // "": no notifications here
    bool notifySettled(ms_handle node);
    bool notifyPaint(ms_handle node, const ms_canvas_target &t);
    std::unique_ptr<svc::NotifyDaemon> notifyDaemon_;
    std::unique_ptr<svc::NotifyStore> notifyStore_;   // the account on screen's list
    uint32_t notifyStoreUid_ = 0;                      // whose it is
    std::map<uint32_t, std::unique_ptr<svc::NotifyStore>> notifyParked_;  // the other accounts' lists
    svc::NotifyStore *notifyStoreFor(uint32_t uid);    // made from its files on first use; null: none yet
    void noteRemember(uint32_t uid, uint32_t id);      // to that account's daemon (ours or its agent's)
    void noteForget(uint32_t uid, uint32_t id);
    void noteClosed(uint32_t uid, uint32_t id, uint32_t reason);
    void noteAction(uint32_t uid, uint32_t id, const std::string &key);
    bool notifyBusReady() const;
    void notifyBell(bool &unread, bool &dnd) const;
    bool notifySyncing_ = false;  // inside skiaBarSync
    int notifyUnread_ = -1;
    void notifyArrive(uint32_t uid, svc::DaemonEvent &e);
    void notifySwitchAccount();
    ui::NotifyBanners *notifyBanners_ = nullptr;
    ui::NotifyCenter *notifyCenter_ = nullptr;
    ms_handle notifyWatch_ = 0;
    int64_t notifyIniMtime_ = 0;
    bool notifyFlag_ = false;                // EVENT:SHELL_FLAG skia_notify said 1
    std::string notifyKey_;                  // the bar key of the bell ("" none)
    // The polkit prompt (ui/polkit_glue.cpp): the session's authentication agent and its overlay.
    void polkitStart();
    void polkitHold();
    void polkitStop();
    void polkitDrain();
    void polkitSync();  // EVENT:SHELL_FLAG skia_polkit follows the registration
    std::string polkitMsg(std::string_view arg);
    bool polkitTimer(ms_handle t);
    bool polkitRetry();         // the shell exited: register now (true: wasn't registered)
    bool polkitLogged_ = false; // the registration state last logged
    std::unique_ptr<svc::PolkitAgent> polkitAgent_;
    ui::PolkitPrompt *polkitPrompt_ = nullptr;
    ms_handle polkitWatch_ = 0;
    bool polkitFlag_ = false;                // EVENT:SHELL_FLAG skia_polkit said 1
    // The critical overlay (ui/overlay_glue.cpp, shell_ui/prompts/critical_overlay.hpp): the full-screen layer
    // over everything for the polkit prompt and what clients ask with OVERLAY_SHOW.
    void overlayStart();
    void overlayStop();
    void overlaySync(const ui::Theme &theme, double scale);
    std::string overlayMsg(std::string_view arg);
    void overlayCommand(ms_handle conn, const std::string &cmd, std::istringstream &args);
    void overlayClientGone(ms_handle conn);
    void overlayClientAction(ms_handle conn, std::string name, std::string action);  // by value: may outlive the card
    bool overlayPointer(double x, double y);  // true: it is up and covers everything
    bool overlayButton(uint32_t button, bool pressed);
    bool overlayAxis(double dy, int32_t v120y, uint32_t source);
    bool overlayKey(uint32_t sym, uint32_t mods);
    bool overlayPaint(ms_handle node, const ms_canvas_target &t);
    bool overlayTimer(ms_handle t);                         // the cards' timeouts, carets, countdowns
    bool overlayProcessExit(ms_handle process, int32_t status);  // a field's wl-paste
    size_t overlayHidden(bool *urgent) const;               // cards waiting in the bar's icon
    void overlayReveal();                                   // the icon clicked: they come back
    std::string overlayRequester(ms_handle conn) const;  // the program behind a client's card
    bool overlayHasKeys() const;                         // a card has the keyboard
    std::string overlayShowJson(ms_handle conn, const std::string &name, const std::string &json);  // "" or the error
    void overlayRestartTimeout(ms_handle conn, const std::string &name);
    void overlayPaste(ms_handle conn, const std::string &name);
    struct ClientOverlay {
        std::shared_ptr<ui::NoticeContent> content;  // shared: its deleter is made where the type is complete
        uint64_t id = 0;
        ms_handle timer = 0;   // "timeout"
        int timeoutMs = 0;
        ms_handle paste = 0;   // wl-paste for its field
    };
    ui::CriticalOverlay *overlay_ = nullptr;
    std::map<std::pair<ms_handle, std::string>, ClientOverlay> clientOverlays_;  // {conn, name}
    ui::ScreenshotEditor *shotEditor_ = nullptr;
    ui::ShortcutMenu *shotMenu_ = nullptr;
    bool shotFlag_ = false;                  // EVENT:SHELL_FLAG skia_screenshot said 1
    ms_handle shotRequest_ = 0;              // an output_capture on its way
    bool shotOcr_ = false;                   // text is being read
    std::shared_ptr<capture::Picture> shotSource_;  // what the editor shows: the file the core (or a scroll capture) gave
    std::string shotAppId_;                  // the captured window's app id ("" the screen): the save folder
    std::string shotKey_;                    // the bar key of its pinned button ("" none)
    std::string lastShotPath_;               // the last save (msg plugin shot save)
    // The screencast (ui/screencast_glue.cpp): its overlay (made with the screenshot tool), the
    // core's recording (a process handle: stillwater-capture record, ffmpeg's keeper), what it tells.
    void castProbe();
    bool castAvailable() const;
    bool castRecording() const;
    std::string castAppId(ms_rect region) const;
    void castOpen();
    void castRecord(ms_rect region, bool audio);
    void castStop();
    bool castTimer(ms_handle t);
    bool castProcessExit(ms_handle process, int32_t status);
    void castUnload(std::ostream &o) const;
    void castRestore(std::string_view line);

    std::string castMsg(std::string_view args);
    ui::ScreencastOverlay *castOverlay_ = nullptr;
    ui::ScrollCaptureOverlay *scrollCapUi_ = nullptr;  // glue/scroll_capture_glue.cpp's picker and pill
    ms_handle castProbe_ = 0, castProcess_ = 0, castStopTimer_ = 0;
    std::string castEncoder_;                // "" not asked yet, "-" none, else ffmpeg's encoder
    ms_rect castRegion_{};
    uint64_t castStart_ = 0;
    std::string castSaid_, lastCastPath_;    // the file its program tells in, the last video
    ui::Gpu *gpu_ = nullptr;
    // The raster thread's eventfd (async canvases): true when `watch` was it (ui/topbar_glue.cpp).
    bool skiaGpuFdReady(ms_handle watch);
    ui::WindowFrame *frames_ = nullptr;  // the server-side frames' canvases (roles/decoration.cpp)
    ui::CarryIcon *carry_ = nullptr;     // the carried card's symbolic (roles/tile_drag.cpp)
    // The Skia top bar's cell for a window (its tray tile, else its dock cell), bar-local px.
    BarPart skiaBar_;  // the compact top bar, or the sidebar's islands (shell_ui/bar/sidebar.cpp)
    // The sidebar's bar the popouts beside it drop out of (none: the islands or the top bar).
    ui::hero::BarEdge sideBarEdge_{};
    ui::water::Stage *water_ = nullptr;  // islands-mode popouts coming up out of water (shell_ui/bar/water.hpp)
    // Islands mode, for windows going under and coming up the same way (skiaBarSync): the islands'
    // side and inner edge (nothing drawn past it), the output's scale, the water's colour.
    struct WaterIslands {
        bool on = false, left = false;
        float edge = 0, scale = 1;
        float tint[3] = {0, 0, 0};
    } waterIslands_;
    void waterSync(const ui::Theme &theme);
    void waterStop();
    ui::ControlPopout *skiaControl_ = nullptr;  // the square's and the status icons' sheet (shell_ui/bar/control_popout.hpp)
    bool skiaControlWasOpen_ = false;
    // glue/control_glue.cpp: the Control menu's actions and state, the shortcuts, the bell.
    bool builtinBar() const;                              // the bar in force isn't a plugin's
    std::string overflowKey() const;                      // the bar key of what has no button of its own
    std::string shortcutKey(const std::string &id) const; // a shortcut's pinned button, else overflowKey()
    int settingNow(const char *key, int fallback);        // one of the palette's settings
    void settingSet(const char *key, int value);
    void controlAct(const ui::ControlAction &a);
    void controlFill(ui::ControlConfig &cc);
    BarRight barRightNow(const std::map<std::string, std::string> &modes);
    void recordTick();
    void shortcutsEnsure();
    void shortcutsSync(const ui::PopoutFrame &frame, const std::vector<std::string> &shown);
    void shortcutsOpen(const std::string &key, bool byKey = false);
    void shortcutsClicked();
    void barCardsClose();
    std::string shortcutsMsg(const std::string &verb);
    std::string barRightMsg() const;
    bool shotMenuOpen() const;
    std::vector<std::string> statusShown_;  // the status keys, as the bar was last given them
    ShortcutsPart *shortcutsUi_ = nullptr;
    // An app icon's menu, over the icon (glue/icon_menu_glue.cpp): every bar but the islands.
    bool iconMenuBar() const;
    void iconMenuEnsure();
    void iconMenuSync(const ui::PopoutFrame &frame, bool overview);
    bool iconMenuOpen(const std::string &key, const std::string &kind, const std::string &id, bool clicked);
    std::string iconMenuMsg() const;
    void barPopoutsClose();
    IconMenuPart *iconMenu_ = nullptr;
    MediaLine mediaLine_{host};  // how far what plays is (the bottom bar's line)
    ms_handle recordTimer_ = 0;
    int warmthK_ = 6500;       // Color/temperatureK, as the settings file has it
    uint32_t clips_ = 0;       // copies so far (the pinned clipboard's glyph)
    uint32_t notifyRings_ = 0; // notifications that came (the bell's glyph)
    bool notifyWasOpen_ = false;
    ui::CalendarPopout *skiaCal_ = nullptr;  // the clock's popout (shell_ui/popouts/calendar_popout.hpp)
    ui::MediaPopout *skiaMedia_ = nullptr;   // the media panel (shell_ui/popouts/media_popout.hpp)
    ui::Dnd *dnd_ = nullptr;  // made on first use, gone in onUnload
    BarDrop *barDrop_ = nullptr;
    ms_handle barDropNode_ = 0, barDropStrip_ = 0, barDropWait_ = 0;
    bool barDropOver_ = false;  // a drag is over the bar
    std::string barDropKey_;    // what barDropWait_ opens
    ui::WidgetsPopout *skiaWidgets_ = nullptr; // the multiwidget popout (shell_ui/popouts/widgets_popout.hpp)
    bool widgetsFlag_ = false;               // EVENT:SHELL_FLAG skia_widgets said 1
    std::string widgetsKey_;                 // the bar key of its pinned button ("" none)
    // The desktop (shell_ui/desktop/desktop.hpp, ui/desktop_glue.cpp): drawn here, not by the shell.
    ui::Desktop *desktop_ = nullptr;
    svc::DesktopFiles *desktopFiles_ = nullptr;  // its files, read on a thread
    ms_handle desktopWatch_ = 0;
    ms_handle desktopWidgetWakeWatch_ = 0;
    int desktopWidgetWakeFd_ = -1;
    void *desktopWidgetHost_ = nullptr;
    uint32_t desktopLastWs_ = 0;
    uint64_t desktopLastFocused_ = 0;
    int64_t desktopIniStamp_ = -1, desktopThemeStamp_ = -1;
    std::string desktopWallpaper_;
    std::string shownWallpaper_;  // the file the core was last given ("": its built-in one)
    bool wallpaperFirstRun_ = false;  // the default wallpaper's generator was considered
    void desktopWidgetsSync();  // the desktop's widget list again (a plugin came or went)
    // ---- glue/ext_glue.cpp: third-party plugins (ext/ext_host.hpp, docs/plugins.md) ----
    class ExtEnv;  // ext::Env on this class
    void extStart();
    void extUnload(std::ostream &o);
    bool extTimer(ms_handle t);
    void extPoll();
    // Plugins' background app processes (policy/supervisor.cpp hands them on; ext/ext_background.hpp).
    void extProcessOpen(ms_handle process, const std::string &package);
    bool extProcessExit(ms_handle process, int32_t status);
    std::map<ms_handle, std::string> extProcesses_;  // back after a reload, before ext_ is
    void extWindowAdded(const Window &w);  // MS_ADDED, before the tiling: the rules
    void extWindow(uint32_t what, const Window &w);
    void extWorkspaces(uint32_t active);
    bool extKeepsFloating(uint64_t id) const;
    bool extTakeRuleWorkspace(uint64_t id, uint32_t &ws);
    bool extKey(uint32_t sym, uint32_t mods);
    bool extPopoutKey(uint32_t sym, uint32_t mods);
    // glue/system_glue.cpp: the system's state and actions for a bar that draws the system's popouts itself.
    std::string sysId(const std::string &real) const;
    std::vector<ext::SystemItem> extSystemRead(const std::string &part);
    std::string extSystemCover(const std::string &player) const;
    void extSystemAct(const std::string &action, const std::string &target, double value);
    void extSystemDiff(const svc::Status &was);
    bool barPluginPopout(const std::string &key, bool pressed = true);
    // glue/bar_menu_glue.cpp: the popouts and menus such a bar draws, and what is in the menu.
    struct BarMenuAbout {
        std::string name, subtitle, icon;
        bool hung = false;
    };
    struct BarMenuItem {
        std::string id, kind, label, glyph, parent, shortcut;  // kind: window | action | toggle | separator
        bool enabled = true, on = false, submenu = false, confirm = false;
        std::vector<std::string> act;  // a ui::ShellAction's three
        int tray = -1;                 // the tray icon's own id for it
    };
    std::vector<ui::DockWindow> dockWindows() const;
    void shellAct(const ui::ShellAction &a);  // what the launcher or a menu asked for
    bool barPluginDraws(const std::string &kind) const;
    bool barPluginOpen(const std::string &kind, const std::string &tab, const std::string &key, bool pressed);
    bool barPluginMenu(const std::string &kind, const std::string &id, const std::string &key);
    void barMenuTarget(const std::string &kind, const std::string &id);
    std::vector<BarMenuItem> barMenuItems(BarMenuAbout &about) const;
    void barMenuPick(const std::string &target);
    void barMenuOpened(const std::string &target);
    void barMenuSync(const std::string &open);
    void barMenuTree(const svc::MenuTree &tree);
    std::string barMenuKind_, barMenuId_;  // window | pin | home | app | tray, and which
    std::string barMenuSeen_;              // as the plugin was last told
    std::string barMenuWaits_;             // the bar's button, while its menu is about to open
    svc::MenuTree barMenuTree_;
    std::shared_ptr<const svc::AppCatalog> extAppsSeen_;
    bool showPlayer(uint32_t pid, const std::string &title);  // its window to the front; false: none
    bool extWifiList_ = false;                                // the networks are listed for the plugin's control popout
    void barStylesFromPlugins();
    static bool pluginBarStyle(const std::string &id);
    std::string builtinBarStyleId() const;
    uint32_t extWmAction(uint32_t action, uint64_t window, uint64_t arg);
    std::string extLaunch(const std::string &desktopId);
    void extContributionsChanged();
    std::vector<stillwater::desktop::DesktopWidgetPlugin *> extDesktopWidgets();
    std::string extMsg(std::string_view args);
    svc::NativeRows extPaletteRows();
    void extPaletteActivate(const std::string &action);
    // The plugins' own palette groups (glue/ext_glue.cpp): asked just after the palette opens.
    void extPaletteSchedule();
    void extPaletteRefresh();
    void extPalettePick(const std::string &pkg, const std::string &item, const std::string &action);
    std::string extPaletteMsg() const;
    ms_handle extPaletteTimer_ = 0;
    std::map<std::string, std::string> extPaletteLines_, extPaletteGroups_;  // "ext.<pkg>" -> its line, its group
    std::map<std::string, uint32_t> extPaletteMicros_;                      // how long each took last
    uint32_t notifyLocal(const std::string &app, const std::string &title, const std::string &body, const std::string &icon,
                         std::vector<svc::NoteAction> actions = {});  // (what they do: noteAction())
    void notifyLocalWithdraw(uint32_t id);
    ext::Host *ext_ = nullptr;
    ext::Env *extEnv_ = nullptr;
    std::string extStash_;  // the plugins' stashes, from restore() to extStart()
    std::map<uint64_t, uint32_t> extRuleWorkspace_, extRuleOutput_;
    std::map<uint64_t, std::pair<int32_t, int32_t>> extRuleSize_, extRulePos_;
    void desktopStart();
    void desktopStop();
    void desktopSync();
    void desktopDismissModal();
    void desktopAct(const ui::DesktopAction &a);
    void desktopPointer(double x, double y);
    bool desktopOwnsPointer() const;
    bool desktopButton(uint32_t button, bool pressed);
    bool desktopAxis(double dy, int32_t v120y, uint32_t source);
    bool desktopGrabEnd();
    bool desktopPaint(ms_handle node, const ms_canvas_target &t);
    void desktopLook();
    bool desktopFdReady(ms_handle watch);
    std::string desktopMsg(std::string_view args);
    std::map<std::string, std::string> extShortcutKeys_;  // plugin shortcut id -> its pinned button's bar key
    bool appMenuCorner_ = true;              // [TopBar] appMenuCorner: the top-left corner reveals the pill
    ui::MenuPill *skiaMenu_ = nullptr;       // the app-menu pill at the top left (shell_ui/bar/menu_pill.hpp)
    ui::BuiltinDisplayOsd *skiaBuiltinOsd_ = nullptr;  // the brightness/volume cards
    ui::AgentPill *agentPill_ = nullptr;     // what the AI agent is doing, with Stop, at the top centre
    ui::AgentPill *speechPill_ = nullptr;    // what is read aloud or dictated, below it
    ui::ModifierHint *modHint_ = nullptr;    // the sticky modifiers' pill at the bottom centre
    ui::SwitcherUi *skiaSwitcher_ = nullptr; // the Alt+Tab window switcher overlay
    ms_handle switcherRing_ = 0;              // its outline round the picked window (MS_NODE_OUTLINE)
    uint64_t switcherRingWin_ = 0;
    bool builtinOsdFlag_ = false;            // EVENT:SHELL_FLAG skia_builtin_osd said 1
    int osdKeySize_ = 60, osdLeft_ = -1;     // its placement: TelemetryService.conf [Osd] (osdPrefsLoad), or SHELL_OSD place
    // The keys' step curves (Settings > Desktop > OSD: [Osd] steps\screen|keyboard|volume), as
    // (up to level, step) pairs: the unclaimed keys step by them (policy/keys.cpp).
    std::vector<std::pair<int, int>> osdSteps_[3];
    bool osdAlignToKeys_ = false;            // [Osd] alignToKeys: above a Chromebook's keys, else centred
    bool osdPreview_ = false;                // SHELL_OSD preview 1: both cards up
    std::unique_ptr<svc::DbusMenu> menuBus_; // the focused app's menus (services/dbusmenu.hpp)
    ms_handle menuWatch_ = 0;
    svc::MenuTree menuTree_;
    std::unique_ptr<svc::AtspiReader> atspiBus_;  // constrained AT-SPI2 reader (services/atspi_reader.hpp)
    ms_handle atspiWatch_ = 0;
    svc::AtspiTree atspiTree_;
    svc::AppMenu appMenu_;          // the menu made of both (services/app_menu.hpp)
    svc::AppMenuStore appMenuStore_; // per-app JSON configs & class templates (services/app_menu_config.hpp)
    svc::AppMenuRunner appMenuRunner_; // pass-1 macro runner (services/app_menu_runner.hpp)
    svc::AppMenuScanner appMenuScanner_; // AT-SPI shortcut map builder (services/app_menu_scanner.hpp)
    svc::AppMenuGenerator appMenuGen_;   // built-in async `agy -p` menu generator (services/app_menu_gen.hpp)
    ms_handle appMenuMacroTimer_ = 0;
    ms_handle appMenuKeysTimer_ = 0;
    ms_handle appMenuScanTimer_ = 0;
    ms_handle appMenuGenTimer_ = 0;
    struct PendingMenuGenJob {
        std::string appId;
        std::string appName;
        bool shortcutsOnly = false;
        svc::MenuTree dbus;
        svc::AtspiTree atspi;
        std::vector<svc::AppMenuShortcutItem> prevShortcuts;
        bool prevTrusted = false;
    } appMenuGenJob_;
    struct PendingMenuKeys {
        uint64_t windowId = 0;
        std::vector<svc::KeyStroke> strokes;
    } pendingAppMenuKeys_;
    std::map<uint32_t, InternalAppMenu> internalMenus_;  // by verified client pid
    std::shared_ptr<const svc::AppMenuConfig> appMenuCfg_;
    uint64_t appMenuOf_ = 0;        // its window
    bool appMenuDirty_ = true;      // a reader had something new since it was made
    uint64_t appMenuOpenIn_ = 0;    // the window a menu was opened in for the pill
    bool appMenuCloseDue_ = false;  // left before it had opened
    uint64_t atspiOpenOf_ = 0;      // the window a menu was opened in for the palette, until a pick or a way out
    bool atspiOpenUi_ = false;      // the palette's popout was up then
    // Controls that brought up a menu or a dialog without saying so, by app id then role + label (this session).
    std::map<std::string, std::map<std::string, svc::AtspiOutcome::Kind>> atspiLearned_;
    std::string atspiPressedIn_;    // the app id of the last press
    std::pair<uint64_t, std::string> atspiReadOf_;  // the window last read, and its title then
    std::unique_ptr<svc::SniWatcher> sniWatcher_;
    ms_handle sniWatch_ = 0;
    std::vector<svc::SniItem> sniItems_;
    svc::TrayStore trayStore_;
    std::unique_ptr<svc::DbusMenu> trayMenuBus_;
    ms_handle trayMenuWatch_ = 0;
    ui::TrayMenu *skiaTrayMenu_ = nullptr;
    // ---- glue/strip_menu_glue.cpp: the focused app's menu titles on a plugin's bar, and the menu under one ----
    ui::TrayMenu *stripMenu_ = nullptr;
    void stripMenuStart();
    void stripMenuStop();
    void stripMenuModel(ui::BarModel &m);   // the titles, before the bar has its model
    void stripMenuSync(const ui::PopoutFrame &f);
    void stripMenuOpen(const std::string &key);  // a title's ("app", "File", "more"); "" closes
    void stripMenuRequested(int id);        // the app asked for one (a mnemonic)
    bool stripMenuKey(uint32_t sym);
    bool stripMenuTimer(ms_handle t);
    std::string stripMenuMsg();             // msg plugin skiabar menus
    void stripMenuAct(const ui::TrayMenuAction &a);
    const svc::MenuItem *stripItem(const std::string &key) const;
    const svc::MenuTree &stripTree() const;
    void appMenuBuiltin(int id);            // an entry of the app name's own menu
    int stripShows_ = 0;                    // ext::Host::menuTitles of the bar in force
    uint64_t stripOf_ = ~0ull;              // the window the titles are of
    bool stripFresh_ = false;               // the readers have let go of the window before
    ms_handle stripTimer_ = 0;
    int stripStage_ = 0;                    // what stripTimer_ is for
    uint64_t stripReadAt_ = 0, stripOpenAt_ = 0;
    bool stripWants(bool asked) const;      // its controls are to be read for the titles
    void stripMenuHover(const std::string &key);
    void stripMenuLeave(int id, bool picked);
    std::string stripNext_;                 // the title about to open, while the one before closes
    std::vector<std::string> stripTitles_;  // the menus' keys (the name with "#2" if it is there twice), "app" and "more" left out
    std::map<uint64_t, std::vector<std::string>> stripSeen_;  // a window's titles as last seen: up at once the next time
    std::string stripWas_;                  // the title whose menu the present press closed
    int stripId_ = 0;                       // the open title's entry, as the app was told (0 none)
    int stripPick_ = 0;                     // what was picked, run once its menu has closed
    // The same menu drawn by the bar's plugin (its popout "app-menu", system.read("app-menu")): the title it is of.
    std::string stripOwn_;
    bool stripOpening_ = false, stripWaits_ = false;
    bool stripOwnUp() const;
    void stripOwnLeft();                    // it is gone: the app is told, what was picked is run
    std::string stripOpenKey() const;       // whoever draws it; "" none
    void stripMenuShut();
    bool stripMenuBeside(uint32_t sym);     // Left, Right: to the title beside the open one
    bool stripMenuNow();                    // what is in the open one, into stripShown_; true if it changed
    std::vector<ext::SystemItem> stripSystemRead() const;
    void stripSystemAct(const std::string &action, const std::string &target);
    void stripShield();                     // keeps the pointer off the app until it has taken what was picked
    ms_handle stripShield_ = 0, stripShieldTimer_ = 0;
    svc::MenuTree stripShown_;              // what the open menu shows
    std::vector<svc::MenuItem> stripItems(const std::string &key) const;  // what is in a title's menu
    void sniBusReady();
    void trayMenuBusReady();
    void trayMenuOpen(const std::string &sniKey, const std::string &barTargetKey);
    ui::StartPanel *skiaStart_ = nullptr;    // the start tile's launcher (shell_ui/launcher/start_panel.hpp)
    std::unique_ptr<svc::Apps> apps_;        // the installed apps (services/apps.hpp)
    // The command palette (ipc/palette.cpp): the shell's providers mirrored (SHELL_PALETTE) and
    // searched here (services/palette_model.hpp), PaletteBody.qml's logic (palette_controller.hpp).
    std::unique_ptr<svc::PaletteModel> paletteModel_;
    std::unique_ptr<svc::PaletteController> palette_;
    void paletteEnsure();
    void paletteCommand(std::string_view args);     // SHELL_PALETTE <verb> ...
    std::string paletteMsg(std::string_view args);  // msg plugin palette ...
    std::string palettePump();                      // the controller's actions out (EVENT:SHELL_OPEN palette ...); what was said
    void paletteUnload(std::ostream &o);
    void paletteRestore(std::string_view line);
    // The Chrome Tabs group (svc::BrowserTabs::paletteProviderLine): fed on every tab change and
    // after a reset; its picks are answered here (the extension switches tab, the window raises).
    // ipc/palette_native.cpp: the palette's native providers (services/palette_native.hpp).
    struct NativePalette {
        std::string pid, group;
        std::function<svc::NativeRows()> build;
        std::function<void(const std::string &item, const std::string &action)> activate;
        std::string last;  // the line pushed last
        // Owns its group only while this says so (null: always); off, the shell's line stands.
        std::function<bool()> active;
        bool on = false;              // its rows are in the model (the shell's are not)
        std::string shell, shellPid;  // the shell's last line for the group, kept while dropped
    };
    void paletteAppMenuActivate(const std::string &action);
    // ipc/palette_settings.cpp: Settings (the shell's SettingsModule's catalogue).
    struct PaletteSetting {
        std::string key, name, page, icon;
        std::vector<std::pair<int, std::string>> options;
        std::map<int, std::string> aliases;
        std::function<std::optional<int>()> get;
        std::function<void(int)> set;  // null: only the shell can
        std::vector<std::string> timerKeys;
        bool viaShell = false;  // the shell's managers keep it: its provider sets it while it runs
    };
    std::vector<PaletteSetting> paletteSettings_;
    void paletteSettingsInit();
    svc::NativeRows paletteSettingsRows();
    void paletteSettingsActivate(const std::string &item, const std::string &action);
    std::string paletteSettingLabel(const PaletteSetting &s, int value) const;
    std::vector<const settingsd::TimerRun *> paletteSettingTimers(const PaletteSetting &s) const;
    std::string paletteSettingsShellPid() const;
    std::optional<std::string> paletteSettingRead(const std::string &domain, const std::string &key) const;
    void paletteSettingWrite(const std::string &domain, const std::string &key, const std::string &value);
    void paletteThemeJsonSet(const std::string &key, json::Value v);
    // ipc/palette_library.cpp: Downloads.
    svc::NativeRows paletteDownloadsRows();
    void paletteDownloadsActivate(const std::string &action);
    void paletteTrackerLoad();
    std::string paletteDownloader(const json::Value &entry);
    std::map<std::string, json::Value> paletteTracker_;  // downloaded_files.json by canonical path
    int64_t paletteTrackerMtime_ = -2;
    svc::NativeRows paletteAppMenuRows();
    svc::AppAutomationMode focusedAutomationMode();
    svc::AppAutomationConfig appAutomation_;
    struct PendingShortcut {
        uint64_t windowId = 0;
        uint32_t keysym = 0;
        bool ctrl = false;
    };
    PendingShortcut pendingShortcut_;
    ms_handle paletteShortcutTimer_ = 0;
    bool paletteShortcutTimer(ms_handle t);
    // The palette opened: every submenu of the focused app's tree gets AboutToShow (apps that fill
    // them only then, Firefox), and those turning up in the next 2 s too.
    void paletteNativeOpened();
    void paletteMenuPrime(const std::vector<svc::MenuItem> &items);
    void paletteNativeMenu();  // the menu reader has a new tree, or a new target
    std::set<int> paletteMenuPrimed_;
    // Recent (ipc/palette_native.cpp): the last 5 picks, the plugin's own now (palette-recent in
    // the config folder); the shell's `recent` pushes are dropped.
    struct RecentPick {
        std::string pid, item;
        int64_t ms = 0;
    };
    std::vector<RecentPick> paletteRecent_;
    bool paletteRecentLoaded_ = false;
    void paletteRecentRecord(const std::string &pid, const std::string &item);
    void paletteRecentFeed();
    uint64_t paletteOpenedAt_ = 0;
    std::vector<NativePalette> paletteNatives_;
    void paletteNativeInit();
    bool paletteNativeOwns(const std::string &group) const;
    // A shell line for a native provider's group: kept; true when it's to be dropped (owned now).
    bool paletteNativeShellLine(const std::string &group, const std::string &pid, std::string_view line);
    void paletteNativeRefresh(const std::string &pid);  // "" all
    bool paletteNativeActivate(const std::string &pid, const std::string &item, const std::string &action);
    void paletteNativeWindows();
    void paletteNativeAppsPoll();
    uint64_t paletteAppsVersion_ = 0;
    std::string paletteNativeMsg();
    svc::NativeRows paletteRunningRows();
    void paletteRunningActivate(const std::string &action);
    svc::NativeRows paletteAppsRows();
    void paletteAppsActivate(const std::string &action);
    void browserTabsPaletteActivate(const std::string &action);  // tab:<tabId>:<chromeWindowId>
    // Its Skia popout (shell_ui/launcher/command_palette.hpp; ui/topbar_glue.cpp): made with the bar, drawn while
    // the shell mirrors its providers and gives the bar's input over (EVENT:SHELL_FLAG skia_palette).
    ui::CommandPalette *skiaPalette_ = nullptr;
    bool paletteFlag_ = false;                      // EVENT:SHELL_FLAG skia_palette said 1
    ms_handle palettePaste_ = 0;                    // wl-paste on its way
    void paletteToggle();                           // a Super tap, SHELL_PALETTE toggle
    bool paletteUiCommand(const std::string &verb, const std::string &text);  // open|close|toggle: false without the popout
    bool paletteUiOpen() const;
    bool paletteUiClose();                          // the controller said close: false without the popout
    bool paletteUiTimer(const std::string &mode, const std::string &key);  // a `timer` pick: the clock's Timers
    void paletteUiRefresh();                        // the mirror changed
    void paletteKeyUp(uint32_t sym);
    bool paletteProcessExit(ms_handle process, int32_t status);
    bool skiaStartWasOpen_ = false;
    bool skiaCalWasOpen_ = false;            // it was open when the clock's press came (the press closed it)
    bool skiaMediaWasOpen_ = false;          // it was open when the media's press came (the press closed it)
    bool skiaBarOn_ = false;
    bool skiaBarParked_ = false;  // stopped while another account is on screen (roles/user_switch.cpp)
    ms_handle skiaClock_ = 0;
    int64_t skiaThemeStamp_ = -1;
    std::string skiaBarStash_;
    // The full bar's input, told to the shell (EVENT:SHELL_OPEN).
    std::string skiaPressKey_;
    uint32_t skiaPressButton_ = 0;
    bool skiaHeld_ = false, skiaStatusHover_ = false;
    bool skiaFlag_ = false;  // EVENT:SHELL_FLAG skia_bar said 1
    ms_handle skiaHoldTimer_ = 0;
    double skiaScroll_ = 0;

    // ---- services/ui_glue.cpp: the system's state over D-Bus (ui_service) ----
    // Runs while something draws it (the Skia bar); uiStatus_ is the last
    // snapshot, delivered on the compositor thread through an fd watch.
    // A connected shell takes the Skia bar's input (SHELL_CAPS compositor_input).
    bool shellTakesBarInput() const;
    void uiServiceStart();
    void uiServiceStop();
    std::string uiServiceCommand(std::string_view arg);
    std::unique_ptr<svc::UiService> uiService_;
    // Its session bus follows the account on screen (MPRIS: their players): the person's through
    // the switch helper (USERBUS), the compositor's own for itself. uiBusFor_: whose it has.
    void uiUserBusFollow();
    uint32_t uiBusFor_ = UINT32_MAX;
    ms_handle uiWatch_ = 0;
    svc::Status uiStatus_;
    Look look_;
    SplashPalette splash_;  // set_splash_palette: the overview's gradient
    std::map<std::string, WindowRule> rules_, pendingRules_;  // by app id
    bool lookSet_ = false;       // settings-v1 said something (stash it)
    bool lookRestored_ = false;  // a stashed look to push again on load
    bool rulesApplied_ = false;  // until the shell sends rules, the core's glass
    // ext-background-effect: effect object -> its surface; the blur the
    // client asked for, pending (until its commit) and current.
    std::map<ms_handle, ms_handle> effectSurface_;
    std::map<ms_handle, bool> blurPending_;
    std::set<ms_handle> blurCurrent_;
    // The region's rectangles (surface-local), pending and current: where
    // the window's glass is. Empty: the whole window (a region over all of
    // it, or more rectangles than the core takes boxes: their bounds).
    std::map<ms_handle, std::vector<ms_rect>> blurPendingBoxes_, blurBoxes_;
    // The glass's lens (`msg plugin lens`), once set (stashed).
    ms_lens_params lens_{14.f, 10.f, 2.2f, 0};
    bool lensSet_ = false;
    std::map<uint32_t, TileTree> tiles_;  // by workspace
    // Each extra output's one tiled desktop (roles/extra_outputs.cpp), by output id.
    std::map<uint32_t, TileTree> outTiles_;
    std::map<uint32_t, std::string> outNames_;   // the connector of each output id seen
    std::map<uint64_t, ms_rect> outFull_;       // floating windows in full screen on an extra monitor: their rects before
    std::map<uint64_t, std::string> outHome_;    // windows whose output went: its connector (back on replug)
    struct OutSymbol {
        ms_handle frame = 0, edge = 0;           // the monitor, its outline
        std::vector<ms_handle> tiles;            // its windows (extra outputs)
    };
    std::map<uint32_t, OutSymbol> outSymbols_;   // the overview's symbolic, by output id
    uint32_t outHover_ = 0;                      // the symbol a carried window is over
    uint32_t outLit_ = 0;                        // the symbol a drop just lit
    ms_handle outLitTimer_ = 0;
    std::map<uint32_t, OutPreview> outPreviews_;  // by output id, while zoomed out (roles/output_previews.cpp)
    uint32_t outPoint_ = 0;                      // the monitor pointed at there, nothing carried
    uint64_t outPointWin_ = 0;                   // ...and its window
    bool outPointShell_ = false;                 // the pointer is on a shell surface over the view (as last moved)
    ms_handle outShotTimer_ = 0, outRefreshTimer_ = 0;
    struct OutWall {                             // the wallpaper, small, for the previews
        std::string path = "\x01";               // none asked for yet
        std::vector<uint8_t> px;                 // RGBA, premultiplied; empty: the gradient
        int w = 0, h = 0;
        uint32_t serial = 0;
        std::thread thread;                      // decoding; `loaded` is its own until done
        std::atomic<bool> done{false};
        std::vector<uint8_t> loaded;
        int loadedW = 0, loadedH = 0;
    } outWall_;
    // The split resize handles on the active workspace (roles/split_handles.cpp).
    struct SplitHandles {
        uint32_t ws = 0;                  // where they are (0: none shown)
        std::vector<tiling::Handle> list; // as shown
        std::vector<ms_handle> hits, pills;  // per handle: the clear node that catches the gap, the pill
        int shown = -1;                   // the handle in list drawn lit (-1 none)
        bool hover = false;               // the pointer is on one: `at`
        tiling::Handle at;
        bool dragging = false;
        tiling::Handle grabbed;            // the one being dragged (its kind can change mid-drag)
        const char *cursor = "";          // the named cursor set ("" none)
    } split_;
    bool layoutInstant_ = false;  // layoutWorkspace() places without a curve (a divider following the pointer)
    Drag drag_;
    // The window that is landing, pressed again: picked up from where it is once the pointer moves.
    struct { uint64_t win = 0; std::pair<double, double> press{}; } again_;
    Overview ov_;
    bool ownsOverview_ = false;  // the core took MS_TAKE_OVERVIEW from us
    bool overviewRestored_ = false;
    StripGeometry strip_;
    int sentZoomed_ = -1;        // the zoomed-out view, as PiP last folded for
    std::map<uint64_t, std::shared_ptr<struct GlassGrowth>> growths_;
    std::map<uint64_t, WinMotion> motions_;     // windows changing shape
    std::map<uint64_t, CardHero> splashes_;     // launch splashes, by window
    std::map<ms_handle, WinClosing> closings_;  // by node
    std::map<uint64_t, MinTile> minTiles_;      // by window
    std::map<std::string, ms_rect> dockIcons_;  // SET_DOCK_ICON, by app id
    std::map<uint64_t, ms_rect> winIcons_;      // SET_DOCK_ICON, by window (a tile drag's hover)
    ms_rect homeIcon_{};                        // SET_HOME_ICON: the bar's home (the desktop's) icon
    std::map<uint64_t, ms_rect> layoutBoxes_;   // each window's last laid-out box (its item rect)
    std::set<uint64_t> seenMapped_, seenMinimized_;
    std::map<uint64_t, RestorePoint> restorePoints_;  // minimized windows (roles/tiling.cpp)
    std::map<uint64_t, RestorePoint> maximizeOrigins_;  // maximized or full screen: where it came from (roles/solo_workspaces.cpp)
    std::set<uint64_t> maximized_;                      // seen maximized or full screen
    std::set<uint64_t> tiledMapped_;  // tiled while mapped: never floated after (roles/tiling.cpp)
    std::set<uint64_t> minimizeInPlace_;        // dropped into the tray: no flight
    std::map<uint64_t, ms_handle> edgeCovers_;  // window -> its ring (policy/windows.cpp)
    ms_handle frame_[4] = {};                    // the display frame's casters (policy/display_frame.cpp)
    int frameW_ = 0, frameH_ = 0;
    std::map<uint64_t, Decoration> decorations_;  // SSD windows (roles/decoration.cpp)
    uint64_t barPressed_ = 0;            // the window whose bar's button is held down
    std::set<uint64_t> floatMaximized_;  // maximized out of no tile: placed by decorationMaximized()
    std::pair<uint64_t, uint64_t> lastBarClick_{};       // window, time (double click)
    std::set<uint64_t> pips_;              // PiP windows (roles/pip.cpp)
    std::map<uint64_t, ext::AppPlace> pipApps_;  // plugin apps' windows on the PiP layer (also in pips_)
    std::map<uint64_t, double> films_;           // the system's video player's windows, their shapes (also in pips_)
    uint64_t filmFull_ = 0, filmFocus_ = 0;      // the one that covers the screen, and who had the keyboard
    std::set<uint64_t> floatUser_;               // windows the person put in a floating container (also in pips_)
    std::set<uint64_t> onTopNatural_;            // auto-contained always-on-top windows that keep their own size (configure 0x0)
    std::map<uint64_t, bool> onTopSeen_;         // windows looked at for "always on top" -> put in one for it (onTopCheck)
    std::map<uint64_t, int> onTopTries_;         // looks that found nothing yet
    std::optional<std::set<std::string>> onTopNot_;  // apps whose window the person took back out (on-top-out.conf)
    struct AppMorph {
        ms_rect origin{}, box{};  // the button (screen) and the window's first box (screen)
        float radius = -1;        // the button's corners (< 0: the window's)
        bool pending = true;      // it hasn't mapped yet: it opens out of the button when it does
        bool opening = false;     // the box is growing (the reveal goes when it lands)
        ms_handle timer = 0;      // lands by then if the spring's tail is still going
        // Breaking out of the bar the button is on (a drop pulled out, flying, growing into the
        // window): the window's item driven by a hero sheet; null: the plain morph.
        std::unique_ptr<ui::hero::Sheet> sheet;
        bool water = false;  // islands mode: up out of water in place (shell_ui/bar/water.hpp)
        std::string motion = "bar";  // its opener's choice (ext::AppPlace::motion)
    };
    // Poured out of its button and back by the bar in force (ext::Host::pour); `closing`: the core's picture of it.
    bool appPour(const Window &w, const AppMorph &m, const ms_rect &box, ms_handle closing);
    std::map<ms_handle, std::unique_ptr<ui::hero::Sheet>> appMorphShut_;  // closing nodes drawn back into their bar
    // The bar's body (the bar, or the island) a button at `origin` (screen) is on.
    bool barAttachAt(const ms_rect &origin, ui::hero::Attach &out) const;
    // A bar hidden over a covering window, drawn out of its edge by a finger; its slide (BarView::slideFrame).
    void barTouchSync();
    bool barTouchDrag(const ms_gesture &g);
    void barSlideFrame();
    uint32_t barTouch_ = 0, barTouchSide_ = 0;  // the edges the core was told; the one the finger came from
    ui::hero::Spec appMorphSpec(const Window &w, const ms_rect &origin, float originRadius, const ms_rect &box, bool item) const;
    // The bar's glass (ui::hero::barGlass), what a drop out of it shows through; and whether window
    // `id` rides one now (restored out of the bar, or an app opening out of its bar button).
    uint32_t barDropGlass() const;
    bool ridesBarDrop(uint64_t id) const;
    std::map<uint64_t, AppMorph> appMorphs_;  // app windows started from a bar button
    std::set<uint64_t> pipFolded_;         // folded away for the overview
    std::set<uint64_t> pipUnfolding_;      // opening back out (reveal dropped when it lands)
    std::map<uint64_t, ms_rect> pipRects_; // where each is (screen)
    ms_rect pipSaved_{};                   // pip.conf
    uint64_t pipMove_ = 0;                 // being moved
    uint64_t pipResize_ = 0;               // being resized (from an edge)
    uint32_t pipResizeEdges_ = 0;          // xdg resize_edge bits
    ms_rect pipMoveFrom_{};
    std::pair<double, double> pipMovePress_{};
    std::set<std::string> iconsSent_;  // app ids whose icon the core has
    uint64_t iconsSentEpoch_ = 0;      // iconEpoch() they were sent at: a later one sends them again
    void iconsSentCheck();
    // Windows' own icons (onWindowIcon): window id -> {app id, file}; the app's is the last set
    std::map<uint64_t, std::pair<std::string, std::string>> ownIcons_;
    void ownIconFollow(uint64_t window, const std::string &appId);
    double pointerX_ = 0, pointerY_ = 0;  // output-local
    ms_rect minimizeDrop_{};              // the dock tray's open slot (SET_MINIMIZE_DROP)
    ms_handle pruneTimer_ = 0;          // after a reload's replay
    std::map<std::string, Hero> heroes_;
    std::map<ms_handle, std::string> heroTimers_;  // timer -> namespace
    bool windowsDirty_ = false;
    ms_handle windowsTimer_ = 0;
    int loads_ = 0;
    int primaryDark_ = -1;
    std::string darkAdoptedFor_;
    std::string deskBuiltFor_;    // "<uid>/<mirrored>": whose desktop is built  // "<uid>/<mirrored>": whose flag is on screen (roles/account_agent.cpp)  // the primary's light/dark while another account is on screen
    // Windows in the ping rotation (policy/heartbeat.cpp).
    struct Hang {
        bool hung = false, closePending = false, inFlight = false;
        int64_t lastCheckMs = 0;
    };
    std::map<uint64_t, Hang> hangs_;
    ms_handle heartbeatTimer_ = 0;
    // ui/hung_glue.cpp: a hung app's card on the critical overlay (quiet unless you're waiting on it).
    struct HungCard {
        std::shared_ptr<ui::NoticeContent> content;
        uint64_t card = 0;    // the overlay's id
        uint64_t window = 0;  // force quit's target
    };
    std::map<uint32_t, HungCard> hungCards_;  // by pid
    HungCard barAsk_;  // ui/bar_menu_glue.cpp: a plugin's menu picked what loses something: asked by us, never by the plugin
    std::string barAskName_;
    void barMenuAsk(uint64_t window, const std::string &name);
    // ui/session_glue.cpp: the accounts quick action's card (the shell's usersMenu): a pick list of
    // the accounts user switching knows (roles/user_switch.cpp), a pick switches.
    bool accountsMenu();
    void accountsPick(std::string action);
    std::shared_ptr<ui::NoticeContent> accountsContent_;
    uint64_t accountsCard_ = 0;
    // ui/shell_actions.cpp: the bar's status icons without a shell (scroll, hold, right click).
    bool statusKey(const std::string &key, bool left, bool held, bool right);
    void statusScroll(const std::string &key, int steps);
    void mediaStep(const char *kind, bool up);  // policy/keys.cpp
    // [Osd] from the account's TelemetryService.conf: the OSD's placement and the step curves.
    // At start, on an edit of the file and on a switch (appearanceApply); before, the old shell
    // sent them, and nothing did without it.
    void osdPrefsLoad();
    void mediaKeyStep(const char *kind, const char *action);  // one unclaimed step, by its curve
    void skiaControlOpen(const std::string &key, bool byKey = false);
    bool popoutByKey(const std::string &what);  // "control" | "notifications" | "shortcuts": opened for the keyboard, or shut  // ui/topbar_glue.cpp: the control sheet on that icon's tab
    // The privacy pill's click (PrivacyIndicator.qml expanded): a card listing who uses the camera,
    // the microphone and the screen; picking one raises its window. Click again to close it; it
    // follows the uses while open (privacyRebuild).
    void privacyShow();
    void privacyCardOpen();
    void privacyPick(std::string action);
    std::shared_ptr<ui::NoticeContent> privacyContent_;
    uint64_t privacyCard_ = 0;
    std::set<uint32_t> hungWaited_;           // Keep waiting: not asked again until it recovers
    void hungCardsSync();
    void hungCardAction(uint32_t pid, std::string action);
    void hungCardsStop();
    // ui/session_glue.cpp: the power menu and the session end on the critical overlay.
    struct SessionGroup {
        std::string key, appId, name, status;  // open closing closed prompting failed
        std::set<uint64_t> live, asked;
        bool hung = false;
    };
    struct SessionEnd {
        std::string phase = "idle", action = "logout";  // idle menu confirm closing blocked ending
        std::vector<SessionGroup> groups;
        int countdown = 30, uploads = 0;
        std::shared_ptr<ui::SessionEndContent> content;
        uint64_t card = 0;
        ms_handle tick = 0, closeTimeout = 0, endDelay = 0, soundCap = 0, sound = 0, command = 0;
        std::string dryRun;  // msg plugin session dryrun CMD (tests)
    } se_;
    bool sessionActive() const;
    bool sessionHoldsHung() const;  // the hung apps are in its rows: no cards of their own
    void sessionStop();
    void sessionShow();
    bool sessionMenu();
    bool sessionPowerKey();
    bool sessionRequest(const std::string &action);
    void sessionAction(const std::string &a);
    void sessionCancel();
    void sessionSync();
    void sessionSendClose(SessionGroup &g);
    void sessionConfirm();
    void sessionRetry();
    void sessionNow();
    void sessionExecute();
    void sessionRunCommand();
    bool sessionTimer(ms_handle t);
    bool sessionProcessExit(ms_handle p, int32_t status);
    std::string sessionMsg(std::string_view arg);
    // roles/user_switch.cpp
    std::vector<UserInfo> users_;               // the helper's last LIST
    std::map<uint32_t, std::string> userTokens_;  // each signed-in account's token, from the lock (never logged)
    bool rememberUsers_ = true, muteBackground_ = true, audioFocusStarted_ = false;
    std::map<uint32_t, ms_handle> userSockets_;  // uid -> their myshell-wm.sock listener
    std::set<uint32_t> userWayland_;             // uids whose Wayland socket the core accepts on
    std::map<uint32_t, UserState> userStates_;   // the accounts not on screen
    std::map<uint32_t, std::vector<std::pair<std::string, SavedRequest>>> userSettings_;
    std::map<ms_handle, uint32_t> objectUid_;    // protocol object -> its client's account
    bool offScreenGlass_ = false;                // layer-shadow of an account not on screen
    PendingSwitch sw_;
    std::thread helperThread_;
    std::shared_ptr<HelperJob> helperJob_;
    ms_handle helperPoll_ = 0;
    std::thread pinThread_;
    std::shared_ptr<PinJob> pinJob_;
    ms_handle pinPoll_ = 0;
};

}  // namespace stillwater::iface
