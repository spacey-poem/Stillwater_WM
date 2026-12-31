// The Skia top bar's place in the interface (shell_ui/bar/topbar.cpp): the world and
// the theme in, its canvas painted, its handles across a reload.
//
//   msg plugin skiabar [on|off]   toggles it; remembered in skia_bar.conf
//
// On, it lies a hair above the Qt bar's segments (the chrome slot). While
// the ui_service runs it draws the whole bar; with a shell that said
// SHELL_CAPS compositor_input it also takes the pointer and tells the
// shell what was clicked (EVENT:SHELL_OPEN), and the shell's TopBar draws
// no row (EVENT:SHELL_FLAG skia_bar): docs/canvas.md, "The full bar and
// its input". Otherwise the pointer reaches the Qt bar under it. Built
// without Skia (MYSHELL_SKIA_DIR not found), the command says so and
// nothing else changes.

#include "interface.hpp"

#include "ext/ext_host.hpp"
#include "styles/bar_style_registry.hpp"
#include "shell_ui/bar/tray_menu.hpp"
#include "util/account.hpp"
#include "util/config.hpp"
#include "util/icons.hpp"
#include "util/kbd_backlight.hpp"
#include "services/apps.hpp"
#include "services/launcher.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sstream>
#include <map>
#include <set>
#include <vector>

#ifdef MYSHELL_HAVE_SKIA
#include "ui/bar_theme.hpp"
#include "shell_ui/prompts/builtin_display_osd.hpp"
#include "shell_ui/prompts/agent_pill.hpp"
#include "shell_ui/prompts/modifier_hint.hpp"
#include "shell_ui/launcher/switcher_ui.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/popouts/media_popout.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/base/hero.hpp"
#include "shell_ui/bar/menu_pill.hpp"
#include "services/desktop_files.hpp"
#include "shell_ui/popouts/widgets_popout.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/sidebar.hpp"
#include "shell_ui/bar/topbar.hpp"
#include "shell_ui/bar/water.hpp"
#include "shell_ui/bar/shortcut_menu.hpp"
#include "shell_ui/prompts/notify_ui.hpp"
#include "shell_ui/base/window_frame.hpp"

namespace {
// The button it grows out of: the bar key's rect and corners.
stillwater::ui::hero::Launch launchFrom(const stillwater::ui::BarView *bar, const std::string &key) {
    return bar ? bar->launch(key) : stillwater::ui::hero::Launch{};
}
}  // namespace
#endif

namespace {
std::string pctDecode(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            o += char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}
// encodeURIComponent's: what decodeURIComponent takes back (no spaces, commas or semicolons left).
std::string pctEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}
std::vector<std::string> splitOn(const std::string &s, char sep) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i <= s.size()) {
        const size_t j = s.find(sep, i);
        v.push_back(s.substr(i, j == std::string::npos ? std::string::npos : j - i));
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return v;
}
// timers: id,key,name,icon,value,valueLabel,restoreLabel,startMs,endMs,scheduleId
// catalog: key,name,category,icon,description,options(value:label|...),current,currentLabel,suggested,timerId
}  // namespace

namespace stillwater::iface {

namespace {
// QSettings("MyShell", "TelemetryService"): the dock's pins (Dock/pinnedApps)
// and the launcher's quick access (Launcher/quickPins), as the shell's
// AppManager keeps them: a comma-separated list per key, ids ending in
// ".desktop" (dropped here: the icon key is the app id).
struct ShellPins {
    std::vector<std::string> dock, quick;
    // TopBar/quickPins: the quick actions pinned to the bar (QuickActions.js
    // ids), a JSON array in a string; TopBar.qml's default until set.
    std::vector<std::string> barActions{"settings", "clipboard"};
    std::map<std::string, std::string> statusModes;  // TopBar/statusIcon_<id>: always | needed | hidden
    int warmthK = 6500;    // Color/temperatureK
    int dockIconSize = 0;  // Dock/iconSize (Settings > Desktop > Dock > Icon size); 0: unset
};
// The strings of a JSON array of strings as QSettings keeps it
// ("[\\"a\\",\\"b\\"]"): the escapes dropped, each quoted string
// between the brackets.
std::vector<std::string> jsonStrings(const std::string &v) {
    std::string t;
    for (char c : v)
        if (c != '\\') t += c;
    std::vector<std::string> out;
    const size_t a = t.find('['), b = t.rfind(']');
    if (a == std::string::npos || b == std::string::npos || b < a) return out;
    t = t.substr(a + 1, b - a - 1);
    for (size_t i = 0; (i = t.find('"', i)) != std::string::npos;) {
        const size_t j = t.find('"', i + 1);
        if (j == std::string::npos) break;
        out.push_back(t.substr(i + 1, j - i - 1));
        i = j + 1;
    }
    return out;
}
std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '"' || s.back() == '\r')) s.pop_back();
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '"')) ++b;
    return s.substr(b);
}
std::vector<std::string> splitIds(const std::string &v) {
    std::vector<std::string> out;
    if (trim(v) == "@Invalid()") return out;  // QSettings' empty list
    size_t at = 0;
    while (at <= v.size()) {
        const size_t comma = std::min(v.find(',', at), v.size());
        std::string id = trim(v.substr(at, comma - at));
        if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
        if (!id.empty()) out.push_back(id);
        at = comma + 1;
    }
    return out;
}
std::string shellSettingsPath() {
    return stillwater::account::configHome() + "/MyShell/TelemetryService.conf";
}
ShellPins readShellPins() {
    ShellPins p;
    std::ifstream in(shellSettingsPath());
    std::string line, group;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] == '[') {
            group = line.substr(1, line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        if (group == "Dock" && key == "pinnedApps") p.dock = splitIds(line.substr(eq + 1));
        else if (group == "Dock" && key == "iconSize") p.dockIconSize = std::atoi(line.substr(eq + 1).c_str());
        else if (group == "Launcher" && key == "quickPins") p.quick = splitIds(line.substr(eq + 1));
        else if (group == "TopBar" && key == "quickPins") p.barActions = jsonStrings(line.substr(eq + 1));
        else if (group == "TopBar" && key.rfind("statusIcon_", 0) == 0) p.statusModes[key.substr(11)] = trim(line.substr(eq + 1));
        else if (group == "Color" && key == "temperatureK") p.warmthK = std::atoi(line.substr(eq + 1).c_str());
    }
    return p;
}
int64_t fileStamp(const std::string &path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}
std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The bar's keys that open the Control menu.
[[maybe_unused]] bool controlKey(const std::string &key) {
    if (key == "square") return true;
    if (key.rfind("status:", 0) != 0) return false;
    for (const char *k : {"audio", "wifi", "bluetooth", "battery", "tailscale", "display"})
        if (key.compare(7, std::string::npos, k) == 0) return true;
    return false;
}

bool skiaBarConfigured() {
    // The session left the old shell out (data/myshell-core-session): the Skia bar is the only one.
    if (const char *n = std::getenv("MYSHELL_NO_SHELL"); n && *n == '1') return true;
    std::ifstream in(accountConfigPath("skia_bar.conf"));
    std::string word;
    return in >> word && (word == "on" || word == "1");
}
}  // namespace

bool Interface::shellPresent() const {
    for (auto &[conn, c] : clients_)
        if (c.role == "shell" && c.uid == ownerUid()) return true;
    return false;
}

bool Interface::shellTakesBarInput() const {
    // Only the account on screen: the others' shells are parked and draw nothing.
    for (auto &[conn, c] : clients_)
        if (c.compositorInput && c.uid == ownerUid()) return true;
    return false;
}

#ifdef MYSHELL_HAVE_SKIA

namespace {
// What the status icons need beyond the ui_service: the shell's supervised
// components (the plugin's own supervisor) and how many icons the Qt bar
// shows (qtCount: no longer used for anything; Intelligence is not inferred any more).
struct StatusExtras {
    std::vector<std::string> unhealthy;
    bool failed = false;
    int qtCount = -1;  // -1: no Qt status segment
    size_t overlayHidden = 0;   // overlay cards waiting in the bar (ui/overlay_glue.cpp)
    bool overlayUrgent = false; // one of them is destructive
    bool camera = false, microphone = false, screen = false;  // the privacy monitor's (ipc/shell_bus_glue.cpp)
};

// StatusIcons.qml's icons in its order (Health, Intelligence, Sound, Wi-Fi,
// Tailscale, Bluetooth, Battery), each by its file's rules (HealthStatus,
// IntelStatus, AudioStatus, WifiStatus, TailscaleStatus, BluetoothStatus,
// BatteryStatus.qml).
std::vector<ui::BarStatus> statusIcons(const svc::Status &s, const StatusExtras &x, const ui::Theme &t) {
    std::vector<ui::BarStatus> out;
    // The critical overlay's hidden cards, first: click to bring them back (status:overlay).
    if (x.overlayHidden > 0) {
        const ui::Rgba c = x.overlayUrgent ? t.error() : t.role("tertiary");
        // The count as a corner badge (a glyph: counter_1..9, then 9+).
        const std::string count = x.overlayHidden > 9 ? "filter_9_plus" : "counter_" + std::to_string(x.overlayHidden);
        out.push_back(ui::BarStatus{"overlay", "notification_important", count, "", c, c, t.role("colorOnSurface")});
    }
    const ui::Rgba on = t.role("colorOnSurface"), tertiary = t.role("tertiary");
    // Something is using the camera, the microphone or the screen: PrivacyIndicator.qml's pill,
    // one glyph per kind in use, as one button among the status icons (click: who's using what).
    if (x.camera || x.microphone || x.screen) {
        ui::BarStatus p{"privacy", "", "", "", t.onPrivacyAccent(), on, on};
        if (x.camera) p.glyphs.push_back("videocam");
        if (x.microphone) p.glyphs.push_back("mic");
        if (x.screen) p.glyphs.push_back("screen_record");
        p.icon = p.glyphs.front();
        p.pill = t.privacyAccent();
        p.telemetry = "on=1";  // that the indicator shows, not which device: when a call is on is activity
        out.push_back(std::move(p));
    }
    if (!x.unhealthy.empty()) {
        ui::BarStatus h{"health", "warning", "", "", x.failed ? t.error() : tertiary, tertiary, on};
        if (!x.failed) h.badge = "restart_alt";
        h.telemetry = std::string("failed=") + (x.failed ? "1" : "0");
        out.push_back(h);
    }
    // Sound: always there (muted while there's no server).
    {
        const svc::Audio &a = s.audio;
        const bool muted = !a.present || a.outMuted;
        const char *devIcon = a.outKind == "headphones" ? "headphones"
                            : a.outKind == "laptop" ? "computer_sound"
                            : a.outKind == "hdmi" ? "tv"
                            : "speaker";
        ui::BarStatus w{"audio", devIcon, "", "", on, on, on};
        w.badge = muted ? "volume_off" : a.outVolume == 0 ? "volume_mute" : a.outVolume < 50 ? "volume_down" : "volume_up";
        w.badgeColor = muted ? t.muted() : a.outVolume > 85 ? t.error() : a.outVolume > 65 ? t.warning() : on;
        if (a.outBluetooth) w.badgeLeft = "bluetooth";
        w.telemetry = "volume=" + std::to_string(a.present ? a.outVolume : 0) + " muted=" + (muted ? "1" : "0") + " output=" + devIcon +
                      " bluetooth=" + (a.outBluetooth ? "1" : "0");
        out.push_back(w);
    }
    // The network: always there. The link the default route takes: the wired one (Ethernet, USB
    // tethering) as "lan", else Wi-Fi by its signal (crossed while off or unknown). A link up
    // with no internet behind it (the minute-by-minute check: svc::Network::internet) carries
    // a crossed globe; a sign-in page, the warning mark.
    {
        const svc::Network &n = s.network;
        ui::BarStatus w{"wifi", "", "", "", on, t.error(), on};
        const bool noInternet = n.internet == 1 || n.internet == 3;
        if (n.present && n.wiredPrimary) {
            w.icon = "lan";
            w.badge = n.internet == 2 ? "priority_high" : noInternet ? "public_off" : "";
            if (n.internet == 2) w.badgeColor = t.warning();
        } else {
            const int strength = n.wifiConnected ? n.strength : 0;
            w.icon = !n.present || !n.wifiEnabled ? "wifi_off" : strength >= 67 ? "wifi" : strength >= 34 ? "wifi_2_bar" : "wifi_1_bar";
            if (n.present && n.wifiEnabled)
                w.badge = n.connecting ? "sync" : !n.failedSsid.empty() ? "close" : n.portal ? "priority_high" : !n.wifiConnected ? "close"
                        : noInternet ? "public_off" : "";
            if (n.connecting || n.portal) w.badgeColor = t.warning();
        }
        {
            const bool wired = n.present && n.wiredPrimary;
            const std::string internet = n.internet == 2 || n.portal ? "portal" : noInternet ? "none" : "yes";
            w.telemetry = std::string("link=") + (wired ? "wired" : !n.present || !n.wifiEnabled ? "off" : n.wifiConnected ? "wifi" : "none") +
                          " strength=" + std::to_string(!wired && n.wifiConnected ? n.strength : 0) + " connecting=" + (n.connecting ? "1" : "0") +
                          " internet=" + internet;
        }
        out.push_back(w);
    }
    if (s.tailscale.available) {
        ui::BarStatus w{"tailscale", "", "", "", on, on, on};
        w.dots = true;
        w.faceOpacity = s.tailscale.state == "Running" ? 1.f : 0.4f;
        w.telemetry = std::string("running=") + (s.tailscale.state == "Running" ? "1" : "0");
        out.push_back(w);
    }
    if (const svc::Bluetooth &b = s.bluetooth; b.available) {
        ui::BarStatus w{"bluetooth", "", "", "", on, on, on};
        w.icon = !b.powered ? "bluetooth_disabled" : b.connected > 0 ? "bluetooth_connected" : "bluetooth";
        w.telemetry = std::string("powered=") + (b.powered ? "1" : "0") + " connected=" + std::to_string(b.connected);
        out.push_back(w);
    }
    if (const svc::Battery &b = s.battery; b.present) {
        ui::BarStatus w{"battery", "", "", "", on, on, on};
        w.icon = b.percent >= 95 ? "battery_android_full"
                                 : "battery_android_" + std::to_string(std::clamp(b.percent * 7 / 95, 0, 6));
        if (b.percent <= 15 && !b.plugged) w.color = t.error();
        if (b.plugged) w.badge = "electric_bolt", w.badgeColor = b.charging ? t.charging() : t.muted();
        if (b.profile == "power-saver") w.badgeLeft = "eco", w.badgeLeftColor = t.charging();
        else if (b.profile == "performance") w.badgeLeft = "rocket_launch", w.badgeLeftColor = t.warning();
        // The glyph's 7 steps, not the percent (an exact level and its changes fingerprint a machine).
        w.telemetry = "level=" + std::to_string(b.percent >= 95 ? 6 : std::clamp(b.percent * 7 / 95, 0, 6)) + " plugged=" + (b.plugged ? "1" : "0") + " charging=" + (b.charging ? "1" : "0") +
                      " profile=" + (b.profile.empty() ? std::string("balanced") : b.profile);
        out.push_back(w);
    }
    // No Intelligence icon: it is telemetry-service's own state, which the plugin can't read. It
    // used to be inferred from the Qt bar having one icon more than these, which went wrong as
    // soon as the two bars' health rules differed.
    return out;
}

// QuickActions.js: an action's glyph ("" if no such action).
std::string quickGlyph(const std::string &id) {
    static const std::map<std::string, std::string> icons = {
        {"settings", "settings"},      {"clipboard", "content_paste"}, {"screenshot", "screenshot_region"},
        {"notifications", "notifications"}, {"overview", "grid_view"},
        {"widgets", "folder"},         {"shelf", "folder"}, {"accounts", "switch_account"}, {"power", "power_settings_new"}, {"keyboard", "keyboard"}, {"rotation", "screen_rotation"},
    };
    auto it = icons.find(id);
    return it == icons.end() ? "" : it->second;
}

}  // namespace

void Interface::skiaIconsChanged() {
    if (skiaBar_) skiaBar_->iconsChanged();
    skiaBarSync();
}

