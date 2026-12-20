#include "app.hpp"
#include "pointer_prefs.hpp"
#include "services/launcher.hpp"
#include "util/json.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <unistd.h>

namespace settings {
using namespace kit;

namespace {

namespace fs = std::filesystem;

std::string configRoot() {
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    if (cfg && *cfg) return cfg;
    const char *home = std::getenv("HOME");
    return (home && *home) ? (std::string(home) + "/.config") : std::string();
}

std::string telemetryConfPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/MyShell/TelemetryService.conf";
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::map<std::string, std::map<std::string, std::string>> readIni(const std::string &path) {
    std::map<std::string, std::map<std::string, std::string>> ini;
    std::ifstream in(path);
    std::string line, sec;
    while (std::getline(in, line)) {
        const std::string s = trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') { sec = trim(s.substr(1, s.size() - 2)); continue; }
        if (const size_t eq = s.find('='); eq != std::string::npos)
            ini[sec][trim(s.substr(0, eq))] = trim(s.substr(eq + 1));
    }
    return ini;
}

void updateIniSections(const std::string &path, const std::map<std::string, std::map<std::string, std::string>> &updates) {
    if (path.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    std::map<std::string, std::map<std::string, bool>> wrote;
    std::vector<std::string> out;
    std::string section;
    for (const std::string &line : lines) {
        const std::string s = trim(line);
        if (!s.empty() && s.front() == '[' && s.back() == ']') {
            if (!section.empty()) {
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    for (const auto &[k, v] : sit->second) {
                        if (!wrote[section][k]) { out.push_back(k + "=" + v); wrote[section][k] = true; }
                    }
                }
            }
            section = trim(s.substr(1, s.size() - 2));
            out.push_back(line);
            continue;
        }
        if (!section.empty() && !s.empty() && s[0] != '#' && s[0] != ';') {
            if (const size_t eq = s.find('='); eq != std::string::npos) {
                const std::string k = trim(s.substr(0, eq));
                if (const auto sit = updates.find(section); sit != updates.end()) {
                    if (const auto kit = sit->second.find(k); kit != sit->second.end()) {
                        out.push_back(k + "=" + kit->second);
                        wrote[section][k] = true;
                        continue;
                    }
                }
            }
        }
        out.push_back(line);
    }
    if (!section.empty()) {
        if (const auto sit = updates.find(section); sit != updates.end()) {
            for (const auto &[k, v] : sit->second) {
                if (!wrote[section][k]) { out.push_back(k + "=" + v); wrote[section][k] = true; }
            }
        }
    }
    for (const auto &[sec, kvs] : updates) {
        bool anyWritten = false;
        for (const auto &[k, _] : kvs) anyWritten = anyWritten || wrote[sec][k];
        if (!anyWritten) {
            if (!out.empty() && !out.back().empty()) out.emplace_back();
            out.push_back("[" + sec + "]");
            for (const auto &[k, v] : kvs) out.push_back(k + "=" + v);
        }
    }
    std::ostringstream body;
    for (const std::string &l : out) body << l << '\n';
    const std::string path2 = path;
    const fs::path p(path2);
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.string() + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out2(tmp, std::ios::binary | std::ios::trunc);
        if (!out2) return;
        out2.write(body.str().data(), static_cast<std::streamsize>(body.str().size()));
        out2.flush();
    }
    fs::rename(tmp, p, ec);
    if (ec) fs::remove(tmp, ec);
}

bool parseBoolStr(std::string s, bool fallback) {
    s = trim(s);
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fallback;
}

}  // namespace

namespace {

// XDG_DESKTOP_DIR from user-dirs.dirs (what the shell's desktopFolder.folderPath shows), else ~/Desktop.
std::string desktopFolderPath() {
    const char *home = std::getenv("HOME");
    const std::string h = home ? home : "";
    std::ifstream in(configRoot() + "/user-dirs.dirs");
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.rfind("XDG_DESKTOP_DIR=", 0) != 0) continue;
        std::string v = t.substr(16);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = h + v.substr(5);
        if (!v.empty()) return v;
    }
    return h + "/Desktop";
}


const char *const kStepKinds[3] = {"screen", "keyboard", "volume"};
using Curve = std::vector<std::pair<int, int>>;

// OsdManager::defaultCurve / sanitize / encode / decode / nextLevel
Curve defaultCurve(int kind) {
    if (kind == 1) return {{20, 2}, {100, 10}};
    if (kind == 2) return {{10, 1}, {30, 2}, {100, 5}};
    return {{10, 1}, {30, 3}, {100, 5}};
}
Curve sanitizeCurve(Curve c) {
    for (auto &[u, st] : c) u = std::clamp(u, 1, 100), st = std::clamp(st, 1, 100);
    std::stable_sort(c.begin(), c.end(), [](auto &a, auto &b) { return a.first < b.first; });
    Curve out;
    for (const auto &t : c) {
        if (!out.empty() && out.back().first == t.first) out.back() = t;
        else out.push_back(t);
    }
    if (out.empty()) out.push_back({100, 5});
    out.back().first = 100;
    return out;
}
std::string encodeCurve(const Curve &c) {
    std::string s;
    for (const auto &[u, st] : c) s += (s.empty() ? "" : ",") + std::to_string(u) + ":" + std::to_string(st);
    return s;
}
Curve decodeCurve(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    Curve c;
    std::istringstream in(s);
    for (std::string part; std::getline(in, part, ',');) {
        const size_t colon = part.find(':');
        if (colon == std::string::npos) continue;
        c.push_back({std::atoi(part.substr(0, colon).c_str()), std::atoi(part.substr(colon + 1).c_str())});
    }
    return c;
}
std::vector<int> curveLevels(const Curve &c) {
    std::vector<int> out{0};
    int v = 0;
    while (v < 100) {
        int next = v;
        for (const auto &[u, st] : c) if (v < u) { next = std::min(v + st, u); break; }
        if (next == v) break;
        out.push_back(v = next);
    }
    return out;
}

// One line to myshell-wm.sock, no answer awaited.
void wmSend(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return;
    sendLine(fd, line + "\n");
    ::close(fd);
}