void Interface::skiaBarStart() {
    dndOn_ = host.dndActive();
    if (!skiaBarOn_ && !skiaBarConfigured()) return;
    // The compositor's own account (the greeter) has no bar: the first person to sign in gets it.
    if (greeterMode() && ownerUid() == primaryUid()) {
        skiaBarParked_ = true;
        return;
    }
    // Another account on screen with no agent keeps its shell's own (QML) bars: this process
    // can't read its files. With an agent the bar draws from its mirror (roles/account_agent.cpp).
    if (ownerUid() != primaryUid() && !agentReady(ownerUid())) {
        skiaBarParked_ = true;
        skiaBarOn_ = false;
        return;
    }
    skiaBarOn_ = true;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!skiaBar_) skiaBarMake();  // glue/bar_part_glue.cpp
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    if (!skiaStart_) {
        skiaStart_ = new ui::StartPanel(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
        skiaStart_->setHandler([this](const ui::StartAction &a) { shellAct(a); });
    }
    paletteEnsure();
    if (!skiaPalette_) {
        skiaPalette_ = new ui::CommandPalette(host, *gpu_, *palette_, *paletteModel_, [](const std::string &key) { return iconPathFor(key); });
        // What it decides goes to the shell (EVENT:SHELL_OPEN palette ...); the clipboard is
        // wl-copy / wl-paste, as the scratchpad's.
        skiaPalette_->setAfterInput([this] { palettePump(); });
        // The timer card: its verbs go to myshell-settingsd (ipc/timers.cpp); the palette is done after.
        skiaPalette_->setTimerAction([this](const std::string &verb, const std::string &args) {
            timersAct(verb, args);
            paletteUiClose();
        });
        skiaPalette_->setClipboard(
            [this](const std::string &text) { clipboard_.copyText(text, "stillwater.palette"); },
            [this] {
                if (palettePaste_) return;
                const char *rt = std::getenv("XDG_RUNTIME_DIR");
                const std::string path = std::string(rt && *rt ? rt : "/tmp") + "/myshell-palette-" + std::to_string(getpid()) + "-paste";
                palettePaste_ = pasteInto(path, "palette-paste");
            });
    }
    if (!skiaControl_) {
        skiaControl_ = new ui::ControlPopout(host, *gpu_);
        skiaControl_->setHandler([this](const ui::ControlAction &a) { controlAct(a); });
    }
    shortcutsEnsure();
    iconMenuEnsure();
    if (!skiaCal_) {
        skiaCal_ = new ui::CalendarPopout(host, *gpu_);
        skiaCal_->setHandler([this](const ui::PopoutAction &a) {
            if (a.kind == "timer") {
                // Settings timers are the plugin's (ipc/timers.cpp).
                timersAct(a.bus, a.title);
            }
        });
    }
    if (!skiaTrayMenu_) {
        skiaTrayMenu_ = new ui::TrayMenu(host, *gpu_);
        skiaTrayMenu_->setHandler([this](const ui::TrayMenuAction &a) {
            if (!trayMenuBus_) return;
            switch (a.kind) {
            case ui::TrayMenuAction::AboutToShow: trayMenuBus_->aboutToShow(a.id); break;
            case ui::TrayMenuAction::Opened: trayMenuBus_->opened(a.id); break;
            case ui::TrayMenuAction::Closed:
                trayMenuBus_->closed(a.id);
                trayMenuBus_->target("", "");
                break;
            case ui::TrayMenuAction::Left: trayMenuBus_->closed(a.id); break;
            case ui::TrayMenuAction::Activate: trayMenuBus_->activate(a.id); break;
            }
        });
    }
    stripMenuStart();
#ifdef MYSHELL_HAVE_SDBUS
    trayStore_.load();
    if (!sniWatcher_) {
        auto w = std::make_unique<svc::SniWatcher>();
        if (w->start()) {
            sniWatch_ = host.fdWatch(w->fd());
            if (sniWatch_) sniWatcher_ = std::move(w);
            else host.error("sni: this core can't watch fds; no tray icons");
        }
    }
    if (!trayMenuBus_) {
        auto bus = std::make_unique<svc::DbusMenu>();
        if (bus->start()) {
            trayMenuWatch_ = host.fdWatch(bus->fd());
            if (trayMenuWatch_) trayMenuBus_ = std::move(bus);
        }
    }
#endif
    if (!skiaMedia_) {
        skiaMedia_ = new ui::MediaPopout(host, *gpu_);
        skiaMedia_->setHandler([this](const ui::PopoutAction &a) {
            if (a.kind == "switch") {
                if (showPlayer(a.pid, a.title)) skiaMedia_->close();
                return;
            }
            if (a.kind == "follow") return spatialPlayerToggle(a.bus);
            if (!uiService_) return;
            svc::Command c;
            c.target = a.bus;
            c.value = a.value;
            if (a.kind == "play") c.kind = svc::Command::MediaPlayPause;
            else if (a.kind == "next") c.kind = svc::Command::MediaNext;
            else if (a.kind == "previous") c.kind = svc::Command::MediaPrevious;
            else if (a.kind == "seek") c.kind = svc::Command::MediaSeek;
            else if (a.kind == "goto") c.kind = svc::Command::MediaGoTo, c.text = a.title;
            else return;
            uiService_->send(c);
        });
    }
    if (!skiaWidgets_) {
        skiaWidgets_ = new ui::WidgetsPopout(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
        skiaWidgets_->setDnd(&dnd());
        // Out of its button and back by the bar in force's popoutMotion, as the bar's own popouts are.
        skiaWidgets_->pours = [this, w = skiaWidgets_](bool opening) {
            if (!ext_ || skiaWidgets_ != w || !ui::frame::hasOrigin(w->launch())) return false;
            ext::PourSource s;
            s.origin = w->launch().origin, s.key = w->launch().key;
            s.radius = w->radius(), s.z = w->z(), s.glass = w->glass();
            if (opening) {
                s.box = [this, w] { return skiaWidgets_ == w ? w->box() : ms_rect{}; };
                s.picture = [this, w]() -> sk_sp<SkPicture> { return skiaWidgets_ == w ? w->picture() : nullptr; };
                s.glassOf = [this, w] { return skiaWidgets_ == w ? w->glass() : 0u; };
                s.there = [this, w] { return skiaWidgets_ == w && w->isOpen() && w->canvas(); };
                s.landed = [this, w] {
                    if (skiaWidgets_ == w) w->landed();
                };
            } else {
                if (!w->lastPicture()) return false;
                s.box = [b = w->box()] { return b; };
                s.picture = [last = w->lastPicture()] { return last; };
            }
            return ext_->pour(uint64_t(1) << 61, s, opening);
        };
        skiaWidgets_->setAppResolver([this](const std::string &id, std::string &name, std::string &icon) {
            if (id.empty()) { name = "Desktop"; icon = "user-desktop"; return; }
            // Copies our own tools made (parts/clipboard_part.cpp names them).
            static const std::map<std::string, std::pair<const char *, const char *>> own = {
                {"stillwater.screenshot", {"Screenshot", "applets-screenshooter"}},
                {"stillwater.scratchpad", {"Scratchpad", "accessories-text-editor"}},
                {"stillwater.palette", {"Command palette", "system-search"}},
                {"stillwater.control", {"Control center", "preferences-system"}},
            };
            if (auto it = own.find(id); it != own.end()) {
                name = it->second.first;
                icon = it->second.second;
                return;
            }
            name = id;
            icon = id;
            if (apps_) {
                if (auto cat = apps_->get()) {
                    if (const svc::AppEntry *e = cat->findLoose(id)) {
                        if (!e->name.empty()) name = e->name;
                        if (!e->iconName.empty()) icon = e->iconName;
                    }
                }
            }
        });
        skiaWidgets_->setHandler([this](const std::string &verb, const std::string &arg1, const std::string &arg2) {
            auto quote = [](const std::string &s) {
                std::string o = "'";
                for (char c : s) o += (c == '\'') ? "'\\''" : std::string(1, c);
                return o + "'";
            };
            auto urlPath = [](std::string u) {
                if (u.rfind("file://", 0) != 0) return u;
                u = u.substr(7);
                std::string out;
                for (size_t i = 0; i < u.size(); ++i) {
                    if (u[i] == '%' && i + 2 < u.size() &&
                        std::isxdigit(static_cast<unsigned char>(u[i + 1])) &&
                        std::isxdigit(static_cast<unsigned char>(u[i + 2]))) {
                        out += char(std::strtol(u.substr(i + 1, 2).c_str(), nullptr, 16));
                        i += 2;
                    } else {
                        out += u[i];
                    }
                }
                return out;
            };
            // Entries copied back from the history (the popout has put them first already).
            if (verb == "copy") {
                std::vector<Host::DndItem> items = {
                    {"text/plain;charset=utf-8", arg1},
                    {"text/plain", arg1},
                    {"UTF8_STRING", arg1},
                };
                if (!arg2.empty()) items.push_back({"text/html", arg2});
                clipboard_.copy(items, {});
            } else if (verb == "copy-files") {
                std::string uriList, gnomeFiles = "copy", plainPaths;
                std::istringstream ss(arg1);
                for (std::string line; std::getline(ss, line);) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (line.empty()) continue;
                    uriList += line + "\r\n";
                    gnomeFiles += "\n" + line;
                    if (!plainPaths.empty()) plainPaths += '\n';
                    plainPaths += urlPath(line);
                }
                clipboard_.copy({{"text/uri-list", uriList},
                               {"x-special/gnome-copied-files", gnomeFiles},
                               {"text/plain;charset=utf-8", plainPaths},
                               {"text/plain", plainPaths}},
                              {});
            } else if (verb == "copy-image") {
                // arg2: its MIME type (the history keeps JPEG, WebP, ... as they came).
                if (std::ifstream in(arg1, std::ios::binary); in) {
                    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    if (!bytes.empty()) clipboard_.copy({{arg2.empty() ? std::string("image/png") : arg2, std::move(bytes)}}, {});
                }
            } else if (verb == "open") {
                host.processSpawn("xdg-open " + quote(arg1), "file-open");
            } else if (verb == "reveal") {
                host.processSpawn(svc::fileRevealCommand(arg1), "file-reveal");
            } else if (verb == "shelf-add") {
                if (desktopFiles_) desktopFiles_->shelfAdd(arg1, {arg2});
            } else if (verb == "shelf-remove") {
                if (desktopFiles_) desktopFiles_->shelfRemove(arg1);
            }
        });
    }
    shotStart();
    notifyStart();
    overlayStart();
    polkitStart();
    skiaMenuStart();
    if (!modHint_) modHint_ = new ui::ModifierHint(host, *gpu_);
    if (!agentPill_) agentPill_ = new ui::AgentPill(host, *gpu_, [this](ui::AgentPill::Pressed p) { webAgentPillPressed(p == ui::AgentPill::Cross); });
    if (!speechPill_) speechPill_ = new ui::AgentPill(host, *gpu_, [this](ui::AgentPill::Pressed) { speechStop(); });
    if (!skiaSwitcher_) {
        skiaSwitcher_ = new ui::SwitcherUi(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
        skiaSwitcher_->setSelectHandler([this](int idx) { switcherSelect(idx); });
    }
    if (!skiaBuiltinOsd_) {
        skiaBuiltinOsd_ = new ui::BuiltinDisplayOsd(host, *gpu_);
        // Its placement and the preview are the shell's (osdManager): ask for them again (a reload
        // forgot them; the shell answers with SHELL_OSD place / preview).
        broadcast("EVENT:SHELL_OPEN osd sync");
    }
    if (!skiaClock_) skiaClock_ = host.timerStart(ui::TopBar::msToNextMinute(), false);
    skiaThemeStamp_ = -1;  // read it now
    uiServiceStart();      // the status icons' state
    skiaFlag_ = false;  // said again by the sync (a reload's new version too)
    builtinOsdFlag_ = false;
    paletteFlag_ = false;
    skiaBarSync();
}

// The water reveal's stage (shell_ui/bar/water.hpp): there while Skia is, on a core with compose canvases.
// Only the popouts beside the islands ask it for anything (frame::sheetSpec / cardSpec).
void Interface::waterSync(const ui::Theme &theme) {
    if (!water_ && gpu_ && host.canCanvasCompose()) {
        water_ = new ui::water::Stage(host, *gpu_);
        ui::hero::setWater(water_);
    }
    // Popouts come out with a bar that is away, or wait for one the core moves and open where it is once it's out.
    ui::hero::setGate({[this](const std::string &key) { return !skiaBar_ || skiaBar_->out(key); },
                          [this](float &dx, float &dy) { return skiaBar_ && skiaBar_->slid(dx, dy); }, [this] { skiaBarSync(); }});
    // The core's popout glass: a gaussian of radius * 2^passes / 4 texels at half resolution.
    if (water_) water_->glassOf([this, theme](const ms_rect &box) { return popoutGlass(theme, box); });
    if (water_) water_->configure(theme, float(appearanceLast_.blurRadius) * float(1 << std::clamp(appearanceLast_.blurPasses, 1, 6)) * 0.5f, look_.shadow);
}

void Interface::waterStop() {
    ui::hero::setWater(nullptr);
    ui::hero::setGate({});
    delete water_;
    water_ = nullptr;
}

void Interface::skiaBarStop() {
    skiaBarOn_ = false;
    waterStop();
    skiaMenuStop();
    delete skiaBuiltinOsd_;
    skiaBuiltinOsd_ = nullptr;
    osk_.stop();
    rotationMenu_.reset();
    host.screenInset(0, 0, 0, 0);  // (nobody may be there to draw in it)
    delete modHint_;
    modHint_ = nullptr;
    delete agentPill_;
    agentPill_ = nullptr;
    delete speechPill_;
    speechPill_ = nullptr;
    delete skiaSwitcher_;
    skiaSwitcher_ = nullptr;
    if (builtinOsdFlag_) broadcast("EVENT:SHELL_FLAG skia_builtin_osd 0");  // the shell's own OSD again
    builtinOsdFlag_ = false;
    delete skiaWidgets_;
    skiaWidgets_ = nullptr;
    shotStop();
    polkitStop();
    overlayStop();
    notifyStop();
    if (widgetsFlag_) broadcast("EVENT:SHELL_FLAG skia_widgets 0");
    widgetsFlag_ = false;
    delete skiaControl_;
    skiaControl_ = nullptr;
    delete shortcutsUi_;
    shortcutsUi_ = nullptr;
    delete iconMenu_;
    iconMenu_ = nullptr;
    mediaLine_.stop();
    if (recordTimer_) host.timerCancel(recordTimer_);
    recordTimer_ = 0;
    delete skiaCal_;
    skiaCal_ = nullptr;
    delete skiaTrayMenu_;
    skiaTrayMenu_ = nullptr;
    stripMenuStop();
#ifdef MYSHELL_HAVE_SDBUS
    if (sniWatch_) host.fdUnwatch(sniWatch_);
    sniWatch_ = 0;
    sniWatcher_.reset();
    if (trayMenuWatch_) host.fdUnwatch(trayMenuWatch_);
    trayMenuWatch_ = 0;
    trayMenuBus_.reset();
#endif
    sniItems_.clear();
    delete skiaMedia_;
    skiaMedia_ = nullptr;
    delete skiaStart_;
    skiaStart_ = nullptr;
    delete skiaPalette_;
    skiaPalette_ = nullptr;
    if (paletteFlag_) broadcast("EVENT:SHELL_FLAG skia_palette 0");  // the shell's own palette again
    paletteFlag_ = false;
    apps_.reset();
    skiaBar_.drop();
    barDropSync();
    if (skiaClock_) host.timerCancel(skiaClock_);
    skiaClock_ = 0;
    uiServiceStop();
    if (skiaFlag_) broadcast("EVENT:SHELL_FLAG skia_bar 0");
    skiaFlag_ = false;
}

bool Interface::gestureSliding() const {
    if (gestureActive_ || swipe_.active) return true;
    if (drag_.phase == Drag::Dragging) return true;
    if (skiaStart_ && skiaStart_->isScrubbing()) return true;
    return false;
}

void Interface::skiaBarSync() {
    paletteAtspiSettle();  // the palette may just have closed, whichever way
    if (!skiaBar_) return;
    static ui::Theme theme;
    static ShellPins pins;
    static int64_t pinsStamp = -1;
    if (const int64_t stamp = ui::themeStamp(); stamp != skiaThemeStamp_) {
        skiaThemeStamp_ = stamp;
        ui::Theme t;
        if (ui::loadTheme(t)) theme = t;
    }
    if (const int64_t stamp = fileStamp(shellSettingsPath()); stamp != pinsStamp) {
        pinsStamp = stamp;
        pins = readShellPins();
        warmthK_ = pins.warmthK > 0 ? pins.warmthK : 6500;
    }
    // The quick actions shown: a plugin's shortcut only while its plugin is on (each sync: a plugin
    // coming or going syncs the bar).
    const std::vector<std::string> shown = shownBarActions(pins.barActions);
    // Their icons for the core's ICON nodes, once per app (as windows' are).
    iconsSentCheck();
    auto iconFor = [&](const std::string &id) {
        if (!iconsSent_.count(id))
            if (const std::string path = iconPathFor(id); !path.empty()) host.appIcon(id, path), iconsSent_.insert(id);
    };
    ui::BarModel m;
    m.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    m.width = world.output.rect.w;
    m.height = world.output.rect.h;
    m.dockWidth = float(effectiveDockWidth());  // whole logical px: the join line its sheets meet exactly
    m.inset = 4;  // Theme.windowInset / 2: the sidebar's gap from the screen's edge
    m.bar = sideBarStyle();
    m.dockIcon = bottomBarLayout() ? 26.f : islandsLayout() ? float(settings_.islandIcon) : float(std::clamp(pins.dockIconSize, 0, 64));
    m.edge = sideBarEdge();
    const float popoutZ = heights_.zFor(2.f);  // the set popout height (Theme.heightPopout)
    m.z = popoutZ;  // the bar and the islands are popout-level items
    // The bar, the islands, the sheets hanging from them and the connector (hero drop) are all
    // popout-level items: one height, one draw slot, so no shadow of one darkens another.
    if (look_.windowRadius > 0) m.windowRadius = look_.windowRadius;
    m.homeActive = world.workspaces.active == 0;
    if (freeMode()) {  // roles/floating.cpp
        const uint32_t ws = world.workspaces.active;
        m.arrange = floatsOn(ws) || (!arrangeable(ws) && startsFloating()) ? ui::BarModel::Floating : ui::BarModel::Tiled;
        m.arrangeFixed = !arrangeable(ws);
    }
    // The Qt bar's segments, as their glass shapes say: where they are, a
    // panel out of one (its shape grows past the bar), how many status
    // icons it shows.
    float statusLeft = 1e9f, quickLeft = 1e9f;
    StatusExtras extras;
    extras.overlayHidden = overlayHidden(&extras.overlayUrgent);
    for (auto &[h, l] : world.layers) {
        if (l.nameSpace.rfind("myshell-topbar-", 0) != 0) continue;
        auto g = glass_.find(l.nameSpace);
        if (g == glass_.end() || !g->second.hasShape) continue;
        const auto &shape = g->second.shape;
        const float x0 = float(l.rect.x + shape.x);
        const bool open = shape.h > 40;  // the bar is 34
        if (l.nameSpace == "myshell-topbar-status") {
            statusLeft = x0;
            extras.qtCount = int(std::lround((shape.w - 16) / 32.0));
        } else if (l.nameSpace == "myshell-topbar-quick") {
            quickLeft = x0;
            m.quickOpen = open;
        } else if (l.nameSpace == "myshell-topbar-left") {
            m.startOpen = open;
        }
    }
    if (skiaStart_) {
        if (skiaStart_->isOpen()) m.startOpen = true;
        if (skiaStart_->isScrubbing()) m.startProgress = skiaStart_->progress();
    }
    if (skiaControl_ && skiaControl_->isOpen()) {
        m.quickOpen = true;
        if (skiaControl_->tab() != "overview") m.statusOpen = skiaControl_->tab();
    }
    // The same popouts, drawn by the bar's plugin (glue/system_glue.cpp).
    const std::string extPopout = ext_ ? ext_->barPopout() : std::string();
    if (extPopout.rfind("control:", 0) == 0) {
        m.quickOpen = true;
        if (extPopout != "control:overview") m.statusOpen = extPopout.substr(8);
    } else if (!extPopout.empty()) {
        m.extOpen = extPopout == "calendar" ? "clock" : extPopout;
        if (extPopout == "launcher") m.startOpen = true;
    } else if (skiaMedia_ && skiaMedia_->isOpen()) {
        m.extOpen = "media";  // the host's card, from the song on a plugin's strip
    }
    barMenuSync(extPopout);
    if (ext_ && apps_)
        if (auto now = apps_->get(); now != extAppsSeen_) extAppsSeen_ = std::move(now), ext_->systemChanged({"apps"});
    // The networks in range are listed while it is up, as the built-in one's Wi-Fi tab does.
    if (const bool list = m.quickOpen && !extPopout.empty(); uiService_ && list != extWifiList_) {
        extWifiList_ = list;
        uiService_->send({svc::Command::WifiList, {}, {}, 0, list});
    }
    // The whole bar is drawn here while the ui_service runs (the shell's
    // TopBar then draws no row: EVENT:SHELL_FLAG skia_bar); else only the
    // left and the clock, the Qt status and quick segments showing through.
    m.full = uiService_ != nullptr;
    m.timerRunning = timers_ && !timers_->timers().timers.empty();
    // The pointer is the bar's when the shell gives it over (compositor_input), or when no shell
    // runs at all: everything the bar does is done here now (ui/shell_actions.cpp). An older shell
    // without compositor_input keeps its own bar's input.
    m.catchInput = m.full && (shellTakesBarInput() || !shellPresent());
    // The shell's TopBar draws no row while this one takes its input.
    if (m.catchInput != skiaFlag_) {
        skiaFlag_ = m.catchInput;
        host.debug(std::string("skia bar: ") + (skiaFlag_ ? (shellPresent() ? "takes the pointer (the shell said compositor_input)" : "takes the pointer (no shell)") : "lets the pointer through"));
        broadcast(std::string("EVENT:SHELL_FLAG skia_bar ") + (skiaFlag_ ? "1" : "0"));
    }
    if (const bool on = skiaWidgets_ != nullptr; on != widgetsFlag_) {
        widgetsFlag_ = on;
        broadcast(std::string("EVENT:SHELL_FLAG skia_widgets ") + (on ? "1" : "0"));
        if (!on && skiaWidgets_) skiaWidgets_->close();
    }
    // The command palette is drawn here once the shell mirrors its providers (SHELL_PALETTE) and
    // gives the bar's input over: its own palette then stays shut and asks for this one.
    if (const bool on = skiaFlag_ && skiaPalette_ && paletteModel_ && paletteModel_->hasData(); on != paletteFlag_) {
        paletteFlag_ = on;
        broadcast(std::string("EVENT:SHELL_FLAG skia_palette ") + (on ? "1" : "0"));
        if (!on && skiaPalette_) skiaPalette_->close();
    }
    // Its button: the pinned shortcut (the sidebar's "sc:" cell, the top bar's quick row).
    extShortcutKeys_.clear();
    widgetsKey_.clear();
    shotKey_.clear();
    notifyKey_.clear();
    {
        int qi = 0;
        for (const std::string &id : shown) {
            if (id.rfind("ext:", 0) == 0) extShortcutKeys_[id] = topBarLayout() ? "quick:" + std::to_string(qi) : "sc:" + id;
            if (id == "widgets" || id == "shelf") widgetsKey_ = topBarLayout() ? "quick:" + std::to_string(qi) : "sc:widgets";
            if (id == "clipboard" && widgetsKey_.empty()) widgetsKey_ = topBarLayout() ? "quick:" + std::to_string(qi) : "sc:clipboard";
            if (id == "notifications") notifyKey_ = topBarLayout() ? "quick:" + std::to_string(qi) : "sc:notifications";
            if (id == "screenshot") shotKey_ = topBarLayout() ? "quick:" + std::to_string(qi) : "sc:screenshot";
            ++qi;
        }
        if (builtinBar()) notifyKey_ = "bell";
    }
    if (m.full) {
        for (auto &[name, c] : components_) {
            // Starting = alive but not (yet) on the socket: files-neo never says HELLO, so it stays
            // there. Only a restart, a hang or a give-up is a fault.
            if (c.state == Component::Running || c.state == Component::Starting) continue;
            // The old Qt UI (telemetry-service, its media popout) says nothing here: the Skia UI
            // doesn't need it. The supervisor still restarts it; `msg plugin components` lists it.
            if (name == "shell" || name == "media") continue;
            extras.unhealthy.push_back(name);
            if (c.state == Component::Failed) extras.failed = true;
        }
        extras.camera = privacyInUse("camera");
        extras.microphone = privacyInUse("microphone");
        extras.screen = privacyInUse("screen");
        m.status = statusIcons(uiStatus_, extras, theme);
        const auto act = plugins::resolveInputSource(langActiveId_, langSources_);
        std::string firstLocale;
        bool multiLang = false;
        for (const auto &s : langSources_) {
            const std::string &loc = s.locale.empty() ? std::string("en_US") : s.locale;
            if (firstLocale.empty()) firstLocale = loc;
            else if (loc != firstLocale) {
                multiLang = true;
                break;
            }
        }
        if (multiLang || act.imeKind == "wasm" || langImeMode_ == "external") {
            ui::BarStatus lst;
            lst.key = "lang";
            lst.icon = "translate";
            lst.textLabel = (act.badge.empty() ? std::string("EN") : act.badge) + (langImeMode_ == "external" ? "*" : "");
            lst.color = theme.role("colorOnSecondaryContainer");
            lst.pill = theme.role("secondaryContainer");
            m.status.insert(m.status.begin(), std::move(lst));
        }
        if (!sniItems_.empty()) {
            std::vector<ui::BarStatus> trayStatuses;
            const ui::Rgba on = theme.role("colorOnSurface");
            const ui::Rgba err = theme.error();
            for (const svc::SniItem &item : sniItems_) {
                if (item.status == "Passive") continue;
                const std::string sid = svc::TrayStore::stableId(item.id, item.title, item.service);
                if (trayStore_.isHidden(sid)) continue;
                ui::BarStatus st;
                st.key = "tray:" + item.key;
                st.isTray = true;
                const bool attn = item.status == "NeedsAttention";
                st.attention = attn;
                st.color = attn ? err : on;
                st.trayIcon = (attn && !item.attentionIconName.empty()) ? item.attentionIconName : item.iconName;
                st.trayThemePath = item.iconThemePath;
                const auto &pixmaps = (attn && !item.attentionIconPixmap.empty()) ? item.attentionIconPixmap : item.iconPixmap;
                const svc::SniPixmap *best = nullptr;
                for (const auto &pm : pixmaps) {
                    if (!pm.valid()) continue;
                    if (!best || (best->width < 24 && pm.width > best->width) ||
                        (pm.width >= 24 && (best->width < 24 || pm.width < best->width))) {
                        best = &pm;
                    }
                }
                if (best) st.trayPixmap = std::make_shared<svc::SniPixmap>(*best);
                trayStatuses.push_back(std::move(st));
            }
            const bool singleStrip = topBarLayout() || thinBottomBar();
            if (singleStrip) {
                m.status.insert(m.status.begin(),
                                std::make_move_iterator(trayStatuses.begin()),
                                std::make_move_iterator(trayStatuses.end()));
            } else {
                m.status.insert(m.status.end(),
                                std::make_move_iterator(trayStatuses.begin()),
                                std::make_move_iterator(trayStatuses.end()));
            }
        }
        // Plugins' bar widgets (ext/ext_host.hpp): a status button each, its face's icon (a kit
        // glyph, or a picture in the package) and badge (a glyph too; a text badge or label isn't drawn on the bar yet).
        if (ext_) {
            auto glyphName = [](const std::string &g) {
                return !g.empty() && g.size() <= 48 && std::all_of(g.begin(), g.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
            };
            for (const ext::BarButton &b : ext_->barButtons()) {
                ui::BarStatus st;
                st.key = b.key;
                st.icon = glyphName(b.icon) || (!b.icon.empty() && b.icon.front() == '/') ? b.icon : "extension";  // a picture: ext_host's barIcon checked it
                if (glyphName(b.badge)) st.badge = b.badge;
                st.color = theme.role("colorOnSurface");
                st.badgeColor = theme.role("colorOnSurface");
                st.published = b.published;
                m.status.push_back(std::move(st));
            }
        }
        recordTick();
        if (builtinBar()) barRight(m, uiStatus_, barRightNow(pins.statusModes), theme);
        for (const std::string &id : shown) m.quickPins.push_back(id == "screenshot" && castRecording() ? "stop" : quickIcon(id));
        // What's playing: the active MPRIS player (PlayerManager's active*).
        for (const svc::Player &p : uiStatus_.media.players) {
            if (p.bus != uiStatus_.media.active) continue;
            m.media.shown = true;
            m.media.title = !p.title.empty() ? p.title : !p.identity.empty() ? p.identity : p.name;
            m.media.artist = p.artist;
            m.media.artUrl = p.artUrl;
            m.media.album = p.album;
            m.media.playing = p.playing();
            // The playing app's window (its icon on the sidebar's card).
            if (const auto w = world.windows.find(playerWindow(p.pid, p.title, p.artist)); w != world.windows.end()) m.media.appId = w->second.appId;
            if (builtinBar() && !topBarLayout()) mediaLine_.fill(m.media, p);
        }
    } else {
        m.clearFrom = std::min(statusLeft, quickLeft) - 2;
    }
    std::map<uint32_t, ui::BarGroup> groups;
    const bool parents = host.windowParentValid();
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || (parents && w.parent) || ridesOwner(id)) continue;  // dialogs ride their window (roles/dialogs.cpp)
        ui::BarCell cell{id, w.appId, w.focused(), windowHung(id)};
        if (inContainer(id)) {  // roles/float_containers.cpp: its own section, minimized or not
            cell.hidden = w.minimized();
            m.containers.push_back(cell);
            continue;
        }
        if (w.minimized()) {
            m.minimized.push_back(cell);
            continue;
        }
        ui::BarGroup &g = groups[w.workspace];
        g.workspace = w.workspace;
        g.uid = workspaceUid(w.workspace);
        if (w.workspace == world.workspaces.active && !w.output) {  // (an extra monitor's covers that one, not the bar)
            m.fullscreenActive = m.fullscreenActive || w.fullscreen();
            m.maximizedActive = m.maximizedActive || w.maximized();
        }
        if (w.fullscreen() && pipMatches(w)) m.fullscreenActive = true;  // (it is over every workspace, wherever it was opened: as screenCovered())
        g.active = w.workspace == world.workspaces.active;
        g.fixed = fixedOf(w.workspace);
        g.cells.push_back(cell);
    }
    // A numbered workspace being visited empty: its well, with only its number.
    if (const uint32_t act = world.workspaces.active; fixedOf(act) && !groups.count(act)) {
        ui::BarGroup &g = groups[act];
        g.workspace = act;
        g.uid = workspaceUid(act);
        g.active = true;
        g.fixed = fixedOf(act);
    }
    for (auto &[ws, g] : groups) m.groups.push_back(std::move(g));
    m.homeUid = workspaceUid(0);
    m.overview = overviewShown();
    m.overviewHeld = viewZoomedOut();
    m.windows = windowsOnScreen();  // the glass rule's input (hero::backdropMaterial)
    const bool gesture = gestureSliding();
    m.gestureActive = gesture;
    m.floats = barFloats();
    m.dragging = m.floats && (dndOn_ || drag_.phase == Drag::Dragging);
    m.summoned = m.floats && (gesture || switcher_.active || dndOn_ || m.overviewHeld || m.overview || host.timeMs() < barSummonUntil_);
    // The dock's pins with no window of theirs (TopBar.qml's shownPins).
    std::set<std::string> running;
    for (auto &[id, w] : world.windows)
        if (w.mapped()) running.insert(lower(w.appId));
    for (const std::string &id : pins.dock) {
        m.dockPins.push_back(id);
        if (!running.count(lower(id))) {
            iconFor(id);
            m.pins.push_back(id);
        }
    }
    // The launcher's automatic slots leave out what's open (and the dock's pins: the catalog's own).
    if (apps_) apps_->setRunning(running);
    for (const std::string &id : pins.quick) {
        if (m.quick.size() == 4) break;
        iconFor(id);
        m.quick.push_back(id);
    }
    // The sidebar's shortcuts: the pinned quick actions only (the top bar's quick row), beside its
    // status icons.
    if (!topBarLayout() || builtinBar())
        for (const std::string &id : shown) m.shortcuts.push_back({id, id == "screenshot" && castRecording() ? "stop" : quickIcon(id)});
    stripMenuModel(m);
    m.hanging = (skiaControl_ && (skiaControl_->isOpen() || skiaControl_->canvas())) ||
             (skiaCal_ && (skiaCal_->isOpen() || skiaCal_->canvas())) ||
             (skiaTrayMenu_ && (skiaTrayMenu_->isOpen() || skiaTrayMenu_->canvas())) ||
             (stripMenu_ && (stripMenu_->isOpen() || stripMenu_->canvas())) ||
             (ext_ && ext_->popoutHeld()) ||
             (shortcutsUi_ && shortcutsUi_->held()) ||
             (iconMenu_ && iconMenu_->held()) ||
             (skiaMedia_ && (skiaMedia_->isOpen() || skiaMedia_->canvas())) ||
             (skiaStart_ && (skiaStart_->isOpen() || skiaStart_->canvas())) ||
             (notifyCenter_ && (notifyCenter_->isOpen() || notifyCenter_->canvas())) ||
             (shotMenu_ && (shotMenu_->isOpen() || shotMenu_->canvas())) || osk_.menuHeld() || (rotationMenu_ && (rotationMenu_->isOpen() || rotationMenu_->canvas())) ||
             (skiaWidgets_ && (skiaWidgets_->isOpen() || skiaWidgets_->canvas()));
    m.held = m.hanging || (skiaPalette_ && (skiaPalette_->isOpen() || skiaPalette_->canvas())) ||
             // The menu pill keeps its canvas parked above the screen while hidden: only shown counts
             // (counting the canvas held the bar live for good with its blur on).
             (skiaMenu_ && (skiaMenu_->isOpen() || skiaMenu_->shown()));
    waterSync(theme);
    statusShown_.clear();
    for (const ui::BarStatus &x : m.status) statusShown_.push_back(x.key + (x.label.empty() ? "" : "=" + x.label));
    m.iconMenu = iconMenu_ ? iconMenu_->key() : std::string();
    skiaBar_->update(m, theme);
    barTouchSync();
    mediaLine_.sync(m.media, builtinBar() && !topBarLayout() && !m.fullscreenActive);
    barDropSync();
    // The sidebar dock menu's world (after the model: a pin's menu goes once its app runs).
    if (auto *side = dynamic_cast<ui::SideBar *>(skiaBar_.view())) {
        ui::DockMenuConfig dc;
        dc.glass = theme.glass;
        dc.catalog = apps_ ? apps_->get() : nullptr;
        dc.browserTabs = browserTabs_;
        dc.windows = dockWindows();
        side->setDockMenu(dc);
    }
    // Popouts beside the islands (sidebar), or under the bar.
    const ui::PopoutAnchor aStart = skiaBar_->anchor("start", 444), aStatus = skiaBar_->anchor("status", 640), aClock = skiaBar_->anchor("clock", 552);
    // The islands and the side bar: what belongs to the shortcuts hangs from them, the notifications from the bell's.
    const bool isl = builtinBar() && !topBarLayout() && !bottomBarLayout();
    const ui::PopoutAnchor aShortcuts = isl ? skiaBar_->anchor("shortcuts", 640) : aStatus, aBell = isl ? skiaBar_->anchor("bell", 640) : aStatus;
    // The media popout beside the media card (not the clock: it sat higher than its button).
    const ui::PopoutAnchor aMedia = skiaBar_->anchor("media", 420);
    // The sidebar's bar: the cards beside it (scratchpad, widgets, notifications, screenshot menu).
    sideBarEdge_ = aStatus.bar;
    // Islands mode: windows go under and come up as the popouts beside the islands do.
    waterIslands_ = {};
    if (!topBarLayout() && !sideBarStyle() && theme.islands && aStatus.side) {
        waterIslands_.on = true;
        waterIslands_.left = aStatus.leftEdge;
        waterIslands_.edge = aStatus.leftEdge ? aStatus.left - 5.f : aStatus.right + 5.f;  // (half the popouts' gap)
        waterIslands_.scale = float(m.scale);
        const ui::Rgba c = theme.windowCard();
        waterIslands_.tint[0] = c.r, waterIslands_.tint[1] = c.g, waterIslands_.tint[2] = c.b;
    }
    // The one frame every popout hangs in (shell_ui/base/popout_frame.hpp), placed by the bar's anchor for it:
    // under the top bar (the anchor's top), beside the islands, or fused to a side / bottom bar.
    // A card keeps the bar's top while beside the islands (it aims at its button instead).
    auto frameAt = [&](const ui::PopoutAnchor &a, bool card = false) {
        ui::PopoutFrame f;
        f.theme = theme;
        f.screenWidth = m.width, f.screenHeight = m.height;
        f.scale = m.scale;
        f.z = popoutZ;
        f.radius = m.windowRadius;
        f.top = a.side && card ? ui::PopoutAnchor{}.top : a.top;
        f.below = float(styleStripPx());
        if (a.side) (a.leftEdge ? f.sideLeft = a.left : f.sideRight = a.right);
        f.bar = a.bar;
        f.attach = a.attach;
        return f;
    };
    if (skiaStart_) {
        ui::StartConfig sc;
        sc.frame() = frameAt(aStart);
        sc.catalog = apps_ ? apps_->get() : nullptr;
        skiaStart_->update(sc);
    }
    if (skiaPalette_) {
        ui::PaletteConfig pc;
        pc.frame() = frameAt({});  // its own place: under the top bar, or a card at the screen's top
        // The top bar: a drop from the bar, where the clock's popout hangs; the islands: a card
        // at the screen's top edge.
        pc.detached = aClock.side || !topBarLayout();
        pc.top = pc.detached ? 40.f : aClock.top;
        skiaPalette_->update(pc);
    }
    if (skiaControl_) {
        ui::ControlConfig cc;
        cc.frame() = frameAt(aStatus);
        // Under the bar the sheet ends 1px short of the screen's right edge: the core drops the
        // glass's lens on a side flush with the screen, so a flush sheet loses its edge once open.
        if (!aStatus.side) cc.edge = 1;
        cc.status = uiStatus_;
        // Over the bottom bar it stands at the bar's right end, whichever icon opened it.
        if (cc.bar.edge == ui::hero::kEdgeBottom && builtinBar()) cc.bar.along = float(m.width) - 380.f / 2 - 8.f;
        controlFill(cc);
        skiaControl_->update(cc);
    }
    if (skiaCal_) {
        ui::PopoutConfig pc;
        pc.frame() = frameAt(aClock);
        for (const svc::CalEvent &e : uiStatus_.agenda.events) pc.events.push_back({e.summary, e.color, e.startMs, e.endMs, e.allDay});
        // The settings timers: myshell-settingsd's (ipc/timers.cpp).
        std::vector<ui::PopoutSchedule> schedules;
        if (timers_) {
            const settingsd::TimersState &st = timers_->timers();
            for (const settingsd::TimerSetting &d : st.catalog) {
                ui::TimerSetting t;
                t.key = d.key, t.name = d.name, t.category = d.category, t.icon = d.icon, t.description = d.description;
                for (const settingsd::TimerOption &o : d.options) t.options.push_back({o.value, o.label});
                t.current = d.current ? *d.current : ui::kTimerUnknown;
                t.currentLabel = d.current ? d.currentLabel : std::string("unknown");
                t.suggested = d.suggested;
                t.timerId = d.timerId;
                pc.settings.push_back(std::move(t));
            }
            for (const settingsd::TimerRun &r : st.timers) {
                ui::PopoutTimer t;
                t.id = r.id, t.key = r.key, t.value = r.value, t.startMs = r.startMs, t.endMs = r.endMs;
                t.name = r.name, t.icon = r.icon, t.valueLabel = r.valueLabel, t.restoreLabel = r.restoreLabel, t.scheduleId = r.scheduleId;
                pc.timers.push_back(std::move(t));
            }
            for (const settingsd::TimerSchedule &r : st.schedules) {
                ui::PopoutSchedule t;
                t.id = r.id, t.key = r.key, t.name = r.name, t.icon = r.icon, t.valueLabel = r.valueLabel, t.summary = r.summary;
                t.nextLabel = r.nextLabel, t.value = r.value, t.days = r.days, t.startMin = r.startMin, t.durationMin = r.durationMin;
                t.enabled = r.enabled, t.active = r.active, t.skipped = r.skipped;
                schedules.push_back(std::move(t));
            }
        }
        if (skiaPalette_) skiaPalette_->setTimers(pc.settings, pc.timers, schedules);
        skiaCal_->update(pc);
    }
    if (skiaTrayMenu_) {
        ui::TrayMenuConfig tc;
        tc.frame() = frameAt(aStatus, true);
        skiaTrayMenu_->update(tc);
    }
    stripMenuSync(frameAt(aStatus, true));
    shortcutsSync(frameAt(aShortcuts, true), shown);
    {
        ui::PopoutFrame f = frameAt(aStatus, true);
        if (styleStripPx()) f.sideLeft = f.sideRight = -1;  // (as a plugin's popout, below)
        iconMenuSync(f, m.overview);
    }
    if (ext_) {  // a plugin's popout: a card, as the tray menu
        ui::PopoutFrame f = frameAt(aShortcuts, true);
        if (styleStripPx()) f.sideLeft = f.sideRight = -1;  // a bar in two parts: by its own button, on whichever part it is
        ext_->popoutFrame(f);
    }
    if (skiaMedia_) {
        ui::MediaConfig mc;
        mc.frame() = frameAt(aMedia);
        const uint64_t hostNow = host.timeMs();
        for (const svc::Player &p : uiStatus_.media.players) {
            ui::PopoutPlayer q;
            q.bus = p.bus;
            q.title = p.title;
            q.artist = p.artist;
            q.album = p.album;
            q.artUrl = p.artUrl;
            q.pid = p.pid;
            q.playing = p.playing();
            q.canToggle = p.playing() ? p.canPause : p.canPlay;
            q.canPrevious = p.canPrevious, q.canNext = p.canNext, q.canSeek = p.canSeek && p.lengthUs > 0;
            q.lengthSec = double(p.lengthUs) / 1e6;
            q.positionSec = double(p.positionAt(svc::monoMs())) / 1e6;
            q.positionStampMs = hostNow;
            q.rate = p.rate;
            for (const auto &n : p.upNext) q.upNext.push_back({n.id, n.title, n.artist, n.artUrl});
            static const std::map<std::string, std::string> known = {
                {"chromium", "Chrome"}, {"chrome", "Chrome"}, {"google-chrome", "Chrome"}, {"firefox", "Firefox"},
                {"brave", "Brave"}, {"spotify", "Spotify"}, {"vlc", "VLC"}, {"mpv", "mpv"}, {"totem", "Videos"},
                {"rhythmbox", "Rhythmbox"}, {"elisa", "Elisa"}};
            const std::string n = p.name;
            if (auto it = known.find(n); it != known.end()) q.appName = it->second;
            else if (!p.identity.empty() && n.rfind("sw_", 0) == 0) q.appName = p.identity;  // a plugin app (stillwater-app): its own name
            else q.appName = n.empty() ? "Player" : std::string(1, char(std::toupper(static_cast<unsigned char>(n[0])))) + n.substr(1);
            auto has = [&](std::initializer_list<const char *> subs) {
                for (const char *s : subs)
                    if (n.find(s) != std::string::npos) return true;
                return false;
            };
            q.appGlyph = has({"chrom", "firefox", "brave", "edge", "vivaldi", "opera"}) ? "language"
                         : has({"mpv", "vlc", "totem", "celluloid", "haruna"})          ? "movie"
                                                                                         : "music_note";
            spatialPlayer(p, q);  // glue/spatial_glue.cpp
            mc.players.push_back(std::move(q));
        }
        skiaMedia_->update(mc);
    }
    // A translucent bar and its sheets are one live surface (the sidebar's bar style too): the
    // cached picture on one beside a live blur on the other would show a seam along the join.
    const bool liveTopBar = (topBarLayout() || sideBarStyle()) && ui::hero::translucentBar(theme);
    auto popoutGlass = [&](const ms_rect &box) -> uint32_t {
        if (liveTopBar) return MS_MATERIAL_LIVE;
        return this->popoutGlass(theme, box, gesture);
    };

    if (skiaWidgets_) {
        ui::WidgetsConfig wc;
        wc.frame() = frameAt(aShortcuts, true);
        skiaWidgets_->update(wc);
        skiaWidgets_->setGlass(popoutGlass(skiaWidgets_->box()));

        if (const Window *f = world.focused()) {
            std::string appName = f->appId;
            std::string iconName = f->appId;
            if (apps_) {
                if (auto cat = apps_->get()) {
                    if (const svc::AppEntry *entry = cat->findLoose(f->appId)) {
                        if (!entry->name.empty()) appName = entry->name;
                        if (!entry->iconName.empty()) iconName = entry->iconName;
                    }
                }
            }
            skiaWidgets_->setApp(f->appId, appName, iconName);
        } else {
            skiaWidgets_->setApp("", "Desktop", "user-desktop");
        }
    }
    overlaySync(theme, m.scale);
    polkitSync();
    notifySync(frameAt(aBell, true), skiaFlag_);
    if (privacyFlagWanted() != privacyFlag_) {
        privacyFlag_ = !privacyFlag_;
        broadcast(std::string("EVENT:SHELL_FLAG skia_privacy ") + (privacyFlag_ ? "1" : "0"));
    }
    shotSync(frameAt(aShortcuts, true), skiaFlag_);
    oskMenuSync(frameAt(aShortcuts, true));
    rotationMenuSync(frameAt(aShortcuts, true));
    skiaMenuSync(theme, topBarLayout() ? float(topStripPx() + 5) : float(styleStripPx() + 10));
    builtinOsdSync(theme);
    // The sheets' glass: none for an opaque card, the cached desktop picture
    // while no window is under a sheet, live blur once one is.
    if (skiaCal_) skiaCal_->setGlass(popoutGlass(skiaCal_->box()));
    if (skiaTrayMenu_) skiaTrayMenu_->setGlass(popoutGlass(skiaTrayMenu_->box()));
    if (stripMenu_) stripMenu_->setGlass(popoutGlass(stripMenu_->box()));
    if (ext_) ext_->popoutGlass(ext_->popoutDressed() ? glassBehind(ext_->popoutBox(), gesture) : popoutGlass(ext_->popoutBox()));
    if (skiaMedia_) skiaMedia_->setGlass(popoutGlass(skiaMedia_->box()));
    skiaBar_->setGlass(world);
    if (skiaStart_) {
        uint32_t mat = popoutGlass(skiaStart_->box());
        if (!topBarLayout() && !sideBarStyle() && theme.islands) {  // the islands' card (the bar's sheet goes with the bar)
            mat = glassBehind(skiaStart_->box(), gesture);
        }
        skiaStart_->setGlass(mat);
    }
    if (skiaPalette_) skiaPalette_->setGlass(popoutGlass(skiaPalette_->box()));
    if (skiaControl_) skiaControl_->setGlass(popoutGlass(skiaControl_->box()));
    if (skiaMenu_) skiaMenu_->setGlass(popoutGlass(skiaMenu_->box()));
}

// ---- the app-menu pill (shell_ui/bar/menu_pill.hpp) ----------------------------------------------------

// An entry of the app name's own menu (the old QML pill's builtins).
void Interface::appMenuBuiltin(int id) {
    const Window *f = world.focused();
    switch (id) {
    case -2:
        if (f) launchApp(f->appId, "", true);
        break;
    case -3:
        if (f) host.setMinimized(f->id, true);
        break;
    case -4:
        if (f) closeWindow(f->id);
        break;
    case -5:
        if (f) {
            std::vector<uint64_t> ids;
            for (const auto &[id, w] : world.windows)
                if (w.mapped() && w.appId == f->appId) ids.push_back(id);
            for (uint64_t id : ids) closeWindow(id);
        }
        break;
    case -6: toggleOverview(); break;
    case -7: openSettingsApp(""); break;
    }
}

void Interface::skiaMenuStart() {
    if (skiaMenu_ || !gpu_) return;
    skiaMenu_ = new ui::MenuPill(host, *gpu_);
    skiaMenu_->setHandler([this](const ui::MenuAction &a) {
        appMenuPill(a);
        if (a.kind == ui::MenuAction::Builtin) appMenuBuiltin(a.id);
    });
#ifdef MYSHELL_HAVE_SDBUS
    if (!menuBus_) {
        auto bus = std::make_unique<svc::DbusMenu>();
        if (bus->start()) {
            menuWatch_ = host.fdWatch(bus->fd());
            if (menuWatch_) menuBus_ = std::move(bus);
            else host.error("menu pill: this core can't watch fds; no app menus");
        }
    }
    if (!atspiBus_) {
        auto bus = std::make_unique<svc::AtspiReader>();
        if (bus->start()) {
            atspiWatch_ = host.fdWatch(bus->fd());
            if (atspiWatch_) atspiBus_ = std::move(bus);
        }
    }
    menuBusTarget();
#endif
}