void writeConf(const std::string &sec, const std::string &key, const std::string &value) {
    updateIniSections(telemetryConfPath(), {{sec, {{key, value}}}});
}

}  // namespace

void App::loadDesktopConfig() {
    // Re-read only when the file changed (the shell writes it too), not every frame.
    std::error_code ec;
    const auto mt = fs::last_write_time(telemetryConfPath(), ec);
    const int64_t stamp = ec ? -1 : int64_t(mt.time_since_epoch().count());
    if (desktopLoaded_ && stamp == desktopConfStamp_) return;
    desktopLoaded_ = true;
    desktopConfStamp_ = stamp;
    const auto ini = readIni(telemetryConfPath());
    auto get = [&](const char *sec, const char *key, const std::string &fallback) {
        auto sit = ini.find(sec);
        if (sit == ini.end()) return fallback;
        auto kit = sit->second.find(key);
        return kit == sit->second.end() ? fallback : kit->second;
    };
    desktopShowIcons_ = parseBoolStr(get("DesktopDisplay", "showIcons", "true"), true);
    desktopShowWidgets_ = parseBoolStr(get("DesktopDisplay", "showWidgets", "true"), true);
    desktopWidgetOpacity_ = std::clamp(std::strtof(get("DesktopDisplay", "widgetOpacity", "1").c_str(), nullptr), 0.f, 1.f);
    appMenuCorner_ = parseBoolStr(get("TopBar", "appMenuCorner", "true"), true);
    barPins_ = stillwater::svc::launcher::barActions();
    osdKey_ = std::clamp(std::atoi(get("Osd", "keySizePx", std::to_string(osdKey_)).c_str()), 24, 160);
    osdLeft_ = std::max(-1, std::atoi(get("Osd", "leftOffsetPx", std::to_string(osdLeft_)).c_str()));
    for (int i = 0; i < 3; ++i) {
        const Curve c = decodeCurve(get("Osd", ("steps\\" + std::string(kStepKinds[i])).c_str(), ""));
        osdSteps_[i] = c.empty() ? defaultCurve(i) : sanitizeCurve(c);
    }
}

void App::saveDesktopConfig() {
    std::map<std::string, std::map<std::string, std::string>> upd;
    upd["DesktopDisplay"]["showIcons"] = desktopShowIcons_ ? "true" : "false";
    upd["DesktopDisplay"]["showWidgets"] = desktopShowWidgets_ ? "true" : "false";
    upd["DesktopDisplay"]["widgetOpacity"] = std::to_string(desktopWidgetOpacity_);
    upd["TopBar"]["appMenuCorner"] = appMenuCorner_ ? "true" : "false";
    updateIniSections(telemetryConfPath(), upd);
    std::error_code ec;
    const auto mt = fs::last_write_time(telemetryConfPath(), ec);
    desktopConfStamp_ = ec ? -1 : int64_t(mt.time_since_epoch().count());
}

void App::desktop(float x, float &y, float w) {
    loadDesktopConfig();
    desktopDock(x, y, w);
    barShortcuts(x, y, w);
    trayPage(x, y, w);
    y += 8.f;
    desktopIcons(x, y, w);
    desktopWorkspaces(x, y, w);
    desktopOsd(x, y, w);
}