void Interface::skiaMenuStop() {
#ifdef MYSHELL_HAVE_SDBUS
    if (menuWatch_) host.fdUnwatch(menuWatch_);
    menuWatch_ = 0;
    menuBus_.reset();  // joins its thread
    if (atspiWatch_) host.fdUnwatch(atspiWatch_);
    atspiWatch_ = 0;
    atspiBus_.reset();
#endif
    menuTree_ = {};
    atspiTree_ = {};
    appMenuDirty_ = true;
    delete skiaMenu_;
    skiaMenu_ = nullptr;
}

// The focused window's menu address (kde-appmenu) and AT-SPI2 target.
void Interface::menuBusTarget() {
#ifdef MYSHELL_HAVE_SDBUS
    const svc::AppAutomationMode mode = focusedAutomationMode();
    const Window *f = world.focused();
    if (menuBus_) {
        std::string service, path;
        if (mode != svc::AppAutomationMode::Off && f)
            for (auto &[obj, m] : appMenus_)
                if (m.surface == f->surface && !m.service.empty()) service = m.service, path = m.path;
        menuBus_->target(service, path);
        paletteMenuPrimed_.clear();  // a new app: its submenus are asked again
    }
    if (atspiBus_) {
        if (mode == svc::AppAutomationMode::AtspiScoped && f) atspiBus_->target(f->pid, f->title);
        else atspiBus_->target(0, "");
    }
#endif
}

void Interface::menuBusReady() {
#ifdef MYSHELL_HAVE_SDBUS
    if (!menuBus_) return;
    int requested = -1;
    if (!menuBus_->take(menuTree_, requested)) return;
    appMenuDirty_ = true;
    const svc::AppAutomationMode mode = focusedAutomationMode();
    const Window *f = world.focused();
    if (mode == svc::AppAutomationMode::DbusMenuPreload ||
        (mode == svc::AppAutomationMode::AtspiScoped && f && svc::BrowserTabs::isBrowser(f->appId)))
        paletteMenuPrime(menuTree_.menus);
    stripFresh_ = true;
    paletteNativeMenu();  // the palette's This App
    skiaBarSync();
    if (requested >= 0 && stripShows_ == 2) stripMenuRequested(requested);
    else if (requested >= 0 && skiaMenu_) skiaMenu_->requested(requested);
#endif
}

void Interface::atspiBusReady() {
#ifdef MYSHELL_HAVE_SDBUS
    if (!atspiBus_) return;
    const bool changed = atspiBus_->take(atspiTree_);
    if (const std::string why = atspiBus_->takeError(); !why.empty()) host.info("palette: not pressed: " + why);
    if (!changed) return;
    appMenuDirty_ = true;
    // A press that brought up a menu or a dialog unannounced: its row says so from now on.
    if (const svc::AtspiOutcome &o = atspiTree_.outcome; o.kind != svc::AtspiOutcome::None && !atspiPressedIn_.empty())
        atspiLearned_[atspiPressedIn_][o.role + '\n' + o.label] = o.kind;
    paletteNativeMenu();
    paletteAtspiSettle();
    appMenuMacroUpdated();
    if (appMenuCloseDue_) appMenuClose();
    if ((skiaMenu_ && skiaMenu_->shown()) || stripShows_) skiaBarSync();
#endif
}

void Interface::sniBusReady() {
#ifdef MYSHELL_HAVE_SDBUS
    if (!sniWatcher_) return;
    if (!sniWatcher_->take(sniItems_)) return;
    for (const svc::SniItem &item : sniItems_) {
        const std::string sid = svc::TrayStore::stableId(item.id, item.title, item.service);
        trayStore_.recordSeen(sid, item.title, item.iconName);
    }
    skiaBarSync();
#endif
}

void Interface::trayMenuBusReady() {
#ifdef MYSHELL_HAVE_SDBUS
    if (!trayMenuBus_ || !skiaTrayMenu_) return;
    svc::MenuTree tree;
    int requested = -1;
    if (!trayMenuBus_->take(tree, requested)) return;
    if (barMenuKind_ == "tray") barMenuTree(tree);
    else skiaTrayMenu_->setTree(tree);
#endif
}

void Interface::trayMenuOpen(const std::string &sniKey, const std::string &barTargetKey) {
#ifdef MYSHELL_HAVE_SDBUS
    if (!skiaTrayMenu_ || !trayMenuBus_) return;
    const svc::SniItem *found = nullptr;
    for (const svc::SniItem &it : sniItems_) {
        if (it.key == sniKey) { found = &it; break; }
    }
    if (!found || found->menuPath.empty()) return;
    if (barPluginMenu("tray", sniKey, barTargetKey)) return;
    barMenuTarget("", "");
    if (skiaControl_) skiaControl_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaStart_) skiaStart_->close();
    const ui::hero::Launch l = launchFrom(skiaBar_, barTargetKey);
    const std::string title = !found->title.empty() ? found->title : found->id;
    trayMenuBus_->target(found->service, found->menuPath);
    skiaTrayMenu_->open(sniKey, title, l);
    skiaBarSync();
#else
    (void)sniKey;
    (void)barTargetKey;
#endif
}

void Interface::skiaMenuEdge(bool in) {
    if (skiaMenu_) skiaMenu_->edge(in);
}

void Interface::skiaMenuSync(const ui::Theme &theme, float barTop) {
    if (!skiaMenu_) return;
    ui::MenuConfig mc;
    mc.theme = theme;
    mc.screenWidth = world.output.rect.w;
    mc.screenHeight = world.output.rect.h;
    mc.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    mc.z = heights_.zFor(2.f);
    mc.radius = look_.windowRadius > 0 ? look_.windowRadius : 18.0f;
    mc.left = 12.0f;
    mc.top = barTop;
    if (const Window *f = world.focused()) {
        mc.suppressed = f->fullscreen();
        mc.windowId = f->id;
        const bool shell = lower(f->appId).find("telemetry") != std::string::npos;
        mc.isShell = shell;
        mc.appName = shell ? (f->title.empty() ? "Settings" : f->title) : appMenuName();
        mc.canNewWindow = !shell && !f->appId.empty();
    }
    if (!appMenuCorner_ || stripShows_ == 2) mc.suppressed = true;  // the pill stays up; the menu bus still feeds the palette
    appMenuBuild();
    mc.tree = appMenu_.tree();
    skiaMenu_->update(mc);
}

void Interface::skiaBarPointer(double x, double y) {
    if (skiaSwitcher_) skiaSwitcher_->pointer(x, y);
    if (agentPill_) agentPill_->pointer(x, y);
    if (speechPill_) speechPill_->pointer(x, y);
    if (!skiaBar_) return;
    if (skiaWidgets_) skiaWidgets_->pointer(x, y);
    if (skiaControl_) skiaControl_->pointer(x, y);
    if (skiaCal_) skiaCal_->pointer(x, y);
    if (skiaTrayMenu_) skiaTrayMenu_->pointer(x, y);
    if (stripMenu_) stripMenu_->pointer(x, y);
    if (shortcutsUi_) shortcutsUi_->pointer(x, y);
    if (iconMenu_) iconMenu_->pointer(x, y);
    if (ext_) ext_->popoutPointer(x, y);
    if (skiaMedia_) skiaMedia_->pointer(x, y);
    if (skiaStart_) skiaStart_->pointer(x, y);
    if (skiaPalette_) skiaPalette_->pointer(x, y);
    if (skiaMenu_) skiaMenu_->pointer(x, y);
    skiaBar_->pointer(x, y);
    barTouchSync();
    if (skiaBar_->hovered().rfind("menu:", 0) == 0) stripMenuHover(skiaBar_->hovered().substr(5));
    // The status block's hover: the shell unfolds its status strip on it.
    // (Only for the icons the sheet does not take: the others still open the Qt strip's.)
    const bool overStatus = !skiaControl_ && skiaBar_->catchesInput() && skiaBar_->hovered().rfind("status:", 0) == 0;
    if (overStatus != skiaStatusHover_) {
        skiaStatusHover_ = overStatus;
        broadcast(std::string("EVENT:SHELL_OPEN hover status ") + (overStatus ? "1" : "0"));
    }
}

namespace {
const char *buttonName(uint32_t button) {
    return button == 0x111 ? "right" : button == 0x112 ? "middle" : "left";
}
}  // namespace

namespace {
// A bar key that has a Dock tab: a window ("win:12", "min:12"), a pin, home.
bool dockTargetOf(const std::string &key, const std::shared_ptr<const stillwater::svc::AppCatalog> &cat, std::string &kind, std::string &id) {
    if (key == "home") return kind = "home", id = "0", true;
    if (key.rfind("win:", 0) == 0 || key.rfind("min:", 0) == 0 || key.rfind("flt:", 0) == 0) return kind = "window", id = key.substr(4), true;
    if (key.rfind("pin:", 0) == 0) {
        // TopBar.pinFor: the pin as the dock has it (with or without ".desktop").
        const std::string raw = key.substr(4);
        kind = "pin", id = raw + ".desktop";
        if (cat)
            for (const std::string &p : cat->dock)
                if (p == raw || p == raw + ".desktop") id = p;
        return true;
    }
    return false;
}
}  // namespace

// A press and release on the same target is a click; held 500 ms, a long
// press (the shell's pressAndHold) and no click.
namespace {
// The button a popout grows out of, and the sheet closing in this very click that it takes over
// (one popout closes as the next opens: it starts at the other's shape, the other is gone at once).
template <class P, class... Others>
void launchSheet(const ui::BarView *bar, const std::string &key, P *target, Others *...others) {
    ui::hero::Launch l = launchFrom(bar, key);
    (
        [&] {
            if (others && !l.hasTaken && others->closingShape(l.taken)) {
                l.hasTaken = true;
                others->dismiss();
            }
        }(),
        ...);
    target->setLaunch(l);
}
}  // namespace

// What the launcher or an app's menu asked for (ui/shell_actions.cpp does it).
void Interface::shellAct(const ui::ShellAction &a) {
    // Launching, pinning and the details window (ui/shell_actions.cpp).
    if (a.kind == "launch") shellOpen("launch", a.id + (a.what.empty() ? "" : " " + a.what));
    else if (a.kind == "action") shellOpen("action", a.id + " " + a.what);
    else if (a.kind == "details") shellOpen("details", a.id);
    else if (a.kind == "pin") shellOpen("pin", a.id);
    else if (a.kind == "quick") shellOpen("quick", a.id + " " + a.what);
    else if (a.kind == "dock") {
        if (a.id == "activate_tab" && browserTabs_) {
            std::istringstream iss(a.what);
            int tabId = 0, winId = 0;
            uint64_t waylandWinId = 0;
            if (iss >> tabId >> winId >> waylandWinId) {
                browserTabs_->activateTab(tabId, winId);
                if (waylandWinId) {
                    host.setMinimized(waylandWinId, false);
                    host.activate(waylandWinId);
                }
            }
        } else if (a.id == "new_tab" && browserTabs_) {
            std::istringstream iss(a.what);
            int winId = 0;
            uint64_t waylandWinId = 0;
            if (iss >> winId >> waylandWinId) {
                browserTabs_->newTab(winId);
                if (waylandWinId) {
                    host.setMinimized(waylandWinId, false);
                    host.activate(waylandWinId);
                }
            }
        } else {
            shellOpen("dock", a.id + " " + a.what);
        }
    }
}

void Interface::skiaOpenStartBySwipe() {
    if (!skiaStart_ || skiaStart_->isOpen()) return;
    barCardsClose();
    if (skiaBar_) skiaBar_->closeMenu();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    if (skiaPalette_) skiaPalette_->close();
    launchSheet(skiaBar_, "start", skiaStart_, skiaCal_, skiaMedia_, skiaControl_, skiaPalette_);
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaStart_->scrubBegin();
    skiaBarSync();
}

void Interface::skiaToggleStart() {
    if (!skiaStart_) {
        broadcast("EVENT:TOGGLE_APPS");
        return;
    }
    if (skiaStart_->isOpen()) {
        skiaStart_->close();
        skiaBarSync();
        return;
    }
    if (barPluginPopout("start", false)) return;
    barCardsClose();
    broadcast("EVENT:SHELL_OPEN close panels");
    if (skiaBar_) skiaBar_->closeMenu();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    if (skiaPalette_) skiaPalette_->close();
    launchSheet(skiaBar_, "start", skiaStart_, skiaCal_, skiaMedia_, skiaControl_, skiaPalette_);
    skiaStart_->open();
    skiaBarSync();
}

// The window of a player's process (the title picks among a browser's).
bool Interface::showPlayer(uint32_t pid, const std::string &title) {
    const uint64_t best = playerWindow(pid, title);
    if (best) host.activate(best);
    return best != 0;
}

void Interface::skiaBarButton(uint32_t button, bool pressed) {
    if (agentPill_ && agentPill_->button(pointerX_, pointerY_, pressed)) return;
    if (speechPill_ && speechPill_->button(pointerX_, pointerY_, pressed)) return;
    if (skiaSwitcher_ && skiaSwitcher_->button(button, pressed)) return;
    if (!skiaBar_) return;
    // The menu pill: a press on it is its own; one outside closes its menu and goes on.
    if (skiaMenu_ && skiaMenu_->button(button, pressed)) return;
    // The command palette: a press in it is its own; one outside closes it and goes on.
    if (skiaPalette_ && skiaPalette_->button(button, pressed)) return;
    if (skiaWidgets_ && skiaWidgets_->button(button, pressed)) {
        if (pressed) {
            const bool any = (skiaControl_ && skiaControl_->isOpen()) || (skiaCal_ && skiaCal_->isOpen()) || (skiaMedia_ && skiaMedia_->isOpen()) || (skiaStart_ && skiaStart_->isOpen()) || skiaBar_->menuOpen();
            skiaBar_->closeMenu();
            if (skiaControl_) skiaControl_->close();
            if (skiaCal_) skiaCal_->close();
            if (skiaMedia_) skiaMedia_->close();
            if (skiaStart_) skiaStart_->close();
            if (any) skiaBarSync();
        }
        skiaPressKey_.clear();
        return;
    }
    // The sidebar's dock menu (a right click on a dock icon, the menu's own items): its own.
    if (skiaBar_->takeButton(button, pressed)) {
        if (!pressed) skiaPressKey_.clear();
        return;
    }
    // The clock's popout: a press outside closes it (and goes on); the
    // clock's own press is remembered so its click doesn't open it again.
    if (skiaControl_) {
        const bool wasOpen = skiaControl_->isOpen();
        if (pressed) skiaControlWasOpen_ = wasOpen;
        // On the bar's own icons for it a press isn't one outside: the click switches the tab.
        const bool ownKey = pressed && wasOpen && button == 0x110 && controlKey(skiaBar_->hovered());
        if (!ownKey && skiaControl_->button(button, pressed)) {
            skiaBarSync();  // a tab switch: the bar's open icon follows
            return;
        }
        if (wasOpen && !skiaControl_->isOpen()) skiaBarSync();
    }
    if (skiaCal_) {
        const bool wasOpen = skiaCal_->isOpen();
        if (pressed) skiaCalWasOpen_ = wasOpen;
        if (skiaCal_->button(button, pressed)) return;
    }
    if (skiaTrayMenu_) {
        const bool wasOpen = skiaTrayMenu_->isOpen();
        if (skiaTrayMenu_->button(button, pressed)) return;
        if (wasOpen && !skiaTrayMenu_->isOpen()) skiaBarSync();
    }
    if (stripMenu_) {
        const bool wasOpen = stripMenu_->isOpen();
        if (pressed) stripWas_ = stripMenu_->itemKey();
        if (stripMenu_->button(button, pressed)) return;
        if (wasOpen && !stripMenu_->isOpen()) skiaBarSync();
    }
    if (shortcutsUi_) {
        const bool wasOpen = shortcutsUi_->isOpen();
        if (shortcutsUi_->button(button, pressed)) return;
        if (wasOpen && !shortcutsUi_->isOpen()) skiaBarSync();
    }
    if (iconMenu_) {
        const bool wasOpen = iconMenu_->isOpen();
        if (iconMenu_->button(button, pressed)) return;
        if (wasOpen && !iconMenu_->isOpen()) skiaBarSync();
    }
    if (ext_ && ext_->popoutButton(button, pressed)) return;
    if (skiaMedia_) {
        const bool wasOpen = skiaMedia_->isOpen();
        if (pressed) skiaMediaWasOpen_ = wasOpen;
        if (skiaMedia_->button(button, pressed)) return;
    }
    if (skiaStart_) {
        const bool wasOpen = skiaStart_->isOpen();
        if (pressed) skiaStartWasOpen_ = wasOpen;
        if (skiaStart_->button(button, pressed)) return;
        if (wasOpen && !skiaStart_->isOpen()) skiaBarSync();  // the bar's start tile follows
    }
    skiaBar_->button(pressed);
    if (!skiaBar_->catchesInput()) return;
    const std::string &key = skiaBar_->hovered();
    if (pressed) {
        skiaPressKey_ = key;
        skiaPressButton_ = button;
        skiaHeld_ = false;
        if (skiaHoldTimer_) host.timerCancel(skiaHoldTimer_);
        skiaHoldTimer_ = key.empty() || button != 0x110 ? 0 : host.timerStart(500, false);
        return;
    }
    if (skiaHoldTimer_) host.timerCancel(skiaHoldTimer_);
    skiaHoldTimer_ = 0;
    if (!skiaHeld_ && !skiaPressKey_.empty() && key == skiaPressKey_ && button == skiaPressButton_)
    {
        host.debug("skia bar: click " + key + " " + buttonName(button));
        std::string dockKind, dockId;
        const bool ownPopout = key == "start" || key == "clock" || key == "media" || key == "square" || key.rfind("status:", 0) == 0;
        if (button == 0x110 && ((ownPopout && barPluginPopout(key)) || (barQuickAction(key) == "notifications" && barPluginOpen("notifications", "", key, true)))) {
            // The plugin's bar draws that popout itself (glue/system_glue.cpp).
        } else if (key.rfind("menu:", 0) == 0) {
            if (button == 0x110 && key.substr(5) != stripWas_) stripMenuOpen(key.substr(5));
        } else if (button == 0x111 && barPluginDraws("menu") && dockTargetOf(key, apps_ ? apps_->get() : nullptr, dockKind, dockId)) {
            barPluginMenu(dockKind, dockId, key);
        } else if (skiaStart_ && button == 0x110 && key == "start") {
            if (!skiaStartWasOpen_) {
                broadcast("EVENT:SHELL_OPEN close panels");
                skiaBar_->closeMenu();
                if (skiaCal_) skiaCal_->close();
                if (skiaMedia_) skiaMedia_->close();
                if (skiaControl_) skiaControl_->close();
                if (skiaPalette_) skiaPalette_->close();
                launchSheet(skiaBar_, key, skiaStart_, skiaCal_, skiaMedia_, skiaControl_, skiaPalette_);
                skiaStart_->open();
            }
            skiaBarSync();
        } else if (button == 0x111 && iconMenuBar() && dockTargetOf(key, apps_ ? apps_->get() : nullptr, dockKind, dockId)) {
            iconMenuOpen(key, dockKind, dockId, true);
        } else if (skiaCal_ && button == 0x110 && key == "clock") {
            if (!skiaCalWasOpen_) {
                // One panel at a time: the shell's own close.
                broadcast("EVENT:SHELL_OPEN close panels");
                skiaBar_->closeMenu();
                if (skiaStart_) skiaStart_->close();
                if (skiaMedia_) skiaMedia_->close();
                if (skiaControl_) skiaControl_->close();
                if (skiaPalette_) skiaPalette_->close();
                // Out of the same segment as the palette: it takes the other's sheet over.
                launchSheet(skiaBar_, key, skiaCal_, skiaMedia_, skiaPalette_, skiaStart_, skiaControl_);
                skiaCal_->open();
            }
        } else if (skiaMedia_ && button == 0x110 && key == "media") {
            if (!skiaMediaWasOpen_) {
                broadcast("EVENT:SHELL_OPEN close panels");
                skiaBar_->closeMenu();
                if (skiaStart_) skiaStart_->close();
                if (skiaCal_) skiaCal_->close();
                if (skiaControl_) skiaControl_->close();
                if (skiaPalette_) skiaPalette_->close();
                launchSheet(skiaBar_, key, skiaMedia_, skiaCal_, skiaPalette_, skiaStart_, skiaControl_);
                skiaMedia_->open();
            }
        } else if (ext_ && button == 0x110 && key.rfind("status:ext:", 0) == 0) {
            if (skiaControl_) skiaControl_->close();
            if (skiaCal_) skiaCal_->close();
            if (skiaMedia_) skiaMedia_->close();
            if (skiaStart_) skiaStart_->close();
            if (skiaTrayMenu_) skiaTrayMenu_->close();
            ext_->barClick(key.substr(7), launchFrom(skiaBar_, key));
        } else if (key.rfind("status:tray:", 0) == 0 && sniWatcher_) {
            const std::string sniKey = key.substr(12);
            const svc::SniItem *item = nullptr;
            for (const svc::SniItem &it : sniItems_) {
                if (it.key == sniKey) { item = &it; break; }
            }
            if (item) {
                ms_rect r{};
                const int cx = (skiaBar_ && skiaBar_->targetRect(key, r)) ? (r.x + r.w / 2) : 0;
                const int cy = (skiaBar_ && skiaBar_->targetRect(key, r)) ? (r.y + r.h / 2) : 0;
                if (button == 0x111) {
                    if (!item->menuPath.empty()) trayMenuOpen(sniKey, key);
                    else sniWatcher_->contextMenu(sniKey, cx, cy);
                } else if (button == 0x112) {
                    sniWatcher_->secondaryActivate(sniKey, cx, cy);
                } else if (button == 0x110) {
                    if (item->itemIsMenu && !item->menuPath.empty()) trayMenuOpen(sniKey, key);
                    else sniWatcher_->activate(sniKey, cx, cy);
                }
            }
        } else if (key == "status:lang") {
            if (button == 0x110) {
                langNext();
                skiaBarSync();
            } else if (button == 0x111) {
                host.processSpawn("stillwater-settings --page ime", "settings");
            }
        } else if (key == "more") {
            if (button == 0x110) shortcutsClicked();
        } else if (key == "bell") {
            if (button == 0x110 && !notifyWasOpen_) notifyCommand("toggle bell");
        } else if (key == "status:record") {
            if (button == 0x110) castStop();
        } else if (skiaControl_ && button == 0x110 && controlKey(key)) {
            // The sliders open the menu on its first tab, a status icon on its own; the open tab's
            // icon again closes it, another one switches the tab where it is.
            const std::string tab = key == "square" ? "overview" : key.substr(7);
            if (skiaControlWasOpen_ && skiaControl_->isOpen() && skiaControl_->tab() == tab) skiaControl_->close();
            else skiaControlOpen(key);
            skiaBarSync();
        } else {
            const std::string quickAction = barQuickAction(key);

            if (button == 0x110 && quickAction.rfind("ext:", 0) == 0) {
                extShortcutRun(quickAction, key);  // a plugin's shortcut: its app, opened out of this icon
            } else if (skiaWidgets_ && button == 0x110 && (quickAction == "widgets" || quickAction == "shelf" || (!widgetsKey_.empty() && key == widgetsKey_))) {
                barOpenWidgets(key, false);
            } else if (skiaWidgets_ && button == 0x110 && quickAction == "clipboard") {
                barOpenWidgets(key, true);
            } else if (button == 0x110 && quickAction == "settings") {
                openSettingsApp("");
            } else if (skiaMedia_ && button == 0x110 && (key == "play" || key == "next" || key == "previous") && uiService_) {
                // The top bar's play button; the bottom bar's media card also has previous and next.
                skiaMedia_->act({key, uiStatus_.media.active, 0, 0, {}});
            } else {
                shellOpen("click", key + " " + buttonName(button));
            }
        }
    }
    skiaPressKey_.clear();
}

// A window's place in the Skia bar's dock (top bar or sidebar): what it minimizes into (as the shell's SET_DOCK_ICON
// and SET_MINIMIZED_TILE, which are ignored while this dock is drawn: skiaDrawsDock()).
void Interface::skiaDockTile(uint64_t id, ms_rect r, bool tray, int radius, int iconPx, const ui::Rgba &fill) {
    if (id == 0) {  // home (SET_HOME_ICON)
        homeIcon_ = r;
        return;
    }
    auto it = world.windows.find(id);
    if (it == world.windows.end() || r.w <= 0 || r.h <= 0) return;
    if (!it->second.appId.empty()) host.dockIcon(it->second.appId, r);
    if (!tray) {
        if (!it->second.appId.empty()) dockIcons_[it->second.appId] = r;
        winIcons_[id] = r;
        return;
    }
    MinTile t;
    t.rect = r;
    t.radius = std::clamp(radius, 0, std::min(r.w, r.h) / 2);
    t.iconPx = std::clamp(iconPx, 1, std::max(r.w, r.h));
    t.fill[0] = fill.r, t.fill[1] = fill.g, t.fill[2] = fill.b, t.fill[3] = fill.a;
    minTiles_[id] = t;
    minimizeTileKnown(id);
}