// Desktop > Icons & shelf: what sits on the wallpaper when no window covers it.
void App::desktopIcons(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const float pad = 16.f;

    section("desktop", "Icons & shelf", x, y, w);
    label(ui_, "What sits on the wallpaper. Right-click the desktop to add the shelf back or reset the layout.",
          {x + 4, y, w - 8, 32}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 40;

    auto rowSpec = [&](const std::string &icon, const std::string &title, const std::string &desc) {
        return ListRowSpec{.icon = icon, .text = title, .supportingText = desc, .zoomHover = true,
                           .trailingWidth = kSwitchW, .flags = kClick};
    };
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    std::string folder = desktopFolderPath();
    if (!home.empty() && folder.rfind(home, 0) == 0) folder = "~" + folder.substr(home.size());
    const ListRowSpec rows[] = {
        rowSpec("folder", "Show icons", "Home, Trash, and the files and launchers in " + folder),
        rowSpec("widgets", "Show the shelf", "Files pinned from the app-widgets popout, or dropped on the card"),
    };
    const float rowH[] = {listRowHeight(rows[0]) + 8.f, listRowHeight(rows[1]) + 8.f};
    constexpr float kSliderH = 102.f;
    card({x, y, w, rowH[0] + rowH[1] + kSliderH + 2});

    auto divider = [&] { fill(ui_, {x + pad, y, w - 2 * pad, 1}, 0, fade(P.outlineVariant, 0.35f)); y += 1; };
    auto swRow = [&](int i, const std::string &id, bool checked) {
        const Box slot = listRow(ui_, id, {x + 4, y + 4, w - 8, rowH[i] - 8}, rows[i]);
        toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, checked, true, false);
        y += rowH[i];
    };

    swRow(0, "desktop/showIcons", desktopShowIcons_);
    divider();
    swRow(1, "desktop/showWidgets", desktopShowWidgets_);
    divider();

    {   // Shelf background: SliderRow (Clear .. Solid), 0..100 step 5, dimmed while the shelf is off
        const bool en = desktopShowWidgets_;
        const float val = std::round(desktopWidgetOpacity_ * 100.f);
        const std::string value = std::to_string(int(val)) + "%";
        const PillSpec vp{.text = value, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp), rightX = x + w - pad - vw;
        rect(ui_, {rightX, y + 12, vw, 24}, 12, en ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
        label(ui_, value, {rightX, y + 12, vw, 24}, type::labelSmall,
              en ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);
        glyph(ui_, "opacity", x + pad + 10, y + 22, 20, en ? P.primary : fade(P.colorOnSurface, 0.38f));
        const float tl = x + pad + 28, tw = std::max(80.f, rightX - tl - 8);
        label(ui_, "Shelf background", {tl, y + 12, tw, 22}, type::titleSmall,
              en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        label(ui_, "Opacity of the shelf's card. Its contents stay solid.", {tl, y + 32, tw, 18}, type::bodySmall,
              en ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        seekBar(ui_, "desktop/slider/opacity", {x + pad, y + 52, std::max(120.f, w - 2 * pad), 26}, {
            .range = {0.f, 100.f, 5.f, val},
            .scaleShown = true,
            .scaleAlways = true,
            .scaleText = [](float v) { return v <= 0.f ? std::string("Clear") : v >= 100.f ? std::string("Solid") : std::to_string(int(v)) + "%"; },
            .scaleMarks = {0.f, 50.f, 100.f},
            .enabled = en,
        });
        y += kSliderH;
    }
    y += 24;
}

// ---- Workspaces, Dock, On-screen display (WorkspacesPage / DockPage / OsdPage.qml) -----------

namespace {

constexpr float kPad = 16.f, kBtn = 32.f;

}  // namespace

void App::refreshDesktopWm() {
    const int fd = connectWm();
    if (fd < 0) return;
    std::string got;
    if (sendLine(fd, "GET_MAX_WINDOWS_PER_WORKSPACE\nGET_DOCK_WIDTH\nGET_SHELL_LAYOUT\nGET_SIDEBAR_STYLE\nGET_BAR_STYLES\nGET_OSD\n")) {
        char buf[2048];
        for (int i = 0; i < 24; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find("EVENT:OSD ");
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
        }
    }
    ::close(fd);
    std::istringstream in(got);
    for (std::string line; std::getline(in, line);) {
        std::istringstream ls(line);
        std::string ev;
        ls >> ev;
        if (ev == "EVENT:MAX_WINDOWS_PER_WORKSPACE") ls >> wsMax_;
        else if (ev == "EVENT:SPAWN_LIMIT") ls >> wsSpawn_;
        else if (ev == "EVENT:DOCK_WIDTH") ls >> dockWidth_;
        else if (ev == "EVENT:SHELL_LAYOUT") ls >> shellLayout_;
        else if (ev == "EVENT:SIDEBAR_STYLE") ls >> sideStyle_ >> barEdge_;
        else if (ev == "EVENT:BAR_STYLE") ls >> barStyle_;
        else if (ev == "EVENT:BAR_STYLES") {
            std::string rest;
            std::getline(ls >> std::ws, rest);
            barStylesInstalled_.clear();
            const stillwater::json::Value v = stillwater::json::parse(rest);
            for (const auto &e : v.a) {
                const stillwater::json::Value *b = e.get("builtin");
                if (b && b->b) continue;
                BarStyleChoice c{e.str("id"), e.str("title"), e.str("description"), e.str("package"), e.str("packageName")};
                const stillwater::json::Value *sealed = e.get("sealed");
                c.sealed = sealed && sealed->b;
                c.thickness = int(e.num("thickness", 0));
                c.min = int(e.num("min", 16));
                c.max = int(e.num("max", 160));
                barStylesInstalled_.push_back(std::move(c));
            }
        }
        else if (ev == "EVENT:BAR_STYLE_HEIGHT") ls >> barStyleHeight_;
        else if (ev == "EVENT:OSD") ls >> osdKey_ >> osdLeft_ >> screenW_;
    }
    wsMax_ = std::clamp(wsMax_, 1, 8);
    wsSpawn_ = std::clamp(wsSpawn_, 1, wsMax_);
    if (dockWidth_ <= 0) dockWidth_ = 42;
    if (screenW_ <= 0) screenW_ = 1920;
    dirty_ = true;
}

void App::desktopPageShown(bool shown) {
    if (shown) { refreshDesktopWm(); loadDesktopConfig(); }
    // OsdPage: both popups stay up while the page shows (unless turned off).
    const bool want = shown && osdPreviewWanted_;
    if (want != osdPreviewOn_) {
        wmSend(std::string("SHELL_OSD preview ") + (want ? "1" : "0"));
        osdPreviewOn_ = want;
    }
}

int App::desktopOsdMaxOffset() const { return std::max(0, screenW_ - 5 * osdKey_); }
int App::desktopOsdOffset() const { return osdLeft_ >= 0 ? osdLeft_ : int(std::lround(desktopOsdMaxOffset() / 2.0)); }

void App::desktopSendOsdPlace() {
    osdKey_ = std::clamp(osdKey_, 24, 160);
    if (osdLeft_ >= 0) osdLeft_ = std::clamp(osdLeft_, 0, desktopOsdMaxOffset());
    wmSend("SHELL_OSD place " + std::to_string(osdKey_) + " " + std::to_string(osdLeft_));
    writeConf("Osd", "keySizePx", std::to_string(osdKey_));
    writeConf("Osd", "leftOffsetPx", std::to_string(osdLeft_));
}

namespace {
// Each slider: its range, keyed by the id's tail.
SliderRange desktopRange(const std::string &t, int maxOffset, bool bottomBar) {
    if (t == "opacity") return {0, 100, 5, 0};
    if (t == "breadth") return {bottomBar ? 32.f : 54.f, bottomBar ? 42.f : 76.f, 2, 0};
    if (t == "osdkey") return {24, 160, 1, 0};
    if (t == "osdleft") return {0, float(std::max(1, maxOffset)), 1, 0};
    return {0, 1, 1, 0};
}
}  // namespace

void App::desktopSlider(const std::string &tail, const Event &e) {
    if (readOnly_) return;
    std::string key = tail;
    int v;
    const bool bottomBar = shellLayout_ == "bottombar";
    SliderRange r = desktopRange(key, desktopOsdMaxOffset(), bottomBar);
    if (key.rfind("stylepx", 0) == 0) {
        r = {16, 160, 1, 0};
        for (const auto &s : barStylesInstalled_)
            if (s.id == barStyle_) r = {float(s.min), float(s.max), 1, 0};
    }
    if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
        key = tail.substr(0, tk);
        if (key != "stylepx") r = desktopRange(key, desktopOsdMaxOffset(), bottomBar);
        v = int(std::lround(std::strtof(tail.c_str() + tk + 6, nullptr)));
    } else {
        desktopDragKey_ = key;
        const float raw = sliderValue(e, r);
        v = int(std::lround(std::clamp(std::round(raw / r.step) * r.step, r.from, r.to)));
    }
    v = std::clamp(v, int(r.from), int(r.to));
    if (key == "stylepx") {  // the plugin bar's height: its own range, not desktopRange's
        if (v == barStyleHeight_) return;
        barStyleHeight_ = v;
        wmSend("SET_BAR_STYLE_HEIGHT " + std::to_string(v));
        dirty_ = true;
        return;
    }
    if (pluginBarInUse() && key == "breadth") return;  // the built-in bar's: off while a plugin's is in use
    if (key == "opacity") {
        if (!desktopShowWidgets_) return;
        desktopWidgetOpacity_ = v / 100.f;
        saveDesktopConfig();
    } else if (key == "breadth") {
        if (v == dockWidth_) return;
        dockWidth_ = v;
        wmSend("SET_DOCK_WIDTH " + std::to_string(v));
    } else if (key == "osdkey") {
        if (v == osdKey_) return;
        osdKey_ = v;
        desktopSendOsdPlace();
    } else if (key == "osdleft") {
        if (v == desktopOsdOffset() && osdLeft_ >= 0) return;
        osdLeft_ = v;
        desktopSendOsdPlace();
    } else {
        return;
    }
    dirty_ = true;
}

bool App::desktopClick(const Event &e) {
    std::string t;
    if (!e.under("desktop/", &t)) return false;
    if (t.size() > 3 && t.compare(t.size() - 3, 3, "/sw") == 0) t.resize(t.size() - 3);
    if (readOnly_) return true;
    auto saveSteps = [&](int k) {
        osdSteps_[k] = sanitizeCurve(osdSteps_[k]);
        writeConf("Osd", std::string("steps\\") + kStepKinds[k], "\"" + encodeCurve(osdSteps_[k]) + "\"");
    };
    std::string rest;
    if (t == "showIcons") { desktopShowIcons_ = !desktopShowIcons_; saveDesktopConfig(); }
    else if (t == "showWidgets") { desktopShowWidgets_ = !desktopShowWidgets_; saveDesktopConfig(); }
    else if (t == "appMenuCorner") { appMenuCorner_ = !appMenuCorner_; saveDesktopConfig(); }
    else if (e.under("desktop/qa/", &rest)) {
        if (rest.size() > 3 && rest.compare(rest.size() - 3, 3, "/sw") == 0) rest.resize(rest.size() - 3);
        setBarPin(rest, !stillwater::svc::launcher::barActionPinned(rest));
    }
    else if (t.rfind("slider/", 0) == 0) desktopSlider(t.substr(7), e);
    else if (e.under("desktop/ws/max/", &rest)) {
        wsMax_ = std::clamp(std::atoi(rest.c_str()), 1, 4);
        wsSpawn_ = std::min(wsSpawn_, wsMax_);
        wmSend("SET_MAX_WINDOWS_PER_WORKSPACE " + std::to_string(wsMax_));
    } else if (e.under("desktop/ws/spawn/", &rest)) {
        if (wsMax_ <= 1) return true;
        wsSpawn_ = std::clamp(std::atoi(rest.c_str()), 1, wsMax_);
        wmSend("SET_SPAWN_LIMIT " + std::to_string(wsSpawn_));
    } else if (pluginBarInUse() && (e.under("desktop/dock/layout/", &rest) || e.under("desktop/dock/style/", &rest) ||
                                    e.under("desktop/dock/edge/", &rest))) {
        return true;  // the built-in bar's settings stand aside while a plugin's bar is in use
    } else if (e.under("desktop/plugbar/use/", &rest)) {
        barStyle_ = rest;
        barStyleHeight_ = 0;
        wmSend("SET_BAR_STYLE " + rest + " " + barEdge_);
        refreshDesktopWm();
    } else if (t == "plugbar/builtin") {
        barStyle_ = shellLayout_;
        wmSend(shellLayout_ == "sidebar" ? "SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_ : "SET_SHELL_LAYOUT " + shellLayout_);
        refreshDesktopWm();
    } else if (e.under("desktop/plugbar/row/", &rest)) {
        navigate("plugins/" + rest);  // the plugin's own page: what it is, what it may do
    } else if (e.under("desktop/plugbar/on/", &rest)) {
        // A turned-off plugin's style: turned on as the Plugins page does (its permissions asked first).
        if (const auto *p = pkgFind(rest); p && p->error.empty()) {
            if (p->manifest.permissions == 0) pkgSetEnabled(rest, true, 0);
            else {
                pkgConsent_ = rest;
                pkgDetail_.clear();
                navigate("plugins");
            }
        }
    } else if (e.under("desktop/dock/layout/", &rest)) {
        if (rest != "sidebar" && rest != "topbar" && rest != "bottombar") return true;
        shellLayout_ = rest;
        barStyle_ = rest;
        wmSend("SET_SHELL_LAYOUT " + rest);
        if (rest == "topbar") wmSend("SET_SHELL_COMPACT 1");
    } else if (e.under("desktop/dock/barstyle/", &rest)) {
        // An installed style, or none: the built-in the Layout row shows.
        if (rest == "none") {
            barStyle_ = shellLayout_;
            wmSend(shellLayout_ == "sidebar" ? "SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_ : "SET_SHELL_LAYOUT " + shellLayout_);
        } else {
            barStyle_ = rest;
            wmSend("SET_BAR_STYLE " + rest + " " + barEdge_);
        }
        refreshDesktopWm();
    } else if (e.under("desktop/dock/style/", &rest)) {
        if (rest != "islands" && rest != "bar") return true;
        sideStyle_ = rest;
        wmSend("SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_);
    } else if (e.under("desktop/dock/edge/", &rest)) {
        if (rest != "right" && rest != "left") return true;
        barEdge_ = rest;
        wmSend("SET_SIDEBAR_STYLE " + sideStyle_ + " " + barEdge_);
    } else if (t == "osd/preview") {
        osdPreviewWanted_ = !osdPreviewWanted_;
        desktopPageShown(true);
    } else if (t == "osd/key/dec" || t == "osd/key/inc") {
        osdKey_ += t.back() == 'c' && t[t.size() - 2] == 'n' ? 1 : -1;
        desktopSendOsdPlace();
    } else if (t == "osd/left/dec" || t == "osd/left/inc") {
        osdLeft_ = std::clamp(desktopOsdOffset() + (t == "osd/left/inc" ? 1 : -1), 0, desktopOsdMaxOffset());
        desktopSendOsdPlace();
    } else if (t == "osd/center") {
        osdLeft_ = -1;
        desktopSendOsdPlace();
    } else if (e.under("desktop/steps/", &rest)) {
        // <kind>/add | <kind>/reset | <kind>/<i>/up/dec|inc | <kind>/<i>/step/dec|inc | <kind>/<i>/del
        const int k = std::clamp(std::atoi(rest.c_str()), 0, 2);
        const std::string op = rest.substr(std::min(rest.size(), rest.find('/') + 1));
        Curve &c = osdSteps_[k];
        if (op == "add") {
            // Split the last range in half; the new one gets the finer step.
            const int n = int(c.size()), lo = n > 1 ? c[n - 2].first : 0;
            if (100 - lo < 2) return true;
            const int last = c.back().second;
            c.back() = {int(std::lround((lo + 100) / 2.0)), std::max(1, last / 2)};
            c.push_back({100, last});
        } else if (op == "reset") {
            c = defaultCurve(k);
        } else {
            const int i = std::atoi(op.c_str());
            if (i < 0 || i >= int(c.size())) return true;
            const std::string what = op.substr(std::min(op.size(), op.find('/') + 1));
            const int lo = i > 0 ? c[i - 1].first : 0;
            const int hi = i + 1 < int(c.size()) ? c[i + 1].first : 101;
            const bool last = i == int(c.size()) - 1;
            if (what == "del") { if (c.size() > 1) c.erase(c.begin() + i); }
            else if (what == "up/dec" && !last) c[i].first = std::max(lo + 1, c[i].first - 1);
            else if (what == "up/inc" && !last) c[i].first = std::min(hi - 1, c[i].first + 1);
            else if (what == "step/dec") c[i].second = std::max(1, c[i].second - 1);
            else if (what == "step/inc") c[i].second = std::min(std::max(1, c[i].first - lo), c[i].second + 1);
        }
        saveSteps(k);
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

namespace {

// Shared drawing for the three sections.
struct Draw {
    Ui &ui;
    float x, w;
    const Palette &P;

    float textW(float tw) const { return std::max(80.f, w - 2 * kPad - 28 - tw - 12); }
    // A SettingRow whose control (width tw) sits at the right: its height for `desc`.
    float rowH(const std::string &desc, float tw) const {
        if (desc.empty()) return 56;
        const auto ls = wrap(ui, desc, type::bodySmall, textW(tw), 4);
        return std::max(56.f, 34 + 18.f * float(ls.size()) + 10);
    }
    // Draws it; returns the control's left x (centre y in cy).
    float row(float y, const std::string &icon, const std::string &title, const std::string &desc, float tw, float &cy,
              bool enabled = true) const {
        const float h = rowH(desc, tw);
        float tl = x + kPad;
        if (!icon.empty()) {
            glyph(ui, icon, tl + 10, y + 22 + (desc.empty() ? 6 : 0), 20, enabled ? P.primary : fade(P.colorOnSurface, 0.38f));
            tl += 28;
        }
        const float tW = w - (tl - x) - kPad - tw - 12;
        label(ui, title, {tl, desc.empty() ? y + 17 : y + 12, tW, 22}, type::titleSmall,
              enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        if (!desc.empty())
            lines(ui, wrap(ui, desc, type::bodySmall, tW, 4), tl, y + 46, 18, type::bodySmall,
                  enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        cy = y + h / 2;
        return x + w - kPad - tw;
    }
    void divider(float &y) const { fill(ui, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(P.outlineVariant, 0.35f)); y += 1; }
    static float sliderH(const std::string &desc) { return desc.empty() ? 86.f : 102.f; }
    // A SliderRow: icon, title, value pill, description, a seek bar with min/max labels at its ends.
    void slider(float &y, const std::string &id, const std::string &icon, const std::string &title, const std::string &desc,
                const std::string &value, SliderRange r, const std::string &minLabel, const std::string &maxLabel,
                bool en = true) const {
        const PillSpec vp{.text = value, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui, vp), rightX = x + w - kPad - vw;
        rect(ui, {rightX, y + 12, vw, 24}, 12, en ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
        label(ui, value, {rightX, y + 12, vw, 24}, type::labelSmall,
              en ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);
        float tl = x + kPad;
        if (!icon.empty()) {
            glyph(ui, icon, tl + 10, y + 22, 20, en ? P.primary : fade(P.colorOnSurface, 0.38f));
            tl += 28;
        }
        const float tw = std::max(80.f, rightX - tl - 8);
        label(ui, title, {tl, y + 12, tw, 22}, type::titleSmall, en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
        if (!desc.empty())
            label(ui, desc, {tl, y + 32, tw, 18}, type::bodySmall, en ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
        const float from = r.from, to = r.to;
        seekBar(ui, id, {x + kPad, y + (desc.empty() ? 36.f : 52.f), std::max(120.f, w - 2 * kPad), 26}, {
            .range = r,
            .scaleShown = true,
            .scaleAlways = true,
            .scaleText = [=](float v) { return v <= from ? minLabel : v >= to ? maxLabel : std::to_string(int(v)); },
            .scaleMarks = {from, to},
            .enabled = en,
        });
        y += sliderH(desc);
    }
    // Stepper: [-] value [+]; its width.
    static float stepperW(float mid) { return 2 * kBtn + mid; }
    void stepper(const std::string &id, float sx, float cy, float mid, const std::string &txt, bool canDec, bool canInc,
                 bool en = true) const {
        const float sy = cy - kBtn / 2;
        iconButton(ui, id + "/dec", sx, sy, {.icon = "remove", .size = kBtn, .zoomHover = true, .enabled = en && canDec});
        label(ui, txt, {sx + kBtn, sy, mid, kBtn}, type::bodyMedium, en ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f),
              Align::Center);
        iconButton(ui, id + "/inc", sx + kBtn + mid, sy, {.icon = "add", .size = kBtn, .zoomHover = true, .enabled = en && canInc});
    }
    void group(float &y, const std::string &text) const {
        label(ui, text, {x + 4, y, w - 8, 24}, type::titleSmall, P.primary);
        y += 30;
    }
    void para(float &y, const std::string &text) const {
        y = lines(ui, wrap(ui, text, type::bodySmall, w - 8, 8), x + 4, y + 13, 18, type::bodySmall, P.colorOnSurfaceVariant) + 10;
    }
};

}  // namespace

void App::desktopWorkspaces(float x, float &y, float w) {
    const Draw d{ui_, x, w, ui_.pal()};
    section("workspaces", "Workspaces", x, y, w);
    label(ui_, "How many windows each workspace tiles.", {x + 4, y - 6, w - 8, 22}, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);
    y += 24;

    std::vector<Segment> maxOpts, spawnOpts;
    for (int i = 1; i <= 4; ++i) maxOpts.push_back({std::to_string(i), std::to_string(i)});
    for (int i = 1; i <= std::max(1, std::min(wsMax_, 4)); ++i) spawnOpts.push_back({std::to_string(i), std::to_string(i)});
    const float mw = segmentedWidth(ui_, maxOpts), sw = segmentedWidth(ui_, spawnOpts);
    const std::string d1 = "Past two, dragging a window onto a workspace in the overview splits one of its halves again, up to a 2×2 grid.";
    const std::string d2 = "How many new windows fill a workspace before the next app gets a new one. Can't exceed the limit above.";
    const float h1 = d.rowH(d1, mw), h2 = d.rowH(d2, sw);
    card({x, y, w, h1 + h2 + 1});
    float cy;
    float cx = d.row(y, "view_quilt", "Windows per workspace", d1, mw, cy);
    segmented(ui_, "desktop/ws/max", cx, cy - 18, maxOpts, std::to_string(wsMax_), true);
    y += h1;
    d.divider(y);
    cx = d.row(y, "open_in_new", "Windows per workspace on launch", d2, sw, cy, wsMax_ > 1);
    segmented(ui_, "desktop/ws/spawn", cx, cy - 18, spawnOpts, std::to_string(wsSpawn_), true);
    if (wsMax_ <= 1) rect(ui_, {cx, cy - 18, sw, 36}, 18, fade(ui_.pal().surfaceContainerLow, 0.55f));
    y += h2 + 24;
}

void App::desktopDock(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    const bool topBar = shellLayout_ == "topbar", bottomBar = shellLayout_ == "bottombar";
    const bool sideBar = !topBar && !bottomBar && sideStyle_ == "bar";
    const std::string edgeWord = barEdge_ == "left" ? "left" : "right";
    section("dock", "Bar & dock", x, y, w);
    const bool plugged = pluginBarInUse();  // a plugin's bar: the built-in's settings stand aside
    label(ui_, plugged   ? "A plugin's bar is in use (below). The built-in bar's settings come back when you go back to it."
             : topBar    ? "The bar along the top edge. Tiled windows resize around it automatically."
             : bottomBar ? "The bar along the bottom edge. Tiled windows resize around it automatically."
                         : "The strip on the " + edgeWord + " edge. Tiled windows resize around it automatically.",
          {x + 4, y - 6, w - 8, 22}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 24;

    const std::vector<Segment> layouts = {{"sidebar", "Sidebar"}, {"topbar", "Top bar"}, {"bottombar", "Bottom bar"}};
    const float lw = segmentedWidth(ui_, layouts);
    const std::string ld = topBar
        ? "One strip flush with the top edge: the launcher and app icons, the clock with what's playing, the status icons and the quick menu. Panels drop out of the strip itself."
        : bottomBar
        ? "One thin bar along the bottom edge: the launcher and app icons at the left, what's playing, the status icons and the clock at the right. Panels drop out of the bar itself."
        : "Along the left or right edge: the clock, the status icons, what's playing, and the dock with its buttons.";
    const float lh = d.rowH(ld, lw);
    // The sidebar's look: its islands, or one edge-to-edge bar on the right or left edge.
    const std::vector<Segment> styles = {{"islands", "Islands"}, {"bar", "Bar"}};
    const std::vector<Segment> edges = {{"left", "Left"}, {"right", "Right"}};
    const float stw = segmentedWidth(ui_, styles), ew = segmentedWidth(ui_, edges);
    const std::string sd = sideBar ? "One bar edge to edge, the islands' contents where they were. Panels drop out of the bar itself."
                                   : "Each part a card of its own, the panels opening beside them.";
    const std::string ed = barEdge_ == "left" ? "Down the left edge, the clock at the top: the right edge mirrored."
                                              : "Down the right edge, the clock at the top.";
    const float sh = (topBar || bottomBar) ? 0.f : d.rowH(sd, stw) + 1;
    const float eh = (topBar || bottomBar) ? 0.f : d.rowH(ed, ew) + 1;
    const float rest = topBar ? 0.f : 1.f + sh + eh + Draw::sliderH("");
    card({x, y, w, lh + rest});
    // A segmented control the plugin's bar has stood aside: veiled (its clicks are ignored).
    const auto veil = [&](float sx, float cy, float sw) {
        if (plugged) rect(ui_, {sx, cy - 18, sw, 36}, 18, fade(P.surfaceContainerLow, 0.6f));
    };
    float cy;
    const float cx = d.row(y, "dashboard", "Layout", ld, lw, cy, !plugged);
    segmented(ui_, "desktop/dock/layout", cx, cy - 18, layouts, topBar ? "topbar" : bottomBar ? "bottombar" : "sidebar", true);
    veil(cx, cy, lw);
    y += lh;
    if (!topBar) d.divider(y);
    if (!topBar && !bottomBar) {
        const float sx = d.row(y, "view_column", "Style", sd, stw, cy, !plugged);
        segmented(ui_, "desktop/dock/style", sx, cy - 18, styles, sideBar ? "bar" : "islands", true);
        veil(sx, cy, stw);
        y += sh - 1;
        d.divider(y);
        const float ex = d.row(y, "border_outer", "Edge", ed, ew, cy, !plugged);
        segmented(ui_, "desktop/dock/edge", ex, cy - 18, edges, edgeWord, true);
        veil(ex, cy, ew);
        y += eh - 1;
        d.divider(y);
    }
    if (!topBar) {
        const int bw = bottomBar ? std::clamp(dockWidth_, 32, 42) : std::clamp(dockWidth_, 54, 76);
        d.slider(y, "desktop/slider/breadth", "width", "Breadth", "", std::to_string(bw) + " px",
                 {bottomBar ? 32.f : 54.f, bottomBar ? 42.f : 76.f, 2, float(bw)}, bottomBar ? "32" : "54", bottomBar ? "42" : "76",
                 !plugged);
    }
    y += 12;
    desktopPluginBars(x, y, w);

    // The app menu's hot corner.
    {
        const ListRowSpec spec{.icon = "menu", .text = "App menu in the top-left corner",
                               .supportingText = "Rest the pointer in the corner to drop the app's menus. They are also in the command palette.",
                               .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick};
        const float rh = listRowHeight(spec) + 8;
        card({x, y, w, rh});
        const Box slot = listRow(ui_, "desktop/appMenuCorner", {x + 4, y + 4, w - 8, rh - 8}, spec);
        toggleSwitch(ui_, "desktop/appMenuCorner/sw", slot.x, slot.cy() - kSwitchH / 2, appMenuCorner_, true, false);
        y += rh + 24;
    }
}

// Bar styles from plugins: a card under Layout while any plugin has one (running or turned off).
// Each row: its name and what it is, "From <plugin>", whether it is sealed; Use, In use or Turn on.
// The one in use has its height and Back to built-in under it. A row's body opens the plugin's page.
void App::desktopPluginBars(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    struct Row {
        std::string id, title, sub, package;
        bool on = true, inUse = false;
        const BarStyleChoice *style = nullptr;
    };
    std::vector<Row> rows;
    for (const auto &s : barStylesInstalled_) {
        Row r{s.id, s.title, "", s.package, true, s.id == barStyle_, &s};
        r.sub = "From " + (s.packageName.empty() ? s.package : s.packageName);
        if (s.sealed) r.sub += " \u00b7 Sealed: it never sees your apps or theme";
        rows.push_back(std::move(r));
    }
    // Turned-off plugins' styles (from their manifests): offered with Turn on.
    pkgRefresh(false);
    for (const auto &p : pkgs_) {
        if (!p.error.empty() || pkgEnabled_.enabled(p.manifest.id)) continue;
        for (const auto &b : p.manifest.barStyles) {
            std::string sid = "ext-";
            for (char c : p.manifest.id) sid += c == '.' ? '-' : c;
            sid += "-" + b.id;
            Row r{sid, b.title.empty() ? b.id : b.title, "", p.manifest.id, false, false, nullptr};
            r.sub = "From " + (p.manifest.name.empty() ? p.manifest.id : p.manifest.name) + " \u00b7 the plugin is turned off";
            rows.push_back(std::move(r));
        }
    }
    if (rows.empty()) return;
    section("pluginbars", "Bar styles from plugins", x, y, w);
    label(ui_, "A plugin's bar takes the built-in's place. A sealed one never sees your apps or theme.",
          {x + 4, y - 6, w - 8, 22}, type::bodyMedium, P.colorOnSurfaceVariant);
    y += 24;
    constexpr float kRowH = 72;
    float total = 0;
    for (const Row &r : rows) total += kRowH + (r.inUse ? Draw::sliderH("") + 1 + 64 : 0.f);
    card({x, y, w, total});
    bool first = true;
    for (const Row &r : rows) {
        if (!first) d.divider(y);
        first = false;
        const PillSpec pill{.text = r.inUse ? "In use" : r.on ? "Use" : "Turn on", .variant = r.inUse ? PillVariant::Tonal : PillVariant::Filled,
                            .compact = true, .enabled = !r.inUse && !readOnly_};
        const float pw = pillWidth(ui_, pill);
        const Box slot = listRow(ui_, "desktop/plugbar/row/" + r.package, {x + 4, y + 4, w - 8, kRowH - 8}, {
            .icon = r.on ? "toolbar" : "extension_off",
            .text = r.title,
            .supportingText = r.sub,
            .trailingWidth = pw,
            .flags = kClick,
        });
        pillButton(ui_, r.inUse ? "desktop/plugbar/inuse" : r.on ? "desktop/plugbar/use/" + r.id : "desktop/plugbar/on/" + r.package,
                   slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
        y += kRowH;
        if (!r.inUse || !r.style) continue;
        // Its height, within what the style allows (a sealed bar: 43-64 px), and the way back.
        d.divider(y);
        const BarStyleChoice &s = *r.style;
        const int h = std::clamp(barStyleHeight_ > 0 ? barStyleHeight_ : s.thickness, s.min, s.max);
        d.slider(y, "desktop/slider/stylepx", "height", "Height", "", std::to_string(h) + " px", {float(s.min), float(s.max), 1, float(h)},
                 std::to_string(s.min), std::to_string(s.max), !readOnly_);
        d.divider(y);
        const PillSpec back{.text = "Back to built-in", .icon = "undo", .variant = PillVariant::Outlined, .compact = true, .enabled = !readOnly_};
        float cy;
        const float bw = pillWidth(ui_, back);
        const float bx = d.row(y, "dashboard", "Built-in bar", "The layout above, with its own settings.", bw, cy);
        pillButton(ui_, "desktop/plugbar/builtin", bx, cy - pillHeight(back) / 2, back);
        y += 63;
    }
    y += 24;
}

void App::desktopStepCard(int k, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    static const struct { const char *title, *icon; } kinds[3] = {
        {"Screen brightness", "brightness_high"}, {"Keyboard backlight", "keyboard"}, {"Volume", "volume_up"}};
    const Curve &c = osdSteps_[k];
    const auto levels = curveLevels(c);
    const std::string base = "desktop/steps/" + std::to_string(k);
    const PillSpec add{.text = "Add range", .icon = "add", .variant = PillVariant::Tonal, .zoomHover = true};
    const PillSpec reset{.text = "Reset", .icon = "restart_alt", .variant = PillVariant::Tonal, .zoomHover = true};
    const float aw = pillWidth(ui_, add), rw = pillWidth(ui_, reset), tw = aw + 8 + rw;
    const std::string desc = std::to_string(levels.size() - 1) + " presses from 0 to 100%";
    const float hh = d.rowH(desc, tw), tierH = 48;
    card({x, y, w, hh + 36 + tierH * float(c.size())});

    float cy;
    const float cx = d.row(y, kinds[k].icon, kinds[k].title, desc, tw, cy);
    pillButton(ui_, base + "/add", cx, cy - 16, add);
    pillButton(ui_, base + "/reset", cx + aw + 8, cy - 16, reset);
    y += hh;

    // Levels strip: tier ranges tinted, a tick per reachable level.
    const float sx = x + 56, sw = w - 56 - kPad;
    int lo = 0;
    for (size_t i = 0; i < c.size(); ++i) {
        rect(ui_, {sx + sw * lo / 100.f, y + 4, sw * float(c[i].first - lo) / 100.f, 12}, 3,
             i % 2 == 0 ? P.secondaryContainer : P.primaryContainer);
        lo = c[i].first;
    }
    for (int lv : levels) fill(ui_, {std::round(sx + sw * lv / 100.f) - 0.5f, y + 2, 1, 16}, 0, fade(P.colorOnSurface, 0.55f));
    label(ui_, "0", {sx, y + 19, 40, 12}, type::labelSmall, P.colorOnSurfaceVariant);
    label(ui_, "100%", {sx + sw - 40, y + 19, 40, 12}, type::labelSmall, P.colorOnSurfaceVariant, Align::Right);
    y += 36;

    for (size_t i = 0; i < c.size(); ++i) {
        const int tlo = i > 0 ? c[i - 1].first : 0;
        const int thi = i + 1 < c.size() ? c[i + 1].first : 101;
        const bool last = i + 1 == c.size();
        fill(ui_, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(P.outlineVariant, 0.6f));
        const float rcy = y + tierH / 2;
        const std::string id = base + "/" + std::to_string(i);
        float rx = x + 56;
        label(ui_, std::to_string(tlo) + "% up to", {rx, rcy - 10, 72, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
        rx += 82;
        d.stepper(id + "/up", rx, rcy, 52, std::to_string(c[i].first) + "%", c[i].first > tlo + 1, c[i].first < thi - 1, !last);
        rx += Draw::stepperW(52) + 10;
        label(ui_, "by", {rx, rcy - 10, 20, 20}, type::bodyMedium, P.colorOnSurfaceVariant);
        rx += 30;
        d.stepper(id + "/step", rx, rcy, 96, std::to_string(c[i].second) + "% / press", c[i].second > 1,
                  c[i].second < std::max(1, c[i].first - tlo));
        if (c.size() > 1)
            iconButton(ui_, id + "/del", x + w - kPad - 30, rcy - 15, {.icon = "delete", .size = 30, .zoomHover = true});
        y += tierH;
    }
    y += 16;
}

void App::desktopOsd(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const Draw d{ui_, x, w, P};
    section("osd", "On-screen display", x, y, w);
    d.para(y, "Volume and brightness popups rise from the bottom edge, right above their keys. Line them up with the keyboard: both are shown while this page is open.");
    y += 6;

    {
        const ListRowSpec spec{.icon = "visibility", .text = "Show alignment preview",
                               .supportingText = "Keeps both popups on screen while you adjust them.",
                               .zoomHover = true, .trailingWidth = kSwitchW, .flags = kClick};
        const float rh = listRowHeight(spec) + 8;
        card({x, y, w, rh});
        const Box slot = listRow(ui_, "desktop/osd/preview", {x + 4, y + 4, w - 8, rh - 8}, spec);
        toggleSwitch(ui_, "desktop/osd/preview/sw", slot.x, slot.cy() - kSwitchH / 2, osdPreviewWanted_, true, false);
        y += rh + 24;
    }

    d.group(y, "Placement");
    const int maxOff = desktopOsdMaxOffset(), off = desktopOsdOffset();
    const std::string kd = "Width of one media key, gap included. Brightness spans 2 keys, volume 3.";
    const std::string ld = "From the screen's left edge to the brightness-down key.";
    const PillSpec center{.text = "Center", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = osdLeft_ >= 0};
    const float stW = Draw::stepperW(72), cw = pillWidth(ui_, center);
    card({x, y, w, Draw::sliderH(kd) + 1 + 56 + 1 + Draw::sliderH(ld) + 1 + 56});
    d.slider(y, "desktop/slider/osdkey", "keyboard", "Key size", kd, std::to_string(osdKey_) + " px",
             {24, 160, 1, float(osdKey_)}, "24", "160");
    d.divider(y);
    float cy;
    float cx = d.row(y, "", "Fine-tune key size", "", stW, cy);
    d.stepper("desktop/osd/key", cx, cy, 72, std::to_string(osdKey_) + " px", osdKey_ > 24, osdKey_ < 160);
    y += 56;
    d.divider(y);
    d.slider(y, "desktop/slider/osdleft", "format_indent_increase", "Distance from left edge", ld, std::to_string(off) + " px",
             {0, float(std::max(1, maxOff)), 1, float(off)}, "0", std::to_string(maxOff), maxOff > 0);
    d.divider(y);
    cx = d.row(y, "", "Fine-tune position", "", stW + 8 + cw, cy);
    d.stepper("desktop/osd/left", cx, cy, 72, std::to_string(off) + " px", off > 0, off < maxOff);
    pillButton(ui_, "desktop/osd/center", cx + stW + 8, cy - 16, center);
    y += 56 + 24;

    d.group(y, "Key steps");
    d.para(y, "How far one press moves each setting. Split 0–100% into ranges with their own step, e.g. fine 1% steps near the bottom and bigger ones above. A step never jumps past the end of its range.");
    for (int k = 0; k < 3; ++k) desktopStepCard(k, x, y, w);
}

}  // namespace settings