bool Interface::skiaDrawsDock() const { return skiaBar_ && skiaFlag_; }

void Interface::skiaTileLanded(uint64_t id, bool iconComing) {
    if (!skiaBar_) return;
    // (Whoever says so first, a drop still on its way in carries the tile's icon.)
    if (auto m = motions_.find(id); m != motions_.end() && m->second.kind == WinMotion::Minimize && m->second.sheet && m->second.icon && m->second.phase == WinMotion::Run)
        iconComing = true;
    if (iconComing) skiaBar_->minimizeTouched(id);
    else skiaBar_->minimizeLanded(id);
}

void Interface::skiaTileIcon(uint64_t id) {
    if (skiaBar_) skiaBar_->minimizeIconLanded(id);
}

void Interface::skiaTileIconComing(uint64_t id) {
    if (skiaBar_) skiaBar_->minimizeIconComing(id);
}

// Over a status icon: its scrolled(steps) in the shell (volume, brightness):
// a wheel notch a step, a touchpad every 40 px; up is positive.
bool Interface::skiaBarAxis(double dy, int32_t v120y, uint32_t source) {
    if (skiaMenu_ && skiaMenu_->axis(dy, v120y, source)) return true;
    if (skiaPalette_ && skiaPalette_->axis(dy, v120y, source)) return true;
    if (skiaWidgets_ && skiaWidgets_->axis(dy, v120y, source)) return true;
    if (skiaControl_ && skiaControl_->axis(dy, v120y, source)) return true;
    if (skiaCal_ && skiaCal_->axis(dy, v120y, source)) return true;
    if (skiaTrayMenu_ && skiaTrayMenu_->axis(dy, v120y, source)) return true;
    if (stripMenu_ && stripMenu_->axis(dy, v120y, source)) return true;
    if (skiaMedia_ && skiaMedia_->axis(dy, v120y, source)) return true;
    if (skiaStart_ && skiaStart_->axis(dy, v120y, source)) return true;
    if (iconMenu_ && iconMenu_->axis(dy, v120y, source)) return true;
    if (ext_ && ext_->popoutAxis(dy, v120y, source)) return true;
    if (skiaBar_ && skiaBar_->axis(dy, v120y, source)) return true;
    if (!skiaBar_ || !skiaBar_->catchesInput() || skiaBar_->hovered().rfind("status:", 0) != 0) return false;
    int steps = 0;
    if (source == MS_AXIS_WHEEL && v120y != 0) {
        skiaScroll_ += -double(v120y) / 120.0;
    } else {
        skiaScroll_ += -dy / 40.0;
    }
    steps = int(skiaScroll_);
    skiaScroll_ -= steps;
    if (steps != 0 && skiaBar_->hovered().rfind("status:tray:", 0) == 0 && sniWatcher_) {
        sniWatcher_->scroll(skiaBar_->hovered().substr(12), steps * 120, "vertical");
        return true;
    }
    // A shell steps it by its curves (it claimed the keys); else the keys' own steps here.
    if (steps != 0 && mediaKeyOwner_ && onScreen(mediaKeyOwner_)) broadcast("EVENT:SHELL_OPEN scroll " + skiaBar_->hovered() + " " + std::to_string(steps));
    else if (steps != 0) statusScroll(skiaBar_->hovered(), steps);
    return true;
}

// The control sheet opened on `key`'s tab ("square": Overview), the other panels closed.
void Interface::skiaControlOpen(const std::string &key, bool byKey) {
    if (barPluginPopout(key)) return;
    if (!skiaControl_ || !skiaBar_) return;
    broadcast("EVENT:SHELL_OPEN close panels");
    barCardsClose();
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (!skiaControl_->isOpen()) {
        launchSheet(skiaBar_, key, skiaControl_, skiaStart_, skiaCal_, skiaMedia_);
        if (brightness_) brightness_->refresh();  // a monitor that stopped answering (a wake) asked again
    }
    skiaControl_->open(key == "square" ? "overview" : key.substr(7), byKey);
    skiaBarSync();
}

bool Interface::skiaCalendarKey(uint32_t sym, uint32_t mods) {
    // What the key types (Shift+8: '*'), for the text fields below; a repeat keeps its own.
    struct KeyChar {
        explicit KeyChar(uint32_t c) { stillwater::ui::kit::setKeyChar(c); }
        ~KeyChar() { stillwater::ui::kit::setKeyChar(0); }
    } keyChar(host.keyChar());
    // The command palette, while it's up: every key but Super, Alt chords and the system keys.
    if (skiaPalette_ && skiaPalette_->isOpen()) {
        const bool took = skiaPalette_->key(sym, mods);
        if (!skiaPalette_->isOpen()) skiaBarSync();
        if (took) return true;
    }
    if (skiaMenu_ && skiaMenu_->isOpen() && skiaMenu_->key(sym)) return true;
    if (skiaBar_ && skiaBar_->menuOpen() && skiaBar_->key(sym)) return true;
    if (skiaStart_ && skiaStart_->isOpen()) {
        constexpr uint32_t kTab = 0xff09, kIsoLeftTab = 0xfe20;
        if ((mods & MS_MOD_LOGO) && !(mods & (MS_MOD_ALT | MS_MOD_CTRL)) && (sym == kTab || sym == kIsoLeftTab)) {
            skiaStart_->close();
            skiaBarSync();
            return true;
        }
        const bool took = skiaStart_->key(sym, mods);
        if (!skiaStart_->isOpen()) skiaBarSync();
        return took;
    }
    if (skiaControl_ && skiaControl_->isOpen()) {
        const bool took = skiaControl_->key(sym, mods);
        if (!skiaControl_->isOpen()) skiaBarSync();
        return took;
    }
    if (skiaCal_ && skiaCal_->key(sym, mods)) return true;
    if (stripMenu_ && stripMenu_->isOpen()) return stripMenuKey(sym);
    if (shortcutsUi_ && shortcutsUi_->key(sym, mods)) {
        skiaBarSync();
        return true;
    }
    if (iconMenu_ && iconMenu_->key(sym)) {
        skiaBarSync();
        return true;
    }
    if (skiaTrayMenu_ && skiaTrayMenu_->isOpen()) {
        const bool took = skiaTrayMenu_->key(sym);
        if (!skiaTrayMenu_->isOpen()) skiaBarSync();
        return took;
    }
    if (skiaMedia_ && skiaMedia_->key(sym, mods)) return true;
    if (skiaWidgets_ && skiaWidgets_->key(sym, mods)) return true;
    return false;
}

// A plugin app's bar button (its window breaks out of the bar): the body the button sits on, the
// whole bar (top, bottom, side) or the island holding it.
bool Interface::barAttachAt(const ms_rect &origin, ui::hero::Attach &out) const {
    if (!skiaBar_ || origin.w <= 0 || origin.h <= 0 || skiaBar_->away()) return false;
    const float cx = origin.x + origin.w * 0.5f, cy = origin.y + origin.h * 0.5f;
    float best = 1e9f;
    for (const char *kind : {"status", "start", "media", "clock", "shortcuts", "dock"}) {
        const ui::hero::Attach a = skiaBar_->anchor(kind, 400).attach;
        if (!a.node || a.w <= 0 || a.h <= 0) continue;
        const float dx = std::max({a.x - cx, 0.f, cx - (a.x + a.w)}), dy = std::max({a.y - cy, 0.f, cy - (a.y + a.h)});
        const float d = dx + dy;
        if (d < best) best = d, out = a;
    }
    return best < 4.f;  // on it (within a few px: an island's rim)
}

// The edge a finger may draw the bar out of, for the core (plugin.h touch_edges).
void Interface::barTouchSync() {
    const uint32_t side = skiaBar_ ? skiaBar_->touchEdge() : 0, sides = side ? 1u << side : 0;
    if (sides == barTouch_) return;
    barTouch_ = sides;
    host.touchEdges(sides);
}

// A finger drawing the bar out of its edge (MS_GESTURE_EDGE).
bool Interface::barTouchDrag(const ms_gesture &g) {
    if (!skiaBar_) return false;
    if (g.phase == MS_GESTURE_BEGIN) barTouchSide_ = g.fingers;
    const double in = barTouchSide_ == MS_SIDE_TOP ? g.dy : barTouchSide_ == MS_SIDE_BOTTOM ? -g.dy : barTouchSide_ == MS_SIDE_LEFT ? g.dx : -g.dx;
    skiaBar_->touchDrag(g.phase, float(in));
    barTouchSync();
    return true;
}

// Before a frame, and before the sheets: they go with it.
void Interface::barSlideFrame() {
    if (!skiaBar_) return;
    skiaBar_->slideFrame();
    barTouchSync();
}

bool Interface::skiaSettled(ms_handle node) {
    if (skiaBar_) skiaBar_->settled(node);  // the bar's slide landing; not consumed (others may watch it)
    bool took = false;
    if (skiaWidgets_ && skiaWidgets_->settled(node)) took = true;
    else if (skiaControl_ && skiaControl_->settled(node)) took = true;
    else if (skiaCal_ && skiaCal_->settled(node)) took = true;
    else if (skiaTrayMenu_ && skiaTrayMenu_->settled(node)) took = true;
    else if (stripMenu_ && stripMenu_->settled(node)) took = true;
    else if (shortcutsUi_ && shortcutsUi_->settled(node)) took = true;
    else if (iconMenu_ && iconMenu_->settled(node)) took = true;
    else if (ext_ && ext_->popoutSettled(node)) took = true;
    else if (skiaMedia_ && skiaMedia_->settled(node)) took = true;
    else if (skiaStart_ && skiaStart_->settled(node)) took = true;
    else if (skiaPalette_ && skiaPalette_->settled(node)) took = true;
    if (took) {
        skiaBarSync();
        return true;
    }
    return false;
}

bool Interface::skiaBarTimer(ms_handle t) {
    if (t && t == barSummonTimer_) return barSummonTimer_ = 0, barSummonUntil_ = 0, skiaBarSync(), true;
    if (launcherTimer(t)) return true;
    if (skiaMenu_ && skiaMenu_->timer(t)) { skiaBarSync(); return true; }
    if (skiaBuiltinOsd_ && skiaBuiltinOsd_->timer(t)) return true;
    if (modHint_ && modHint_->timer(t)) return true;
    if (osk_.timer(t) || (rotationMenu_ && rotationMenu_->timer(t))) return true;
    if (skiaBar_ && skiaBar_->graceOver(t)) return true;
    if (skiaWidgets_ && skiaWidgets_->timer(t)) { skiaBarSync(); return true; }
    if (skiaControl_ && skiaControl_->timer(t)) {
        skiaBarSync();
        return true;
    }
    if (skiaCal_ && skiaCal_->timer(t)) { skiaBarSync(); return true; }
    if (skiaTrayMenu_ && skiaTrayMenu_->timer(t)) { skiaBarSync(); return true; }
    if (stripMenuTimer(t)) return true;
    if (shortcutsUi_ && shortcutsUi_->timer(t)) { skiaBarSync(); return true; }
    if (iconMenu_ && iconMenu_->timer(t)) { skiaBarSync(); return true; }
    if (mediaLine_.timer(t)) {
        if (skiaBar_) skiaBar_->tick();
        return true;
    }
    if (t && t == recordTimer_) { skiaBarSync(); return true; }
    if (skiaMedia_ && skiaMedia_->timer(t)) { skiaBarSync(); return true; }
    if (skiaStart_ && skiaStart_->timer(t)) { skiaBarSync(); return true; }
    if (skiaPalette_ && skiaPalette_->timer(t)) {
        skiaBarSync();
        return true;
    }
    if (t && t == skiaHoldTimer_) {
        skiaHoldTimer_ = 0;
        if (skiaBar_ && !skiaPressKey_.empty() && skiaBar_->hovered() == skiaPressKey_) {
            skiaHeld_ = true;
            shellOpen("hold", skiaPressKey_);
        }
        return true;
    }
    if (t == skiaClock_) {
        skiaClock_ = host.timerStart(ui::TopBar::msToNextMinute(), false);
        if (skiaBar_) skiaBar_->tick();
        return true;
    }
    return false;
}

// The theme or the pins changed (both files are the shell's), or the app list. (skiaClock_: the bar's UI is on.)
void Interface::skiaBarTick() {
    if (!skiaClock_) return;
    if (apps_) apps_->poll();
    if (trayStore_.reloadIfChanged() && skiaTrayMenu_ && skiaTrayMenu_->isOpen()) {
        for (const svc::SniItem &item : sniItems_) {
            if (item.key == skiaTrayMenu_->itemKey() && trayStore_.isHidden(svc::TrayStore::stableId(item.id, item.title, item.service))) {
                skiaTrayMenu_->close();
                break;
            }
        }
    }
    if (skiaBar_) skiaBarSync();
    skiaBarLook();
    decorationsThemed();
}

void Interface::onCanvasPaint(ms_handle node, const ms_canvas_target &t) {
    stillwater::ui::kit::Ui::setTouchOnly(host.touchOnly());
    const char *who = "carry";
    if (water_) water_->painted(node, t);  // (a popout in a water run: its texture noted)
    if (water_ && water_->owns(node)) who = "water";  // (a compose canvas: compose draws it)
    else if (desktopPaint(node, t)) who = "desktop";
    else if (overlayPaint(node, t)) who = "overlay";
    else if (shotPaint(node, t)) who = "shot";
    else if (notifyPaint(node, t)) who = "notify";
    else if (skiaBar_.paint(node, t, !host.apart())) who = "bar";
    else if (skiaControl_ && node == skiaControl_->canvas()) skiaControl_->paint(t), who = "control";
    else if (skiaCal_ && node == skiaCal_->canvas()) skiaCal_->paint(t), who = "calendar";
    else if (skiaTrayMenu_ && node == skiaTrayMenu_->canvas()) skiaTrayMenu_->paint(t), who = "traymenu";
    else if (stripMenu_ && node == stripMenu_->canvas()) stripMenu_->paint(t), who = "stripmenu";
    else if (shortcutsUi_ && shortcutsUi_->paint(node, t)) who = "shortcuts";
    else if (iconMenu_ && iconMenu_->paint(node, t)) who = "icon menu";
    else if (ext_ && ext_->popoutPaint(node, t)) who = "plugin popout";
    else if (ext_ && skiaBar_ && ext_->flightPaint(skiaBar_, node, t)) who = "plugin window flight";
    else if (skiaMedia_ && node == skiaMedia_->canvas()) skiaMedia_->paint(t), who = "media";
    else if (skiaStart_ && node == skiaStart_->canvas()) skiaStart_->paint(t), who = "start";
    else if (skiaPalette_ && node == skiaPalette_->canvas()) skiaPalette_->paint(t), who = "palette";
    else if (skiaMenu_ && node == skiaMenu_->canvas()) skiaMenu_->paint(t), who = "menu";
    else if (skiaWidgets_ && node == skiaWidgets_->canvas()) skiaWidgets_->paint(t), who = "widgets";
    else if (skiaBuiltinOsd_ && skiaBuiltinOsd_->owns(node)) skiaBuiltinOsd_->paint(node, t), who = "osd";
    else if (osk_.paint(node, t)) who = "keyboard";
    else if (rotationMenu_ && node && node == rotationMenu_->canvas()) rotationMenu_->paint(t), who = "rotation";
    else if (modHint_ && modHint_->owns(node)) modHint_->paint(node, t), who = "modhint";
    else if (agentPill_ && agentPill_->owns(node)) agentPill_->paint(node, t), who = "agent pill";
    else if (speechPill_ && speechPill_->owns(node)) speechPill_->paint(node, t), who = "speech pill";
    else if (skiaSwitcher_ && skiaSwitcher_->owns(node)) skiaSwitcher_->paint(t), who = "switcher";
    else if (frames_ && frames_->owns(node)) frames_->paint(node, t), who = "frames";
    else if (growthPaint(node, t)) who = "growth";
    else carryPaint(node, t);
    statPaint(who, t);
    quiet_ = true;
}

void Interface::statPaint(const char *who, const ms_canvas_target &t) {
    PaintStat &st = paintStats_[who];
    ++st.n;
    for (uint32_t i = 0; i < t.ndamage; ++i) st.px += uint64_t(std::max(0, t.damage[i].w)) * uint64_t(std::max(0, t.damage[i].h));
}

bool Interface::skiaGpuFdReady(ms_handle watch) { return gpu_ && gpu_->fdReady(watch); }

bool Interface::onCanvasCompose(ms_handle node, const ms_canvas_target &t, const ms_canvas_backdrop &b) {
    return water_ && water_->owns(node) && water_->compose(node, t, b);
}

void Interface::skiaBarUnload(std::ostream &o) {
    waterStop();  // its overlays go, the popouts shown as they are
    // Their nodes go (they close with a reload; nothing to carry).
    skiaMenuStop();
    delete skiaBuiltinOsd_;  // the new version asks the shell for its placement again
    skiaBuiltinOsd_ = nullptr;
    osk_.stop();
    rotationMenu_.reset();
    delete modHint_;
    modHint_ = nullptr;
    delete agentPill_;
    agentPill_ = nullptr;
    delete speechPill_;
    speechPill_ = nullptr;
    delete skiaSwitcher_;
    skiaSwitcher_ = nullptr;
    delete skiaWidgets_;
    skiaWidgets_ = nullptr;
    polkitStop();
    overlayStop();
    notifyStop();
    shotStop();  // an open editor closes with a reload (its capture isn't carried)
    delete skiaControl_;
    skiaControl_ = nullptr;
    delete shortcutsUi_;
    shortcutsUi_ = nullptr;
    delete iconMenu_;
    iconMenu_ = nullptr;
    mediaLine_.stop();
    if (recordTimer_) host.timerCancel(recordTimer_);
    recordTimer_ = 0;
    delete skiaCal_;
    skiaCal_ = nullptr;
    delete skiaTrayMenu_;
    skiaTrayMenu_ = nullptr;
    stripMenuStop();
#ifdef MYSHELL_HAVE_SDBUS
    if (sniWatch_) host.fdUnwatch(sniWatch_);
    sniWatch_ = 0;
    sniWatcher_.reset();
    if (trayMenuWatch_) host.fdUnwatch(trayMenuWatch_);
    trayMenuWatch_ = 0;
    trayMenuBus_.reset();
#endif
    sniItems_.clear();
    delete skiaMedia_;
    skiaMedia_ = nullptr;
    delete skiaStart_;
    skiaStart_ = nullptr;
    delete skiaPalette_;  // the mirror is stashed (ipc/palette.cpp); an open palette closes
    skiaPalette_ = nullptr;
    apps_.reset();
    if (skiaBar_) {
        o << "skiabar\t" << skiaBarCarried(skiaBar_->stash()) << '\n';
        skiaBar_.drop(!host.apart());  // in the core the next version adopts its nodes
    }
    // After the bar: an installable style's code goes with it.
    delete barStyles_;
    barStyles_ = nullptr;
    // Skia's GPU state goes with the GL context current.
    if (gpu_) {
        host.glMakeCurrent();
        delete gpu_;
        gpu_ = nullptr;
    }
}

// In a process of its own a version's nodes end with it (plugin/split/relay.cpp keeps their last picture up until the
// next one has drawn): the bar's canvases aren't handed on then, nor taken from a version that did. A bar that adopted
// one drew into a canvas that was gone. What else a plugin's bar stashed ("wasm CANVAS BYTES [STRIP GLASS]") goes on.
std::string Interface::skiaBarCarried(std::string_view stash) const {
    if (!host.apart()) return std::string(stash);
    std::istringstream in{std::string(stash)};
    std::string tag, canvas, bytes;
    if (!(in >> tag >> canvas) || tag != "wasm") return "0";
    in >> bytes;
    return "wasm 0 " + bytes;
}

void Interface::skiaBarRestore(std::string_view rest) {
    skiaBarOn_ = true;
    skiaBarStash_ = skiaBarCarried(rest);
}

// ---- the volume and brightness OSD (shell_ui/prompts/builtin_display_osd.hpp) --------------------------------

void Interface::builtinOsdSync(const ui::Theme &theme) {
    oskSync(theme);
    if (modHint_) {
        ui::ModifierHintConfig hc;
        hc.theme = theme;
        hc.screenWidth = world.output.rect.w;
        hc.screenHeight = world.output.rect.h;
        hc.scale = world.output.scale > 0 ? world.output.scale : 1.0;
        hc.z = heights_.zFor(3.f);
        hc.bottomInset = !topBarLayout() && sideBarEdge() == 2 ? float(effectiveDockWidth()) + 5.f : 0.f;
        modHint_->update(hc);
        modHint_->setGlass(ui::hero::glassMaterial(theme, windowsOnScreen(), modHint_->box()));
    }
    if (agentPill_) {
        ui::AgentPillConfig ac;
        ac.theme = theme;
        ac.screenWidth = world.output.rect.w;
        ac.scale = world.output.scale > 0 ? world.output.scale : 1.0;
        ac.z = heights_.zFor(3.f);
        ac.top = float(std::max(0, world.output.usable.y));
        agentPill_->update(ac);
        agentPill_->setGlass(ui::hero::glassMaterial(theme, windowsOnScreen(), agentPill_->box()));
        webAgentPill();  // (a bar made again begins without it)
        if (speechPill_) {
            ac.top += float(agentPill_->box().h) + 8.f;  // below that one's place: neither jumps as the other comes
            ac.icon = speech_.dictating() ? "mic" : "volume_up";
            speechPill_->update(ac);
            speechPill_->setGlass(ui::hero::glassMaterial(theme, windowsOnScreen(), speechPill_->box()));
            speechPill();
        }
    }
    switcherUiSync(theme);
    if (!skiaBuiltinOsd_) return;
    ui::BuiltinDisplayOsdConfig oc;
    oc.theme = theme;
    oc.screenWidth = world.output.rect.w;
    oc.screenHeight = world.output.rect.h;
    oc.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    oc.z = heights_.zFor(3.f);  // Theme.heightNotice: over the popouts
    // Above the keys only where there are keys: with an external main monitor it's the centred one.
    oc.alignToKeys = osdAlignToKeys_ && !world.outputs.empty() && panelConnector(world.outputs.front().name);
    oc.keySizePx = osdKeySize_;
    oc.leftOffsetPx = osdLeft_;
    oc.bottomInset = !topBarLayout() && sideBarEdge() == 2 ? float(effectiveDockWidth()) + 5.f : 0.f;  // above a bottom bar
    oc.preview = osdPreview_ && oc.alignToKeys;  // it's for lining the cards up
    skiaBuiltinOsd_->update(oc);
    for (auto id : {ui::BuiltinDisplayOsd::Brightness, ui::BuiltinDisplayOsd::Volume})
        skiaBuiltinOsd_->setGlass(id, ui::hero::glassMaterial(theme, windowsOnScreen(), skiaBuiltinOsd_->box(id)));
    // The shell's OsdPopout stands down while this one draws (DesktopShell.qml osdByCompositor).
    if (!builtinOsdFlag_) {
        builtinOsdFlag_ = true;
        broadcast("EVENT:SHELL_FLAG skia_builtin_osd 1");
    }
}

// The modifiers the core holds for the next key (MS_KEY_LATCHED); Caps Lock flipped by a double-tapped Shift.
void Interface::modHintLatched(uint32_t mods) {
    if (!modHint_) return;
    modHint_->latched(mods);
    if (mods) skiaBarSync();  // its glass for where it is now (builtinOsdSync)
}

void Interface::speechPillShow(const std::string &step) {
    if (!speechPill_) return;
    if (step.empty()) return speechPill_->hide();
    const bool came = std::exchange(speechIcon_, speech_.dictating() ? 2 : 1) != (speech_.dictating() ? 2 : 1);
    speechPill_->show(step, false);
    if (came) skiaBarSync();  // its icon, its glass
}

std::string Interface::speechPillMsg() const { return speechPill_ ? speechPill_->describe() : "no pill (the Skia bar is off)"; }

void Interface::agentPillShow(const std::string &step, bool paused, const std::string &button, bool cross) {
    if (!agentPill_) return;
    if (step.empty()) agentPill_->hide();
    else agentPill_->show(step, paused, button, cross);
}

std::string Interface::agentPillMsg() const { return agentPill_ ? agentPill_->describe() : "no pill (the Skia bar is off)"; }

void Interface::modHintCaps(bool on) {
    if (modHint_) modHint_->capsLock(on);
}

std::string Interface::modHintMsg() const {
    std::string s = "held " + std::to_string(latchedMods_) + (stickyKeysOn() ? " sticky on" : " sticky off") +
                    (gameWhy_.empty() ? "" : " game (" + gameWhy_ + ")") + (gameKeysOff() ? " keys-off" : "");
    for (const char *k : {"sticky_ms", "shift_caps", "caps_key", "debounce_ms"})
        if (auto it = settings_.input.find(k); it != settings_.input.end()) s += std::string(" ") + k + "=" + it->second;
    return s + "\n" + (modHint_ ? modHint_->describe() : std::string("no pill (the Skia bar is off)"));
}

// ---- the Alt+Tab window switcher overlay (shell_ui/launcher/switcher_ui.hpp) ------------------------------

void Interface::switcherUiSync(const ui::Theme &theme) {
    if (!skiaSwitcher_) return;
    ui::SwitcherConfig sc;
    sc.theme = theme;
    sc.screenWidth = world.output.rect.w;
    sc.screenHeight = world.output.rect.h;
    sc.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    sc.z = heights_.zFor(2.f);
    sc.windowRadius = look_.windowRadius > 0 ? float(look_.windowRadius) : 18.0f;
    skiaSwitcher_->update(sc);
    if (skiaSwitcher_->shown()) {
        const uint32_t mat = (theme.glass || ui::hero::translucentBar(theme))
                                 ? ui::hero::backdropMaterial(windowsOnScreen(), skiaSwitcher_->box())
                                 : uint32_t(MS_MATERIAL_NONE);
        skiaSwitcher_->setGlass(mat);
    }
}

void Interface::switcherUiShow() {
    if (!switcher_.active || switcher_.list.empty()) return;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    if (!skiaSwitcher_) {
        skiaSwitcher_ = new ui::SwitcherUi(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
        skiaSwitcher_->setSelectHandler([this](int idx) { switcherSelect(idx); });
    }
    static ui::Theme theme;
    static int64_t themeStamp = -1;
    if (const int64_t stamp = ui::themeStamp(); stamp != themeStamp) {
        themeStamp = stamp;
        ui::Theme t;
        if (ui::loadTheme(t)) theme = t;
    }
    switcherUiSync(theme);

    std::shared_ptr<const svc::AppCatalog> cat = apps_ ? apps_->get() : nullptr;
    std::vector<ui::SwitcherItem> items;
    items.reserve(switcher_.list.size());
    for (uint64_t id : switcher_.list) {
        auto it = world.windows.find(id);
        if (it == world.windows.end()) continue;
        const Window &w = it->second;
        ui::SwitcherItem item;
        item.id = id;
        item.appId = w.appId;
        item.appName = w.appId;
        item.icon = w.appId;
        item.title = w.title;
        item.workspace = w.workspace;
        if (cat) {
            if (const svc::AppEntry *e = cat->findLoose(w.appId)) {
                if (!e->name.empty()) item.appName = e->name;
                // (a file's path, as Chrome's web apps have, is no icon name: found by the entry instead)
                if (!e->iconName.empty()) item.icon = e->iconName.front() == '/' ? e->key() : e->iconName;
            }
        }
        items.push_back(std::move(item));
    }
    if (items.empty()) return;
    skiaSwitcher_->show(std::move(items), switcher_.index);
    const uint32_t mat = (theme.glass || ui::hero::translucentBar(theme))
                             ? ui::hero::backdropMaterial(windowsOnScreen(), skiaSwitcher_->box())
                             : uint32_t(MS_MATERIAL_NONE);
    skiaSwitcher_->setGlass(mat);
    switcherRingSync(true);
}

void Interface::switcherUiHide() {
    if (skiaSwitcher_) skiaSwitcher_->hide();
    switcherRingSync(false);
}

// The picked window's outline: the selected tile's stroke (primary at 0.75, 1.5 px), faded in and
// out on the same default curve as the switcher's card (SwitcherUi::place), moved to the next pick.
void Interface::switcherRingSync(bool shown) {
    if (!shown) {
        if (switcherRing_) host.nodeSet(switcherRing_, Node().opacity(0.f));
        switcherRingWin_ = 0;
        return;
    }
    auto it = world.windows.find(switcher_.list[switcher_.index]);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    const ui::kit::Palette &P = themePalette();
    const uint32_t space = w.output ? MS_SPACE_OUTPUT(w.output) : w.workspace;
    const float radius = look_.windowRadius > 0 ? float(look_.windowRadius) : 18.0f;
    const bool fresh = !switcherRing_ || !switcherRingWin_;
    if (!switcherRing_) switcherRing_ = host.nodeCreate(MS_NODE_OUTLINE);
    if (fresh) {
        // Starts invisible on the window, then fades in like the card.
        host.nodeSet(switcherRing_, Node().rect(w.rect.x, w.rect.y, w.rect.w, w.rect.h).space(space).opacity(0.f)
                                        .shadow(false).catchPointer(false).instant());
    }
    Node n;
    n.rect(w.rect.x, w.rect.y, w.rect.w, w.rect.h).space(space).radius(radius)
        .z(heights_.window + 0.05f).order(heights_.zFor(2.f) - 0.01f)
        .color(P.primary.r, P.primary.g, P.primary.b, P.primary.a * 0.75f).color2(0, 0, 0, 0).ring(1.5f).opacity(1.f);
    if (!fresh && switcherRingWin_ != w.id) n.curve(MS_CURVE_WINDOW_RESIZE);
    host.nodeSet(switcherRing_, n);
    switcherRingWin_ = w.id;
}

// SHELL_OSD show <kind> <action|-> <value> <muted 0|1> <boosted 0|1>
//           place <keySizePx> <leftOffsetPx>
//           align 0|1    above the keys (a Chromebook's), else centred
//           preview 0|1
void Interface::builtinOsdCommand(std::string_view argsView) {
    std::istringstream args{std::string(argsView)};
    std::string verb;
    args >> verb;
    if (verb == "place") {
        int key = osdKeySize_, left = osdLeft_;
        args >> key >> left;
        osdKeySize_ = std::clamp(key, 24, 160);
        osdLeft_ = std::max(-1, left);
        skiaBarSync();
    } else if (verb == "align") {
        int on = 0;
        args >> on;
        osdAlignToKeys_ = on != 0;
        skiaBarSync();
    } else if (verb == "preview") {
        int on = 0;
        args >> on;
        osdPreview_ = on != 0;
        skiaBarSync();
    } else if (verb == "show" || verb == "set") {
        // set: the values only (the preview's live numbers), no card brought up.
        std::string kind, action;
        int value = 0, muted = 0, boosted = 0;
        args >> kind >> action >> value >> muted >> boosted;
        if (action == "-") action.clear();
        if (skiaBuiltinOsd_) skiaBuiltinOsd_->show(kind, action, value, muted != 0, boosted != 0, verb == "show");
    }
}

namespace {
// The level of a sysfs class entry (backlight, leds) in percent of its max: the first entry by
// name containing `match` ("" any), or `dir` itself when given. -1 when there is none.
int sysPercent(const char *cls, const char *match, const char *dir) {
    std::string path = dir && *dir ? dir : "";
    if (path.empty()) {
        std::vector<std::string> names;
        if (DIR *d = ::opendir(cls)) {
            while (struct dirent *e = ::readdir(d))
                if (e->d_name[0] != '.' && std::strstr(e->d_name, match)) names.emplace_back(e->d_name);
            ::closedir(d);
        }
        if (names.empty()) return -1;
        std::sort(names.begin(), names.end());
        path = std::string(cls) + "/" + names.front();
    }
    auto readInt = [](const std::string &p) {
        std::ifstream f(p);
        long v = -1;
        return f >> v ? v : -1L;
    };
    const long max = readInt(path + "/max_brightness"), cur = readInt(path + "/brightness");
    if (max <= 0 || cur < 0) return -1;
    return int(std::lround(100.0 * double(cur) / double(max)));
}
}  // namespace

void Interface::osdKeyArm(const char *kind, const char *action, const std::string &kbdDeviceId) {
    if (!skiaBuiltinOsd_) return;  // the Skia bar is off: no cards to draw
    osdKeyKind_ = kind;
    osdKeyAction_ = action;
    osdKbdDeviceId_ = kbdDeviceId;
    osdKeyShown_ = false;
    if (osdKeyTimer_) host.timerCancel(osdKeyTimer_);
    // After the step: wpctl and the backlight scripts take a moment, the audio status follows
    // PulseAudio's event.
    osdKeyTimer_ = host.timerStart(120, false);
}

void Interface::osdShowKbd(const char *action, int value) {
    if (!skiaBuiltinOsd_ || value < 0) return;
    if (osdKeyTimer_) {
        host.timerCancel(osdKeyTimer_);
        osdKeyTimer_ = 0;
    }
    skiaBuiltinOsd_->show("kbd_backlight", action, value, false, false, true);
}

bool Interface::osdKeyTimer(ms_handle t) {
    if (!t || t != osdKeyTimer_) return false;
    osdKeyTimer_ = 0;
    if (!skiaBuiltinOsd_) return true;
    int value = -1;
    bool muted = false, boosted = false;
    if (osdKeyKind_ == "volume") {
        if (uiStatus_.audio.present) value = uiStatus_.audio.outVolume, muted = uiStatus_.audio.outMuted;
    } else if (osdKeyKind_ == "brightness") {
        if (const std::string mon = keyBrightnessMonitor(); !mon.empty()) {
            value = brightness_->percent(mon);  // the main monitor's, by DDC/CI (glue/brightness_glue.cpp)
        } else {
            // The level on screen (boosted or normal, as adaptive brightness has it).
            value = sysPercent("/sys/class/backlight", "", std::getenv("MYSHELL_BACKLIGHT_DIR"));
            boosted = ab_ && ab_->boostedNow();
        }
    } else {
        value = stillwater::util::kbdBacklightPercent(osdKbdDeviceId_);
    }
    if (value < 0) return true;
    skiaBuiltinOsd_->show(osdKeyKind_, osdKeyAction_, value, muted, boosted, !osdKeyShown_);
    if (skiaControl_ && skiaControl_->isOpen()) skiaBarSync();
    // Once more a little later, values only: a slow round trip lands on the card.
    if (!osdKeyShown_) osdKeyShown_ = true, osdKeyTimer_ = host.timerStart(300, false);
    return true;
}

// msg plugin osd                        where the cards are
// msg plugin osd <kind> <value> [muted] [boosted]
// msg plugin osd align on|off  ·  preview on|off  ·  place <keySizePx> <leftOffsetPx>
std::string Interface::builtinOsdMsg(std::string_view arg) {
    if (!skiaBuiltinOsd_) return "no built-in display OSD (the Skia bar is off)";
    std::istringstream in{std::string(arg)};
    std::string first;
    in >> first;
    if (first.empty()) return skiaBuiltinOsd_->describe();
    if (first == "preview" || first == "align") {
        std::string on;
        in >> on;
        builtinOsdCommand(first + " " + (on == "on" || on == "1" ? "1" : "0"));
    } else if (first == "place") {
        builtinOsdCommand(arg);
    } else {
        int value = 50;
        in >> value;
        bool muted = false, boosted = false;
        for (std::string w; in >> w;) muted |= w == "muted", boosted |= w == "boosted";
        if (first != "brightness" && first != "kbd_backlight" && first != "volume") return "kind: brightness | kbd_backlight | volume";
        skiaBuiltinOsd_->show(first, "", value, muted, boosted);
    }
    return skiaBuiltinOsd_->describe();
}

// ---- plugins' shortcuts (a "shortcut" slot opener: the bar's quick row, the control centre) ----

std::string Interface::quickIcon(const std::string &id) const {
    if (id.rfind("ext:", 0) != 0) return quickGlyph(id);
    if (!ext_) return {};
    for (const ext::BarButton &b : ext_->shortcuts())
        if (b.key == id) {
            return !b.icon.empty() ? b.icon : "extension";  // a glyph, or the package's picture (a checked path: ext_host barIcon)
        }
    return {};  // no such plugin enabled: not shown
}

// A plugin's shortcut ("ext:<package>/<widget>"): its app toggled out of `barKey`'s button ("": its
// pinned button, else the control square). False when no enabled plugin has it.
bool Interface::extShortcutRun(const std::string &id, const std::string &barKey) {
    if (!ext_ || quickIcon(id).empty()) return false;
    return ext_->barClick(id, launchFrom(skiaBar_, !barKey.empty() ? barKey : extShortcutKey(id)));
}

std::string Interface::extShortcutKey(const std::string &id) const {
    const auto it = extShortcutKeys_.find(id);
    return it != extShortcutKeys_.end() ? it->second : overflowKey();
}

// ---- the multiwidget popout (shell_ui/popouts/widgets_popout.hpp) -------------------------------------------

std::string Interface::barQuickAction(const std::string &key) const {
    if (key.rfind("sc:", 0) == 0) return key.substr(3);
    if (key.rfind("quick:", 0) != 0) return {};
    try {
        const std::vector<std::string> shown = shownBarActions();  // the keys count the icons shown
        const size_t i = std::stoul(key.substr(6));
        if (i < shown.size()) return shown[i];
    } catch (...) {
    }
    return {};
}

void Interface::barOpenWidgets(const std::string &key, bool clipboard) {
    if (!skiaWidgets_ || !skiaBar_) return;
    broadcast("EVENT:SHELL_OPEN close panels");
    skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    if (skiaControl_) skiaControl_->close();
    if (clipboard) skiaWidgets_->request(launchFrom(skiaBar_, key), "clipboard");
    else skiaWidgetsToggle(key);
}

void Interface::skiaWidgetsToggle(const std::string &key) {
    if (!skiaWidgets_) return;
    if (skiaWidgets_->isOpen()) {
        skiaWidgets_->close();
        return;
    }
    skiaWidgets_->open(launchFrom(skiaBar_, !key.empty() ? key : !widgetsKey_.empty() ? widgetsKey_ : overflowKey()));
}

void Interface::skiaWidgetsCommand(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb;
    in >> verb;
    if (!skiaWidgets_) return;
    const std::string from = !widgetsKey_.empty() ? widgetsKey_ : overflowKey();
    if (verb == "toggle") {
        skiaWidgetsToggle("");
    } else if (verb == "open") {
        std::string tab;
        in >> tab;
        skiaWidgets_->request(launchFrom(skiaBar_, from), tab);
    }
}

bool Interface::skiaWidgetsGrabEnd() { return skiaWidgets_ && skiaWidgets_->grabEnd(); }

void Interface::clipboardGrew() {
    ++clips_;
    skiaWidgetsClipboardOwner();
    skiaBarSync();
}

void Interface::skiaWidgetsClipboardOwner() {
    if (skiaWidgets_) skiaWidgets_->onClipboardOwner();
}

std::string Interface::skiaBarCommand(std::string_view arg) {
    // skiabar target <key>: where a bar target is (output px), to click it (for tests).
    if (arg.rfind("target ", 0) == 0) {
        ms_rect r{};
        const std::string key(arg.substr(7));
        if (key == "home" && homeIcon_.w > 0) r = homeIcon_;
        else if (key == "card:widgets" && skiaWidgets_) r = skiaWidgets_->box();
        else if (key == "card:media" && skiaMedia_ && skiaMedia_->isOpen()) r = skiaMedia_->box();
        else if (key == "card:menu" && stripMenu_ && stripMenu_->isOpen()) r = stripMenu_->box();
        else if (key == "card:menu" && stripOwnUp()) r = ext_->popoutBox();
        else if (key.rfind("win:", 0) == 0) {
            for (const auto &[id, icon] : winIcons_)
                if (key == "win:" + std::to_string(id)) r = icon;
        } else if (key.rfind("flt:", 0) == 0) {  // a floating container's tile (reported as a tray tile)
            for (const auto &[id, t] : minTiles_)
                if (key == "flt:" + std::to_string(id)) r = t.rect;
        }
        if (r.w <= 0 && (!skiaBar_ || !skiaBar_->targetRect(key, r))) return "no target " + std::string(arg.substr(7));
        return std::to_string(r.x) + " " + std::to_string(r.y) + " " + std::to_string(r.w) + " " + std::to_string(r.h);
    }
    if (arg == "menus") return stripMenuMsg();  // the app's menu titles on a plugin's bar, and the open one's rows
    // skiabar widgets [key]: the multiwidget popout toggled as from that bar key (for tests).
    if (arg == "widgets" || arg.rfind("widgets ", 0) == 0) {
        if (!skiaWidgets_) return "no widgets popout";
        skiaWidgetsToggle(arg.size() > 8 ? std::string(arg.substr(8)) : std::string());
        const ms_rect b = skiaWidgets_->box();
        return skiaWidgets_->isOpen() ? "widgets popout open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h)
                                      : "widgets popout closed";
    }
    // skiabar shortcut-key <id>: a plugin shortcut's bar key (its pinned button), "" if not pinned.
    if (arg.rfind("shortcut-key ", 0) == 0) {
        const auto it = extShortcutKeys_.find(svc::launcher::currentAction(std::string(arg.substr(13))));
        return it != extShortcutKeys_.end() ? it->second : std::string();
    }
    // skiabar shortcut-icon <id>: what the bar draws for a shortcut (a glyph, or a picture's path).
    if (arg.rfind("shortcut-icon ", 0) == 0) return quickIcon(svc::launcher::currentAction(std::string(arg.substr(14))));
    // skiabar shortcut <id> [key]: a plugin shortcut run as from that bar key (for tests).
    if (arg.rfind("shortcut ", 0) == 0) {
        std::istringstream in{std::string(arg.substr(9))};
        std::string id, key;
        in >> id >> key;
        return extShortcutRun(svc::launcher::currentAction(id), key) ? "asked" : "no such shortcut";
    }
    // skiabar menu <key>: an app icon's menu, as its right click does (for tests).
    if (arg.rfind("menu ", 0) == 0) {
        // The card over the icon; the islands: grown out of the dock.
        std::string kind, id;
        const std::string key(arg.substr(5));
        if (iconMenuBar()) {
            if (dockTargetOf(key, apps_ ? apps_->get() : nullptr, kind, id)) iconMenuOpen(key, kind, id, false);
            return iconMenuMsg();
        }
        auto *side = dynamic_cast<ui::SideBar *>(skiaBar_.view());
        return side && side->openMenuFor(std::string(arg.substr(5))) ? "menu " + std::string(arg.substr(5)) : "no such dock icon";
    }
    // skiabar control [tab|close]: the Control menu opened as from its icon's click (for tests).
    if (arg == "control" || arg.rfind("control ", 0) == 0) {
        if (!skiaControl_) return "no control sheet";
        const std::string v = arg.size() > 8 ? std::string(arg.substr(8)) : std::string();
        if (v == "close") {
            skiaControl_->close();
        } else {
            if (skiaCal_) skiaCal_->close();
            if (skiaMedia_) skiaMedia_->close();
            if (!skiaControl_->isOpen()) {
                launchSheet(skiaBar_, v.empty() || v == "overview" ? "square" : "status:" + v, skiaControl_, skiaStart_, skiaCal_, skiaMedia_);
                if (brightness_) brightness_->refresh();
            }
            skiaControl_->open(v.empty() ? "overview" : v);
        }
        skiaBarSync();
        const ms_rect b = skiaControl_->box();
        return skiaControl_->isOpen() ? "control open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "control closed";
    }
    if (arg == "state") return barRightMsg();  // the right end: what is open and where, the icons shown (for tests)
    // skiabar shortcuts [close]: the shortcuts' popout at the more button.
    if (arg == "shortcuts" || arg.rfind("shortcuts ", 0) == 0) return shortcutsMsg(arg.size() > 10 ? std::string(arg.substr(10)) : std::string());
    // skiabar media [close]: the media popout opened/closed (for tests).
    if (arg == "media" || arg.rfind("media ", 0) == 0) {
        if (!skiaMedia_) return "no media popout";
        const std::string v = arg.size() > 6 ? std::string(arg.substr(6)) : std::string();
        if (v == "close") {
            skiaMedia_->close();
        } else {
            if (skiaCal_) skiaCal_->close();
            if (skiaStart_) skiaStart_->close();
            if (skiaControl_) skiaControl_->close();
            if (!skiaMedia_->isOpen()) launchSheet(skiaBar_, "media", skiaMedia_, skiaCal_, skiaPalette_, skiaStart_, skiaControl_);
            skiaMedia_->open();
        }
        skiaBarSync();
        const ms_rect b = skiaMedia_->box();
        return skiaMedia_->isOpen() ? "media open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "media closed";
    }
    // skiabar water: the islands popouts' water runs (shell_ui/bar/water.hpp).
    if (arg == "water") return water_ ? water_->status() : std::string("water: off");
    // skiabar restart: the bar alone, made anew. skiabar break: into a canvas that is gone (for tests: the health check's to mend).
    if (arg == "restart" || arg == "break") {
        if (!skiaBar_) return "no bar";
        skiaBarRemake(arg == "break");
        return "skia bar on (canvas " + std::to_string(skiaBar_ ? skiaBar_->canvas() : 0) + ")";
    }
    // skiabar: how it is. (It turned the bar on or off once: a question mustn't.)
    if (arg != "on" && arg != "off")
        return std::string("skia bar ") + (skiaBar_ ? "on (canvas " + std::to_string(skiaBar_->canvas()) + ")" + (skiaBar_.drawn() ? " drawn" : " not drawn yet") +
                                                          (skiaBar_.remade() ? ", made again " + std::to_string(skiaBar_.remade()) + " times" : "")
                                           : skiaBarParked_ ? "parked" : "off");
    const bool on = arg == "on";
    if (!host.canCanvas()) return "this core has no canvases";
    if (std::ofstream out(accountConfigPath("skia_bar.conf")); out) out << (on ? "on" : "off") << '\n';
    if (on) {
        skiaBarStart();
        return "skia bar on (canvas " + std::to_string(skiaBar_ ? skiaBar_->canvas() : 0) + ")";
    }
    skiaBarStop();
    return "skia bar off";
}

// ---- the command palette's popout (shell_ui/launcher/command_palette.hpp) ------------------------------------

void Interface::paletteToggle() {
    if (!skiaPalette_) return;
    if (skiaPalette_->isOpen()) {
        skiaPalette_->close();
        skiaBarSync();
        return;
    }
    // One panel at a time: the shell's own close, ours.
    barCardsClose();
    broadcast("EVENT:SHELL_OPEN close panels");
    if (skiaBar_) skiaBar_->closeMenu();
    if (skiaStart_) skiaStart_->close();
    if (skiaControl_) skiaControl_->close();
    if (skiaCal_) skiaCal_->close();
    if (skiaMedia_) skiaMedia_->close();
    // The top bar: out of the middle segment, taking the clock's popout's sheet over.
    launchSheet(skiaBar_, topBarLayout() ? "clock" : "", skiaPalette_, skiaCal_, skiaMedia_, skiaStart_, skiaControl_);
    skiaPalette_->open();
    skiaBarSync();
}

bool Interface::paletteUiCommand(const std::string &verb, const std::string &text) {
    if (!skiaPalette_ || !paletteFlag_) return false;
    if (verb == "close") skiaPalette_->close();
    else if (verb == "toggle") paletteToggle();
    else if (verb == "open") {
        if (!skiaPalette_->isOpen()) paletteToggle();
        if (!text.empty()) skiaPalette_->pasted(text);
    }
    return true;
}

bool Interface::paletteUiOpen() const { return skiaPalette_ && skiaPalette_->isOpen(); }

bool Interface::paletteUiClose() {
    if (!skiaPalette_ || !skiaPalette_->isOpen()) return false;
    skiaPalette_->close();  // the controller is reset once the sheet is gone
    skiaBarSync();
    return true;
}

bool Interface::paletteUiTimer(const std::string &mode, const std::string &key) {
    // A timer or a schedule: its card opens over the list, in the palette ("set" <key>,
    // "repeat" <key>: a new schedule, "schedule" <id>: that one).
    if (skiaPalette_ && skiaPalette_->isOpen()) {
        skiaBarSync();  // the settings' values as they are now
        if (mode == "schedule" ? skiaPalette_->openSchedule(key) : skiaPalette_->openTimer(key, mode == "repeat")) return true;
    }
    if (!skiaCal_) return false;
    // The palette's sheet turns into the clock's popout (the same segment in the top bar).
    if (skiaPalette_) skiaPalette_->close();
    if (skiaMedia_) skiaMedia_->close();
    launchSheet(skiaBar_, topBarLayout() ? "clock" : "", skiaCal_, skiaPalette_, skiaMedia_, skiaStart_, skiaControl_);
    // Its editor has no schedules: the running timers then.
    skiaCal_->openTimers(mode == "set" ? key : std::string());
    skiaBarSync();
    return true;
}

void Interface::paletteUiRefresh() {
    if (skiaPalette_) skiaPalette_->refresh();
}

void Interface::paletteKeyUp(uint32_t sym) {
    if (skiaPalette_) skiaPalette_->keyUp(sym);
}

// wl-paste is done: its text goes into the search box.
bool Interface::paletteProcessExit(ms_handle process, int32_t status) {
    if (!process || process != palettePaste_) return false;
    palettePaste_ = 0;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    const std::string path = std::string(rt && *rt ? rt : "/tmp") + "/myshell-palette-" + std::to_string(getpid()) + "-paste";
    std::string text;
    if (std::ifstream f(path, std::ios::binary); f) text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    std::remove(path.c_str());
    if (status == 0 && skiaPalette_) skiaPalette_->pasted(text);
    return true;
}

#else  // no Skia: the command explains, nothing else exists

void Interface::skiaBarStart() {}
void Interface::skiaIconsChanged() {}
void Interface::skiaBarStop() {}
void Interface::skiaBarMake() {}
void Interface::skiaBarRemake(bool) {}
void Interface::skiaBarLook() {}
void Interface::skiaBarSync() {}
bool Interface::gestureSliding() const { return false; }
void Interface::skiaBarPointer(double, double) {}
void Interface::skiaMenuEdge(bool) {}
void Interface::skiaMenuStart() {}
void Interface::skiaMenuStop() {}
void Interface::skiaMenuSync(const ui::Theme &, float) {}
void Interface::menuBusTarget() {}
void Interface::menuBusReady() {}
void Interface::atspiBusReady() {}
void Interface::skiaBarButton(uint32_t, bool) {}
bool Interface::skiaBarAxis(double, int32_t, uint32_t) { return false; }
bool Interface::skiaBarTimer(ms_handle) { return false; }
bool Interface::skiaSettled(ms_handle) { return false; }
bool Interface::barAttachAt(const ms_rect &, ui::hero::Attach &) const { return false; }
bool Interface::barTouchDrag(const ms_gesture &) { return false; }
bool Interface::skiaGpuFdReady(ms_handle) { return false; }
void Interface::skiaBarTick() {}
bool Interface::skiaCalendarKey(uint32_t, uint32_t) { return false; }
void Interface::onCanvasPaint(ms_handle node, const ms_canvas_target &t) {}
void Interface::statPaint(const char *, const ms_canvas_target &) {}
void Interface::skiaBarUnload(std::ostream &) {}
void Interface::skiaDockTile(uint64_t, ms_rect, bool, int, int, const ui::Rgba &) {}
bool Interface::skiaDrawsDock() const { return false; }
void Interface::skiaTileLanded(uint64_t, bool) {}
void Interface::skiaTileIcon(uint64_t) {}
void Interface::skiaTileIconComing(uint64_t) {}
void Interface::barFlightClose(ms_handle) {}
std::string Interface::extShortcutKey(const std::string &) const { return {}; }
std::string Interface::quickIcon(const std::string &id) const { return id.rfind("ext:", 0) == 0 ? std::string() : id; }  // no bar: only plugins' are unknown
bool Interface::extShortcutRun(const std::string &, const std::string &) { return false; }
void Interface::skiaWidgetsToggle(const std::string &) {}
void Interface::skiaWidgetsCommand(std::string_view) {}
bool Interface::skiaWidgetsGrabEnd() { return false; }
void Interface::skiaWidgetsClipboardOwner() {}
void Interface::clipboardGrew() {}
void Interface::builtinOsdCommand(std::string_view) {}
void Interface::osdKeyArm(const char *, const char *, const std::string &) {}
void Interface::osdShowKbd(const char *, int) {}
void Interface::skiaControlOpen(const std::string &) {}
bool Interface::osdKeyTimer(ms_handle) { return false; }
std::string Interface::builtinOsdMsg(std::string_view) { return "built without Skia"; }
void Interface::builtinOsdSync(const ui::Theme &) {}
void Interface::modHintLatched(uint32_t) {}
void Interface::modHintCaps(bool) {}
void Interface::agentPillShow(const std::string &, bool, const std::string &, bool) {}
std::string Interface::agentPillMsg() const { return "built without Skia"; }
std::string Interface::modHintMsg() const { return "built without Skia"; }
void Interface::switcherUiSync(const ui::Theme &) {}
void Interface::switcherUiShow() {}
void Interface::switcherUiHide() {}
void Interface::switcherRingSync(bool) {}
void Interface::skiaToggleStart() { broadcast("EVENT:TOGGLE_APPS"); }
void Interface::paletteToggle() {}
bool Interface::paletteUiCommand(const std::string &, const std::string &) { return false; }
bool Interface::paletteUiOpen() const { return false; }
bool Interface::paletteUiClose() { return false; }
bool Interface::paletteUiTimer(const std::string &, const std::string &) { return false; }
void Interface::paletteUiRefresh() {}
void Interface::paletteKeyUp(uint32_t) {}
bool Interface::paletteProcessExit(ms_handle, int32_t) { return false; }
void Interface::skiaBarRestore(std::string_view) {}
std::string Interface::skiaBarCarried(std::string_view stash) const { return std::string(stash); }
std::string Interface::skiaBarCommand(std::string_view) {
    (void)skiaBarConfigured;
    (void)readShellPins;
    (void)fileStamp;
    (void)lower;
    return "built without Skia (scripts/skia-build.sh, then rebuild the plugin)";
}

#endif

}  // namespace stillwater::iface
