#include "shell_ui/bar/control_popout.hpp"
#include "shell_ui/base/hero.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/controls.hpp"
#include "shell_ui/bar/status_glyphs.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
// "s12,14" (a row of the app volumes): the stream indices.
std::vector<uint32_t> streamIndices(const std::string &id) {
    std::vector<uint32_t> out;
    std::string cur;
    for (char c : id.substr(1) + ",") {
        if (c != ',') {
            cur += c;
            continue;
        }
        if (!cur.empty() && cur.size() <= 9 && cur.find_first_not_of("0123456789") == std::string::npos) out.push_back(uint32_t(std::stoul(cur)));
        cur.clear();
    }
    return out;
}
// The measures are the kit's tokens (palette.hpp: spacing, the corner scale, the type scale).
constexpr float kW = 380, kPad = space4, kHeaderH = 48, kTabsH = 40, kBodyTop = kHeaderH + kTabsH + space2;
constexpr float kMinH = 160, kMaxH = 640, kFirstH = 460;  // kFirstH: a tab's height before it was ever drawn
constexpr float kTileH = 60, kTileR = radiusLg, kChevW = 34, kRunH = 56, kGap = space2, kTabGap = 4;
constexpr float kSlide = space6;  // how far a pane slides as tabs change
constexpr Font kSection{type::labelSmall.size, 600};  // the section headers (SECTION in the shell's panels)
constexpr uint32_t kTab = 0xff09, kIsoLeftTab = 0xfe20, kPageUp = 0xff55, kPageDown = 0xff56;
constexpr uint32_t kEscape = 0xff1b, kHoldMs = 800, kCopiedMs = 1500;

std::string upper(std::string s) {
    for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
// "400 Series Chipset Family On-Package HD Audio Internal Microphone 2" -> "Internal Microphone 2".
std::string shortName(const std::string &n) {
    const size_t at = n.find("HD Audio ");
    return at == std::string::npos || at + 9 >= n.size() ? n : n.substr(at + 9);
}
// The top bar's Wi-Fi icons (topbar_glue.cpp), so the list and the bar agree.
const char *wifiGlyph(int s) { return s >= 67 ? "wifi" : s >= 34 ? "wifi_2_bar" : "wifi_1_bar"; }
const char *deviceGlyph(const std::string &kind) { return kind == "headphones" ? "headphones" : kind == "laptop" ? "computer_sound" : kind == "hdmi" ? "tv" : kind == "mic" ? "mic" : "speaker"; }
std::string duration(int64_t sec) {
    const int64_t m = std::max<int64_t>(1, (sec + 30) / 60);
    return m < 60 ? std::to_string(m) + " min" : std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
}
std::string band(int mhz) { return mhz <= 0 ? "" : mhz < 3000 ? "2.4 GHz" : mhz < 5925 ? "5 GHz" : "6 GHz"; }
const char *profileName(const std::string &p) { return p == "power-saver" ? "Saver" : p == "performance" ? "Performance" : "Balanced"; }
bool tsOn(const svc::Tailscale &t) { return t.state == "Running" || t.state == "Starting"; }
const char *osGlyph(const std::string &os) {
    std::string l;
    l.reserve(os.size());
    for (char c : os) l += char(std::tolower(static_cast<unsigned char>(c)));
    if (l == "android" || l == "ios") return "smartphone";
    if (l == "tvos") return "tv";
    return "computer";
}
}  // namespace

ControlPopout::ControlPopout(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host),
      keys_(host, ui_, {"rail", "pane", "head"}, "pane",
            {.button = [this](uint32_t b, bool down) { onEvent(down ? ui_.press(b) : ui_.release(b)); }, .reveal = [this](const AccessNode &n) { reveal(n); },
             .damage = [this] { damageAll(); }}) {}

ControlPopout::~ControlPopout() {
    for (ms_handle t : {closeTimer_, holdTimer_, copiedTimer_})
        if (t) host_.timerCancel(t);
    destroyNode();
}

void ControlPopout::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    boxH_ = canvasH_ = 0;
    heroSheet_.reset();
}

void ControlPopout::dismiss() {
    open_ = false;
    keys_.closed();
    copiedIp_.clear();
    for (ms_handle *t : {&closeTimer_, &holdTimer_, &copiedTimer_}) {
        if (*t) host_.timerCancel(*t);
        *t = 0;
    }
    destroyNode();
}

float ControlPopout::left() const {
    // Under the top bar: its right edge `edge` in from the screen's.
    return frame::sheetPlace(cfg_, kW, barH(), float(cfg_.screenWidth) - cfg_.edge - kW, h1_).x;
}

float ControlPopout::topY() const {
    return frame::sheetPlace(cfg_, kW, barH(), 0, h1_).y;
}

// Placed off the sidebar's bar by: the box (beside the right or left bar), the whole canvas over
// the bottom bar (it stands on the bar; the box grows up inside it).
float ControlPopout::barH() const { return cfg_.bar.edge == hero::kEdgeBottom ? std::ceil(maxHeight()) : h1_; }

// Over the bottom bar the content is drawn at the canvas's bottom, where the box stands.
float ControlPopout::yOff() const { return cfg_.bar.edge == hero::kEdgeBottom ? std::max(0.f, std::ceil(maxHeight()) - std::ceil(h1_)) : 0.f; }

float ControlPopout::maxHeight() const {
    const float room = cfg_.screenHeight > 0 ? float(cfg_.screenHeight) - cfg_.top - 24 : kMaxH;
    return std::max(kMinH, std::min(kMaxH, room));
}

// The height the tab's content asks for: the core springs the box to it (the
// canvas is already as tall as the sheet can get, painted at this height).
void ControlPopout::retarget(float h, uint64_t now) {
    (void)now;
    h = std::clamp(h, kMinH, maxHeight());
    knownH_[tab_] = h;
    if (std::fabs(h - h1_) < 0.5f) return;
    h1_ = h;
    boxH_ = int32_t(std::ceil(h1_));
    heroSheet_.setBoxHeight(h1_);
    // The layout (the scrolling view) follows the target.
    damageAll();
}

std::vector<ControlPopout::Tab> ControlPopout::tabs() const {
    const svc::Status &s = cfg_.status;
    std::vector<Tab> t;
    t.push_back({"overview", "tune", "Control", "", {}});
    if (s.audio.present) t.push_back({"audio", "volume_up", "Sound", "sound", audioGlyph(s.audio)});
    if (s.network.present) t.push_back({"wifi", "wifi", "Network", "wifi", networkGlyph(s.network)});
    if (s.bluetooth.available) t.push_back({"bluetooth", "bluetooth", "Bluetooth", "bluetooth", bluetoothGlyph(s.bluetooth)});
    if (s.battery.present) t.push_back({"battery", "battery_full", "Battery", "power", batteryGlyph(s.battery)});
    else if (!s.battery.profile.empty()) t.push_back({"battery", "bolt", "Power", "power", {}});  // a desktop: its power mode
    if (s.tailscale.available) t.push_back({"tailscale", "tailscale", "Tailscale", "wifi", {}});
    t.push_back({"display", "brightness_medium", "Display", "display", displayGlyph(cfg_.dark, cfg_.warmthK < 6500)});
    return t;
}

void ControlPopout::send(const svc::Command &c) {
    if (!handler_) return;
    ControlAction a;
    a.kind = ControlAction::Command;
    a.command = c;
    handler_(a);
}

void ControlPopout::act(ControlAction::Kind kind, int value, const std::string &text) {
    if (!handler_) return;
    ControlAction a;
    a.kind = kind;
    a.value = value;
    (kind == ControlAction::Settings || kind == ControlAction::OldSettings ? a.page : a.text) = text;
    handler_(a);
}

void ControlPopout::copyIp(const std::string &ip) {
    if (ip.empty()) return;
    if (handler_) {
        ControlAction a;
        a.kind = ControlAction::Copy;
        a.text = ip;
        handler_(a);
    }
    copiedIp_ = ip;
    if (copiedTimer_) host_.timerCancel(copiedTimer_);
    copiedTimer_ = host_.timerStart(kCopiedMs, false);
    damageAll();
}

// The Wi-Fi list is asked for only while its tab shows.
void ControlPopout::setTab(const std::string &t) {
    if (t == tab_) return;
    if (open_ && tab_ == "wifi") send({svc::Command::WifiList, {}, {}, 0, false});
    // The outgoing pane, as it was, and which side the new one comes from (the rail's order).
    const std::vector<Tab> ts = tabs();
    int from = -1, to = -1;
    for (size_t i = 0; i < ts.size(); ++i) {
        if (ts[i].key == tab_) from = int(i);
        if (ts[i].key == t) to = int(i);
    }
    tabDir_ = to >= from ? 1.f : -1.f;
    prevTab_ = tab_;
    prevScroll_ = scroll_;
    tab_ = t;
    scroll_ = 0;
    dragId_.clear();
    copiedIp_.clear();
    if (copiedTimer_) host_.timerCancel(copiedTimer_), copiedTimer_ = 0;
    if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
    if (open_ && tab_ == "wifi") send({svc::Command::WifiList, {}, {}, 0, true});
}

std::string ControlPopout::tabName() const {
    for (const Tab &t : tabs())
        if (t.key == tab_) return t.name;
    return "Control";
}

void ControlPopout::reveal(const AccessNode &n) {
    const float top = kBodyTop + space2, bottom = h1_ - kPad - space2;
    scroll_ = std::max(0.f, scroll_ + (n.y < top ? n.y - top : n.y + n.h > bottom ? std::min(n.y + n.h - bottom, n.y - top) : 0.f));  // draw() holds it to the end
}

void ControlPopout::open(const std::string &tab, bool byKey) {
    if (open_) {
        setTab(tab);
        if (byKey && !keys_.active()) keys_.opened(true);
        damageAll();
        return;
    }
    open_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    if (copiedTimer_) host_.timerCancel(copiedTimer_), copiedTimer_ = 0;
    copiedIp_.clear();
    tab_ = tab;
    prevTab_.clear();
    scroll_ = 0;
    dragId_.clear();
    if (tab_ == "wifi") send({svc::Command::WifiList, {}, {}, 0, true});
    // It starts at the height the tab had last time (the first paint corrects it).
    auto known = knownH_.find(tab_);
    h1_ = std::clamp(known != knownH_.end() ? known->second : kFirstH, kMinH, maxHeight());
    ui_.reset();
    keys_.opened(byKey);
    ui_.pointerMove(px_ - left(), py_ - topY() - yOff());
    boxH_ = int32_t(std::ceil(h1_));
    // Closing: the canvas is still there and the run turns round from where it is.
    if (!heroSheet_.live()) placed_ = false;
    place();
    // Painted once at the sheet's size; the core grows the box out of its button.
    const hero::Launch l = launch_;
    launch_ = {};
    heroSheet_.open(canvas_, heroSpec(), l);
}

void ControlPopout::close() {
    if (!open_) return;
    open_ = false;
    keys_.closed();
    if (tab_ == "wifi") send({svc::Command::WifiList, {}, {}, 0, false});
    ui_.pointerLeave();
    copiedIp_.clear();
    if (copiedTimer_) host_.timerCancel(copiedTimer_), copiedTimer_ = 0;
    if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
    heroSheet_.close();
    // The node goes when the core says the box is shut (settled()); this is only the fallback.
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(uint32_t(cfg_.theme.curve("standard").firmDuration + 600), false);
    damageAll();
}

void ControlPopout::update(const ControlConfig &cfg) {
    const bool geom = cfg.movedFrom(cfg_) || cfg.edge != cfg_.edge;
    const bool changed = !(cfg == cfg_);
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (themed && heroSheet_.live()) heroSheet_.setFill(heroSpec().fill);
    if (cfg_.warmthK < 6500) warmK_ = cfg_.warmthK;
    if (!open_ || !changed) return;
    if (geom) placed_ = false;
    place();
}

// The canvas is as tall as the sheet can get; the box shown of it is the core's.
void ControlPopout::place() {
    if (fit()) return;
    damageAll();
}

// True if the node was placed or resized (its new texture is painted whole).
bool ControlPopout::fit() {
    if (!open_ && !canvas_) return false;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS), placed_ = false;
    if (!canvas_) return false;
    const int32_t h = int32_t(std::ceil(maxHeight()));
    if (placed_ && h == canvasH_) return false;
    host_.nodeSet(canvas_, Node().screen().rect(int32_t(left()), int32_t(topY()), int32_t(kW), h).z(cfg_.z).material(material_).rim(true).shadow(true).catchPointer(true).instant());
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(float(h) * float(cfg_.scale))), false);
    canvasH_ = h;
    placed_ = true;
    if (open_ && heroSheet_.live()) heroSheet_.replace(canvas_, heroSpec());
    damageAll();
    return true;
}

// The sheet's two ends for the core's hero (protocols/hero.cpp's drop): it hangs from the bar
// in the bar's own colour, its box the height the tab's content asks for out of a canvas as
// tall as the sheet gets; a sidebar's popout is a card of its own.
hero::Spec ControlPopout::heroSpec() const {
    return frame::sheetSpec(cfg_, {int32_t(left()), int32_t(topY()), int32_t(kW), canvasH_}, h1_);
}

ms_rect ControlPopout::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(left()), int32_t(topY() + yOff()), int32_t(kW), boxH_};
}

void ControlPopout::setGlass(uint32_t material) {
    if (!cfg_.theme.glass && cfg_.sideRight < 0 && cfg_.sideLeft < 0) material = MS_MATERIAL_NONE;
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

// The core's box landed (open) or shut (closing).
bool ControlPopout::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) {
        heroSheet_.landed();
        damageAll();
    } else {
        if (closeTimer_) host_.timerCancel(closeTimer_);
        closeTimer_ = 0;
        destroyNode();
    }
    return true;
}

void ControlPopout::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

bool ControlPopout::timer(ms_handle t) {
    if (keys_.timer(t)) return true;
    if (t && t == holdTimer_) {
        holdTimer_ = 0;
        if (open_) onEvent(ui_.hold());
        if (ui_.takeDirty()) damageAll();
        return true;
    }
    if (t && t == copiedTimer_) {
        copiedTimer_ = 0;
        copiedIp_.clear();
        damageAll();
        return true;
    }
    if (t && t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    return false;
}

bool ControlPopout::contains(double x, double y) const {
    return open_ && x >= left() && x < left() + kW && y >= topY() + yOff() && y < topY() + yOff() + float(boxH_);
}

void ControlPopout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - left(), y - topY() - yOff());
    if (ui_.takeDirty()) damageAll();
}

bool ControlPopout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool inside = contains(px_, py_);
    if (pressed) {
        if (!inside) {
            close();
            return false;
        }
        keys_.pointer();
        onEvent(ui_.press(button));
        if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
        if (ui_.holdPending()) holdTimer_ = host_.timerStart(kHoldMs, false);
    } else {
        if (holdTimer_) host_.timerCancel(holdTimer_), holdTimer_ = 0;
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty()) damageAll();
    return inside;
}

bool ControlPopout::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const double px = kit::scrollDelta(dy, v120y, source);
    const float view = float(boxH_) - kBodyTop - kPad;
    scroll_ = std::clamp(scroll_ + float(px), 0.f, std::max(0.f, contentH_ - view));
    damageAll();
    return true;
}

bool ControlPopout::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    // Ctrl+Tab, Ctrl+Page Down: the next tab.
    const bool back = sym == kPageUp || sym == kIsoLeftTab || (sym == kTab && (mods & MS_MOD_SHIFT));
    if (keys_.active() && (mods & MS_MOD_CTRL) && !(mods & (MS_MOD_ALT | MS_MOD_LOGO)) && (back || sym == kTab || sym == kPageDown)) {
        const std::vector<Tab> ts = tabs();
        size_t at = 0;
        while (at + 1 < ts.size() && ts[at].key != tab_) ++at;
        setTab(ts[(at + (back ? ts.size() - 1 : 1)) % ts.size()].key);
        keys_.turned();
        damageAll();
        return true;
    }
    if (sym != kEscape) return keys_.key(sym, mods);
    close();
    return true;
}

// ---- what a click does ----------------------------------------------------------------------

void ControlPopout::onEvent(const Event &e) {
    if (!e || !open_) return;
    const svc::Status &st = cfg_.status;
    using K = svc::Command::Kind;
    std::string rest;
    // A slider: the press and the drag set the level; the snapshot comes back later.
    if ((e.kind == Event::Press || e.kind == Event::Drag) && e.under("sl:", &rest)) {
        const bool bright = rest.rfind("bright:", 0) == 0;
        const float maxV = rest == "in" || bright || rest == "kbd" ? 100.f : 150.f;
        const int v = int(std::lround(sliderValue(e, SliderRange{bright ? 1.f : 0.f, maxV, 1, 0})));
        dragId_ = e.id, dragValue_ = v;
        if (bright) act(ControlAction::Brightness, v, rest.substr(7));
        else if (rest == "kbd") act(ControlAction::KbdBacklight, v);
        else if (rest == "out") send({K::OutVolume, {}, {}, double(v), false});
        else if (rest == "in") send({K::InVolume, {}, {}, double(v), false});
        else if (rest.rfind("s", 0) == 0)
            for (uint32_t index : streamIndices(rest))  // an app's streams move together
                send({K::StreamVolume, std::to_string(index), {}, double(v), false});
        damageAll();
        return;
    }
    if (e.kind == Event::Release) {
        dragId_.clear();
        damageAll();
        return;
    }
    if (e.is("settings") && (e.kind == Event::Click || e.kind == Event::Hold)) {
        for (const Tab &t : tabs())
            if (t.key == tab_ && !t.page.empty()) {
                act(e.kind == Event::Hold ? ControlAction::OldSettings : ControlAction::Settings, 0, t.page);
                close();
                return;
            }
        return;
    }
    if (e.kind != Event::Click) return;
    if (e.is("close")) {
        close();
    } else if (e.under("tab/", &rest)) {
        setTab(rest);
    } else if (e.under("open:", &rest)) {
        setTab(rest);
    } else if (e.under("run:", &rest)) {
        close();
        act(ControlAction::Run, 0, rest);
    } else if (e.is("tile:audio")) {
        send({K::OutMute, {}, {}, 0, !st.audio.outMuted});
    } else if (e.is("tile:display") || e.is("warm")) {
        act(ControlAction::Warmth, cfg_.warmthK < 6500 ? 6500 : warmK_);
    } else if (e.under("warm/", &rest)) {
        act(ControlAction::Warmth, std::atoi(rest.c_str()));
    } else if (e.is("dark")) {
        act(ControlAction::Dark, cfg_.dark ? 0 : 1);
    } else if (e.under("awake/", &rest)) {
        act(ControlAction::StayAwake, std::atoi(rest.c_str()));
    } else if (e.under("vpn:", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < st.network.vpns.size()) {
            const svc::VpnConnection &v = st.network.vpns[i];
            const bool on = !(v.active || v.connecting);
            send({K::VpnToggle, v.connPath, on ? std::string() : v.activePath, 0, on});
        }
    } else if (e.is("tile:wifi") || e.is("wifi:radio")) {
        send({K::WifiEnable, {}, {}, 0, !st.network.wifiEnabled});
    } else if (e.is("tile:bluetooth") || e.is("bt:radio")) {
        send({K::BtPower, {}, {}, 0, !st.bluetooth.powered});
    } else if (e.is("tile:tailscale") || e.is("ts:radio")) {
        send({K::TailscaleUp, {}, {}, 0, !tsOn(st.tailscale)});
    } else if (e.is("tile:battery")) {
        const std::string &p = st.battery.profile;
        if (p.empty()) setTab("battery");  // nothing to step
        else send({K::PowerProfile, {}, p == "power-saver" ? "balanced" : p == "balanced" ? "performance" : "power-saver", 0, false});
    } else if (e.under("mute:", &rest)) {
        if (rest == "kbd") {
            act(ControlAction::KbdBacklight, cfg_.kbdBacklight > 0 ? 0 : -1);
        } else if (rest == "out") send({K::OutMute, {}, {}, 0, !st.audio.outMuted});
        else if (rest == "in") send({K::InMute, {}, {}, 0, !st.audio.inMuted});
        else if (rest.rfind("s", 0) == 0) {
            // The app's streams: all muted -> all on, else all muted.
            const std::vector<uint32_t> indices = streamIndices(rest);
            bool allMuted = !indices.empty();
            for (const svc::AudioStream &s : st.audio.streams)
                if (std::find(indices.begin(), indices.end(), s.index) != indices.end()) allMuted = allMuted && s.muted;
            for (uint32_t index : indices) send({K::StreamMute, std::to_string(index), {}, 0, !allMuted});
        }
    } else if (e.under("sink:", &rest)) {
        send({K::DefaultSink, rest, {}, 0, false});
    } else if (e.under("net:", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < st.network.networks.size()) {
            const svc::WifiNetwork &n = st.network.networks[i];
            if (n.active) return;
            if (n.secure && !n.known) {
                // A password is the Settings page's (the shell's dialog).
                act(ControlAction::Settings, 0, "wifi");
                close();
            } else {
                send({K::WifiConnect, n.ssid, {}, 0, false});
            }
        }
    } else if (e.under("bt:", &rest) && std::isdigit(static_cast<unsigned char>(rest[0]))) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < st.bluetooth.devices.size()) {
            const svc::BtDevice &d = st.bluetooth.devices[i];
            if (d.state.empty()) send({d.connected ? K::BtDisconnect : K::BtConnect, d.path, {}, 0, false});
        }
    } else if (e.is("bt:pair")) {
        act(ControlAction::Settings, 0, "bluetooth");
        close();
    } else if (e.under("pm/", &rest)) {
        send({K::PowerProfile, {}, rest, 0, false});
    } else if (e.is("fullonce")) {
        // On = the limit holds: asking for the full charge is the opposite (BatteryStatus.limitSwitch).
        const bool limited = st.battery.limitAvailable && !st.battery.fullOnce;
        send({K::ChargeFullOnce, {}, {}, 0, limited});
    } else if (e.is("ts:row:self") || e.is("ts:copy:self")) {
        copyIp(st.tailscale.selfIp);
    } else if ((e.under("ts:row:", &rest) || e.under("ts:copy:", &rest)) && !rest.empty() &&
               std::isdigit(static_cast<unsigned char>(rest[0]))) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < st.tailscale.peers.size()) copyIp(st.tailscale.peers[i].ip);
    }
    damageAll();
}

// ---- drawing --------------------------------------------------------------------------------

void ControlPopout::switchRow(const std::string &id, const char *icon, const std::string &text, const std::string &sup, bool on, float x, float w, float &y,
                              const StateGlyph &state) {
    ListRowSpec r;
    r.ownIcon = bool(state);
    r.icon = icon, r.text = text, r.supportingText = sup;
    r.zoomHover = true;
    r.trailingWidth = kSwitchW;
    const Box b{x, y, w, listRowHeight(r)};
    const Box slot = listRow(ui_, id, b, r);
    toggleSwitch(ui_, id + "/sw", slot.x, slot.cy() - kSwitchH / 2, on, true, false);
    if (state) {
        const float cx = isRtl() ? b.right() - r.leftPadding - 10 : b.x + r.leftPadding + 10;
        drawStateGlyph(ui_, id, {cx - 11, b.cy() - 11, 22, 22}, state, ui_.pal().windowCard, 1, &ui_.pal().colorOnSurfaceVariant);
    }
    y += b.h + 4;
}

// SoundPanel's LevelRow: the title and device, then mute/icon, the slider and the number.
void ControlPopout::level(const std::string &id, const std::string &title, const std::string &device, const char *icon, const char *offIcon, int value,
                          bool muted, int maxLevel, float x, float w, float &y, int minLevel, bool canToggle, const char *toggleTip) {
    const Palette &P = ui_.pal();
    const std::string says = id == "out" ? "Volume" : id == "in" ? "Microphone" : id == "kbd" ? "Keyboard backlight"
                             : id.rfind("bright:", 0) != 0 ? title + " volume" : title.empty() ? "Brightness" : title + " brightness";
    if (!title.empty()) {
        const std::string up = upper(title);
        text(ui_, up, x, y + 12, kSection, P.colorOnSurfaceVariant);
        const float titleW = textWidth(ui_, up, kSection) + 8;
        if (w > titleW && !device.empty())
            label(ui_, device, {x + titleW, y, w - titleW, 16}, type::bodySmall, P.colorOnSurfaceVariant, Align::Right);
        y += 20;
    }
    if (canToggle) {
        IconButtonSpec m;
        m.icon = muted ? offIcon : icon, m.size = 34, m.iconSize = 19, m.variant = Variant::Tonal, m.zoomHover = true;
        m.tip = toggleTip ? toggleTip : (muted ? "Unmute" : "Mute");
        m.swapIcon = true;  // muting swaps the glyph in place
        iconButton(ui_, "mute:" + id, x, y, m);
        if (ui_.access())
            ui_.describe("mute:" + id, {x, y, 34, 34}, {.role = Role::Toggle, .name = says, .states = kAccCheckable | accIf(id == "kbd" ? value > 0 : !muted, kAccChecked)});
    } else {
        circle(ui_, x + 17, y + 17, 17, P.secondaryContainer);
        glyph(ui_, icon, x + 17, y + 17, 19, P.colorOnSecondaryContainer);
    }
    const std::string sid = "sl:" + id;
    const bool dragging = dragId_ == sid;
    const int shown = std::clamp(dragging ? dragValue_ : value, minLevel, maxLevel);
    LevelSliderSpec s;
    s.range = {float(minLevel), float(maxLevel), 1, float(shown)};
    s.boostFrom = maxLevel > 100 ? 100.f : -1.f;
    s.enabled = !muted;
    s.name = says, s.keyStep = 5;
    s.ringColor = P.windowCard;
    levelSlider(ui_, sid, {x + 34 + 6, y, w - 34 - 6 - 40 - 6, 34}, s);
    // The number: tertiary and semibold past 100 % (LevelRow's), the colour fading with the slider's.
    const bool boosting = shown > 100 && !muted;
    const float bt = ui_.ease(sid + "#num", boosting ? 1.f : 0.f, "fade");
    text(ui_, std::to_string(shown) + "%", x + w, midBaseline(ui_, type::bodySmall, y, 34), boosting ? type::bodySmall.bold(600) : type::bodySmall,
         mix(P.colorOnSurfaceVariant, P.tertiary, bt), Align::Right);
    y += 34 + (title.empty() ? 6 : 12);
}

void ControlPopout::section(const char *title, float x, float &y) {
    text(ui_, title, x, y + 12, kSection, ui_.pal().colorOnSurfaceVariant);
    y += 22;
}

void ControlPopout::divider(float x, float w, float &y) {
    fill(ui_, {x, y - 6, w, 1}, 0, fade(ui_.pal().outlineVariant, 0.7f));
    y += 6;
}

void ControlPopout::tabGlyph(const std::string &id, const Tab &t, float cx, float cy, float size, Rgba color, Rgba ground, float fillAxis) {
    if (t.state) drawStateGlyph(ui_, id, {cx - size / 2, cy - size / 2, size, size}, t.state, ground, 1, &color);
    else swapGlyph(id, t.icon, cx, cy, size, color, fillAxis);
}

// An item's large button: the body switches it, the arrow (past a hairline) opens its tab.
void ControlPopout::tile(const Tab &t, const std::string &sub, bool on, Box b) {
    const Palette &P = ui_.pal();
    // On, the container fills out from the centre (the kit's CenterFill, as a checked IconButton's);
    // the content colour fades with it.
    const float a = ui_.ease("tile:" + t.key + "#on", on ? 1.f : 0.f, "fade");
    const Rgba fg = mix(P.colorOnSurface, P.colorOnPrimaryContainer, a);
    fill(ui_, b, kTileR, P.surfaceContainerLow);
    centerFill(ui_, "tile:" + t.key + "#well", b, on, P.primaryContainer, kTileR);
    const Box body{b.x, b.y, b.w - kChevW - 1, b.h}, chev{b.right() - kChevW, b.y, kChevW, b.h};
    tabGlyph("tile:" + t.key, t, b.x + space3 + 11, b.cy(), 24, fg, mix(P.surfaceContainerLow, P.primaryContainer, a), a);
    const float tx = b.x + space3 + 22 + space3 - 2, tw = body.w - (tx - b.x) - space1;
    label(ui_, t.name, {tx, b.y + 11, tw, 18}, type::labelLarge, fg);
    label(ui_, sub, {tx, b.y + 30, tw, 18}, type::bodySmall, fade(fg, 0.8f));
    fill(ui_, {chev.x - 1, b.cy() - 14, 1, 28}, 0, fade(fg, 0.12f + 0.06f * a));
    glyph(ui_, "chevron_right", chev.cx(), b.cy(), 20, fg);
    Layer l;
    l.zoomHover = true;
    stateLayer(ui_, "tile:" + t.key, body, kTileR, fg, l);
    stateLayer(ui_, "open:" + t.key, chev, kTileR, fg, l);
    if (ui_.access()) {
        // The battery's steps through the power modes: not on or off.
        const bool steps = t.key == "battery";
        ui_.describe("tile:" + t.key, body, {.role = steps ? Role::Button : Role::Toggle, .name = t.name, .description = sub, .states = steps ? 0u : kAccCheckable | accIf(on, kAccChecked)});
        ui_.describe("open:" + t.key, chev, {.role = Role::Button, .name = "More about " + t.name, .states = kAccPopup});
    }
}

void ControlPopout::drawOverview(float x, float w, float &y) {
    const Palette &P = ui_.pal();
    const svc::Status &st = cfg_.status;
    // One large button per item, two to a row.
    const float tw = (w - kGap) / 2;
    size_t i = 0;
    for (const Tab &t : tabs()) {
        if (t.key == "overview") continue;
        std::string sub;
        bool on = false;
        if (t.key == "audio") {
            on = !st.audio.outMuted;
            sub = st.audio.outMuted ? "Muted" : std::to_string(st.audio.outVolume) + "% · " + shortName(st.audio.outName);
        } else if (t.key == "wifi") {
            const svc::Network &n = st.network;
            const std::string noNet = n.internet == 1 || n.internet == 3 ? " · No internet" : "";
            on = n.wifiEnabled;
            sub = n.wiredPrimary    ? (n.usbTethered ? "USB tethering" : "Ethernet") + noNet
                  : !n.wifiEnabled  ? "Off"
                  : n.connecting    ? "Connecting…"
                  : n.wifiConnected ? n.ssid + (!noNet.empty() ? noNet : band(n.frequency).empty() ? "" : " · " + band(n.frequency))
                                    : "Not connected";
        } else if (t.key == "bluetooth") {
            const svc::Bluetooth &b = st.bluetooth;
            on = b.powered;
            sub = b.powered ? "On" : "Off";
            if (b.powered && b.connected == 1) {
                for (const svc::BtDevice &d : b.devices)
                    if (d.connected) sub = d.name + (d.battery >= 0 ? " · " + std::to_string(d.battery) + "%" : "");
            } else if (b.powered && b.connected > 1) {
                sub = std::to_string(b.connected) + " connected";
            }
        } else if (t.key == "battery") {
            const svc::Battery &b = st.battery;
            on = !b.profile.empty() && b.profile != "balanced";
            if (b.present) sub = std::to_string(b.percent) + "%";
            if (!b.profile.empty()) sub += std::string(sub.empty() ? "" : " · ") + profileName(b.profile);
        } else if (t.key == "tailscale") {
            const svc::Tailscale &s = st.tailscale;
            on = tsOn(s);
            sub = s.state == "Running"      ? std::to_string(s.peersOnline) + " online"
                  : s.state == "NeedsLogin" ? "Signed out"
                  : s.state == "Starting"   ? "Starting…"
                                            : "Off";
        } else if (t.key == "display") {
            on = cfg_.warmthK < 6500;
            sub = on ? "Warm light · " + std::to_string(cfg_.warmthK) + " K" : "Warm light off";
        }
        tile(t, sub, on, {x + float(i % 2) * (tw + kGap), y + float(i / 2) * (kTileH + kGap), tw, kTileH});
        ++i;
    }
    if (i) y += float((i + 1) / 2) * (kTileH + kGap) - kGap + space4;
    // The levels.
    if (st.audio.present) level("out", "", "", "volume_up", "volume_off", st.audio.outVolume, st.audio.outMuted, 150, x, w, y);
    if (!cfg_.monitors.empty()) {
        const ControlConfig::Monitor &m = cfg_.monitors.front();
        const char *icon = m.percent < 50 ? "brightness_low" : "brightness_high";
        level("bright:" + m.name, "", "", icon, icon, m.percent, false, 100, x, w, y, 1, false);
    }
    if (cfg_.kbdBacklight >= 0) level("kbd", "", "", "keyboard", "keyboard", cfg_.kbdBacklight, false, 100, x, w, y, 0, true, cfg_.kbdBacklight > 0 ? "Turn off" : "Turn on");
    y += 2;
    fill(ui_, {x, y, w, 1}, 0, fade(P.outlineVariant, 0.7f));
    y += space3;
    // What isn't a state: the way out, and the settings.
    struct Run { const char *id; StateGlyph::Kind glyph; const char *name; };
    std::vector<Run> runs = {{"settings", StateGlyph::Settings, "Settings"}, {"lock", StateGlyph::Lock, "Lock"}, {"power", StateGlyph::Power, "Power"}};
    if (cfg_.canSwitch) runs.insert(runs.begin() + 1, {"switch", StateGlyph::SwitchUser, "Switch user"});  // the power menu's own
    const float cw = (w - float(runs.size() - 1) * kGap) / float(runs.size());
    for (size_t k = 0; k < runs.size(); ++k) {
        const Box b{x + float(k) * (cw + kGap), y, cw, kRunH};
        fill(ui_, b, kTileR, P.surfaceContainerLow);
        drawStateGlyph(ui_, std::string("run:") + runs[k].id, {b.cx() - 12, b.y + 7, 24, 24}, {runs[k].glyph, 0, "", false, 0}, P.surfaceContainerLow);
        label(ui_, runs[k].name, {b.x, b.y + 33, b.w, 16}, type::labelMedium, P.colorOnSurfaceVariant, Align::Center);
        stateLayer(ui_, std::string("run:") + runs[k].id, b, kTileR, P.colorOnSurface);
    }
    y += kRunH;
}

// Every monitor's brightness, the light's warmth, dark mode, the keyboard's light.
void ControlPopout::drawDisplay(float x, float w, float &y) {
    for (const ControlConfig::Monitor &m : cfg_.monitors) {
        const char *icon = m.percent < 50 ? "brightness_low" : "brightness_high";
        level("bright:" + m.name, m.label, "", icon, icon, m.percent, false, 100, x, w, y, 1, false);
    }
    if (cfg_.monitors.empty()) {
        text(ui_, "No monitor here lets its brightness be set", x, y + 14, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);
        y += 34;
    }
    divider(x, w, y);
    warmthRow(x, w, y);
    switchRow("dark", "dark_mode", "Dark mode", "", cfg_.dark, x, w, y, displayGlyph(cfg_.dark, false));
    if (cfg_.kbdBacklight >= 0) {
        y += 8;
        divider(x, w, y);
        level("kbd", "Keyboard backlight", cfg_.kbdName, "keyboard", "keyboard", cfg_.kbdBacklight, false, 100, x, w, y, 0, true,
              cfg_.kbdBacklight > 0 ? "Turn off" : "Turn on");
    }
}

void ControlPopout::warmthRow(float x, float w, float &y) {
    const bool on = cfg_.warmthK < 6500;
    switchRow("warm", "nightlight", "Warm light", on ? std::to_string(cfg_.warmthK) + " K" : "Off", on, x, w, y);
    std::vector<Segment> segs = {{"5500", "Slight", "", "5500 K"}, {"4500", "Warm", "", "4500 K"}, {"3500", "Warmer", "", "3500 K"}, {"2500", "Warmest", "", "2500 K"}};
    segmented(ui_, "warm", x, y + 2, segs, std::to_string(cfg_.warmthK), false, space3);
    y += 36 + 14;
}

void ControlPopout::drawAudio(float x, float w, float &y) {
    const svc::Audio &a = cfg_.status.audio;
    level("out", "Output", shortName(a.outName), "volume_up", "volume_off", a.outVolume, a.outMuted, 150, x, w, y);
    if (a.hasInput) {
        divider(x, w, y);
        level("in", "Microphone", shortName(a.inName), "mic", "mic_off", a.inVolume, a.inMuted, 100, x, w, y);
    }
    if (a.sinks.size() > 1) {
        divider(x, w, y);
        section("OUTPUT DEVICES", x, y);
        for (const svc::AudioDevice &d : a.sinks) {
            ListRowSpec r;
            r.icon = deviceGlyph(d.kind), r.text = shortName(d.description.empty() ? d.name : d.description);
            r.trailingIcon = d.isDefault ? "check" : "";
            r.zoomHover = true;
            listRow(ui_, "sink:" + d.name, {x, y, w, 40}, r);
            y += 44;
        }
        y += 8;
    }
    if (!a.streams.empty()) {
        divider(x, w, y);
        // One row per app: its streams share a scope (one launch, whichever process plays),
        // else a pid; the row's id lists their indices ("s12,14").
        struct Group {
            std::string key, id, title;
            int volume = 0;
            bool muted = true;
        };
        std::vector<Group> groups;
        for (const svc::AudioStream &s : a.streams) {
            const std::string key = !s.scope.empty() ? s.scope : s.pid ? "pid:" + std::to_string(s.pid) : "i:" + std::to_string(s.index);
            auto g = std::find_if(groups.begin(), groups.end(), [&](const Group &o) { return o.key == key; });
            if (g == groups.end()) {
                groups.push_back({key, "s" + std::to_string(s.index), s.app.empty() ? s.title : s.app, s.volume, s.muted});
                continue;
            }
            g->id += "," + std::to_string(s.index);
            g->volume = std::max(g->volume, s.volume);
            g->muted = g->muted && s.muted;
        }
        for (const Group &g : groups) level(g.id, g.title, "", "volume_up", "volume_off", g.volume, g.muted, 150, x, w, y);
    }
}

void ControlPopout::drawWifi(float x, float w, float &y) {
    const Palette &P = ui_.pal();
    const svc::Network &n = cfg_.status.network;
    switchRow("wifi:radio", n.wifiEnabled ? "wifi" : "wifi_off", "Wi-Fi",
              !n.wifiEnabled ? "Off"
              : n.connecting ? "Connecting to " + n.connectingSsid + "…"
              : !n.failedSsid.empty() ? "Couldn't connect to " + n.failedSsid + (n.failedReason.empty() ? "" : ": " + n.failedReason)
              : n.wifiConnected ? n.ssid + (n.portal ? " · Sign in required" : !n.wiredPrimary && (n.internet == 1 || n.internet == 3) ? std::string(" · No internet") : (band(n.frequency).empty() ? "" : " · " + band(n.frequency)) + (n.bitrate > 0 ? " · " + std::to_string(n.bitrate) + " Mb/s" : ""))
                                : "Not connected",
              n.wifiEnabled, x, w, y);
    if (n.wired) {
        // In use or standing by, and whether NetworkManager's check got through it.
        const int net = n.wiredPrimary ? n.internet : n.wiredInternet;
        const std::string label = std::string(n.usbTethered ? "USB tethering" : "Ethernet") + (n.wiredPrimary ? " · in use" : "") +
                                  (net == 1 || net == 3 ? " · No internet" : net == 2 ? " · Sign in required" : "");
        text(ui_, label, x + 12, y + 14, type::bodySmall, P.colorOnSurfaceVariant);
        y += 24;
    }
    // The VPNs NetworkManager knows (Tailscale has a tab of its own).
    if (!n.vpns.empty()) {
        y += 6;
        section("VPN", x, y);
        for (size_t i = 0; i < n.vpns.size(); ++i) {
            const svc::VpnConnection &v = n.vpns[i];
            switchRow("vpn:" + std::to_string(i), "vpn_key", v.id, v.connecting ? "Connecting…" : v.active ? "Connected" : "Off", v.active || v.connecting, x, w, y);
        }
    }
    y += 6;
    if (!n.wifiEnabled) return;
    if (!n.vpns.empty()) section("NETWORKS", x, y);
    if (n.networks.empty()) {
        text(ui_, n.scanning ? "Looking for networks…" : "No networks in range", x + w / 2, y + 30, type::bodyMedium, P.colorOnSurfaceVariant, Align::Center);
        y += 60;
        return;
    }
    for (size_t i = 0; i < n.networks.size(); ++i) {
        const svc::WifiNetwork &net = n.networks[i];
        ListRowSpec r;
        r.icon = wifiGlyph(net.strength);
        r.text = net.ssid;
        r.supportingText = net.active ? "Connected" : net.known ? "Saved" : band(net.frequency);
        r.trailingIcon = net.active ? "check" : net.secure && !net.known ? "lock" : "";
        r.trailingText = n.connecting && n.connectingSsid == net.ssid ? "Connecting…" : "";
        r.zoomHover = true;
        r.selected = net.active;
        listRow(ui_, "net:" + std::to_string(i), {x, y, w, listRowHeight(r)}, r);
        y += listRowHeight(r) + 2;
    }
}

void ControlPopout::drawBluetooth(float x, float w, float &y) {
    const svc::Bluetooth &b = cfg_.status.bluetooth;
    switchRow("bt:radio", "bluetooth", "Bluetooth",
              !b.powered ? "Off" : b.connected > 0 ? std::to_string(b.connected) + " connected" : "On · nothing connected", b.powered, x, w, y, bluetoothGlyph(b));
    y += 6;
    if (!b.powered) return;
    for (size_t i = 0; i < b.devices.size(); ++i) {
        const svc::BtDevice &d = b.devices[i];
        if (!d.paired && !d.connected && d.state.empty()) continue;
        ListRowSpec r;
        r.icon = d.connected ? "bluetooth_connected" : "bluetooth";
        r.text = d.name;
        r.supportingText = !d.error.empty() ? "Couldn't connect: " + d.error
                           : d.state == "connecting" ? "Connecting…"
                           : d.state == "disconnecting" ? "Disconnecting…"
                           : d.connected ? "Connected" : "Paired";
        r.trailingText = d.connected && d.battery >= 0 ? std::to_string(d.battery) + "%" : "";
        r.trailingIcon = d.connected ? "check" : "";
        r.zoomHover = true;
        listRow(ui_, "bt:" + std::to_string(i), {x, y, w, listRowHeight(r)}, r);
        y += listRowHeight(r) + 2;
    }
    ListRowSpec p;
    p.icon = "add", p.text = b.devices.empty() ? "No paired devices · Pair new device…" : "Pair new device…", p.zoomHover = true;
    listRow(ui_, "bt:pair", {x, y, w, 40}, p);
    y += 44;
}

void ControlPopout::drawBattery(float x, float w, float &y) {
    const Palette &P = ui_.pal();
    const svc::Battery &b = cfg_.status.battery;
    // The charge, and what it is doing.
    if (b.present) {
        text(ui_, std::to_string(b.percent) + "%", x, y + 34, type::displaySmall, P.colorOnSurface);
        std::string line, detail;
        char buf[32];
        if (b.charging) {
            line = b.toFull > 0 ? "Full in " + duration(b.toFull) : "Charging";
            if (b.watts > 0.5) std::snprintf(buf, sizeof buf, "Charging at %.1f W", b.watts), detail = buf;
            if (b.fullOnce) detail = "Charging to 100% once";
        } else if (b.plugged) {
            line = b.full ? "Fully charged" : b.limitHolding ? "Charge limit" : "Plugged in";
            detail = b.limitHolding ? "Kept between " + std::to_string(b.limitLower) + "–" + std::to_string(b.limitUpper) + "%" : b.full ? "" : "Not charging";
        } else {
            line = b.toEmpty > 0 ? duration(b.toEmpty) + " left" : "On battery";
            if (b.fullOnce) detail = "Next charge goes to 100%";
            else if (b.watts > 0.5) std::snprintf(buf, sizeof buf, "Using %.1f W", b.watts), detail = buf;
        }
        label(ui_, line, {x + 100, y + 4, w - 100, 20}, type::titleSmall, P.colorOnSurface, Align::Right);
        label(ui_, detail, {x + 100, y + 26, w - 100, 18}, type::bodySmall, P.colorOnSurfaceVariant, Align::Right);
        fill(ui_, {x, y + 50, w, 6}, 3, P.surfaceContainerHighest);
        fill(ui_, {x, y + 50, w * clamp01(float(b.percent) / 100.f), 6}, 3, b.charging ? P.chargingColor : batteryLow(b) ? P.errorColor : P.primary);
        y += 74;
    }
    if (!b.profile.empty()) {
        section("POWER MODE", x, y);
        std::vector<Segment> segs = {{"power-saver", "Saver", "eco", ""}, {"balanced", "Balanced", "balance", ""}, {"performance", "Performance", "rocket_launch", ""}};
        segmented(ui_, "pm", x, y, segs, b.profile, false, space3);
        y += 36 + 14;
    }
    if (b.limitAvailable) {
        const bool limited = !b.fullOnce;
        switchRow("fullonce", "battery_charging_full", "Charge limit " + std::to_string(b.limitLower) + "–" + std::to_string(b.limitUpper) + "%",
                  limited ? "Kept in the band to spare the battery" : "Charging to 100% once", limited, x, w, y);
        y += 10;
    }
    if (cfg_.canStayAwake) {
        section("STAY AWAKE", x, y);
        if (!cfg_.stayAwakeUntil.empty())
            text(ui_, "Until " + cfg_.stayAwakeUntil, x + w, y - 10, type::labelSmall.bold(400), P.colorOnSurfaceVariant, Align::Right);
        segmented(ui_, "awake", x, y, {{"0", "Off", "", ""}, {"30", "30 min", "", ""}, {"60", "1 h", "", ""}, {"240", "4 h", "", ""}},
                  std::to_string(cfg_.stayAwakeMin), false, space3);
        y += 36 + 4;
    }
}

void ControlPopout::drawTailscale(float x, float w, float &y) {
    const Palette &P = ui_.pal();
    const svc::Tailscale &t = cfg_.status.tailscale;
    const bool running = t.state == "Running";
    std::string sub;
    if (running) {
        sub = !t.tailnet.empty() ? t.tailnet : !t.self.empty() ? t.self : "Connected";
        if (!t.peers.empty()) sub += " · " + std::to_string(t.peersOnline) + " of " + std::to_string(t.peers.size()) + " online";
    } else if (t.state == "NeedsLogin") {
        sub = "Signed out: sign in from Settings";
    } else if (t.state == "Starting") {
        sub = "Starting…";
    } else {
        sub = "Off";
    }
    switchRow("ts:radio", "tailscale", "Tailscale", sub, tsOn(t), x, w, y);
    if (!running) return;

    const bool hasSelf = !t.self.empty() || !t.selfIp.empty();
    if (!hasSelf && t.peers.empty()) {
        y += 6;
        text(ui_, "No machines on this tailnet", x + w / 2, y + 30, type::bodyMedium, P.colorOnSurfaceVariant, Align::Center);
        y += 60;
        return;
    }

    y += 4;
    fill(ui_, {x, y, w, 1}, 0, fade(P.outlineVariant, 0.7f));
    y += space3;
    text(ui_, "CLIENTS", x, y + 12, kSection, P.colorOnSurfaceVariant);
    if (!t.peers.empty())
        text(ui_, std::to_string(t.peersOnline) + " online", x + w, y + 12, type::labelSmall.bold(400), P.colorOnSurfaceVariant, Align::Right);
    y += 22;

    auto clientRow = [&](const std::string &key, const char *icon, const std::string &name, const std::string &ip,
                         const std::string &meta, bool online) {
        const bool copied = !ip.empty() && copiedIp_ == ip;
        ListRowSpec r;
        r.icon = icon;
        r.text = name;
        r.supportingText = ip.empty() ? meta : (meta.empty() ? ip : ip + " · " + meta);
        r.trailingText = copied ? "Copied" : "";
        r.trailingWidth = 32;
        r.zoomHover = true;
        r.flags = ip.empty() ? 0u : uint32_t(kClick);
        const float rh = listRowHeight(r);
        const Box slot = listRow(ui_, "ts:row:" + key, {x, y, w, rh}, r);
        IconButtonSpec cp;
        cp.icon = copied ? "check" : "content_copy";
        cp.size = 32;
        cp.iconSize = 18;
        cp.variant = Variant::Standard;
        cp.swapIcon = true;
        cp.zoomHover = true;
        cp.enabled = !ip.empty();
        cp.tip = copied ? "Copied" : "Copy IP";
        if (copied) cp.iconColor = P.primary;
        else if (!online) cp.iconColor = fade(P.colorOnSurfaceVariant, 0.7f);
        iconButton(ui_, "ts:copy:" + key, slot.x, slot.cy() - 16, cp);
        y += rh + 2;
    };

    if (hasSelf) clientRow("self", osGlyph(t.selfOs), t.self.empty() ? "This device" : t.self, t.selfIp, "This device", true);
    for (size_t i = 0; i < t.peers.size(); ++i) {
        const svc::TailscalePeer &p = t.peers[i];
        std::string meta = p.online ? "Online" : "Offline";
        if (p.exitNode) meta += " · Exit node";
        clientRow(std::to_string(i), osGlyph(p.os), p.name.empty() ? p.ip : p.name, p.ip, meta, p.online);
    }
}

// A glyph that swaps as the kit's IconButton does (swapIcon): the old one shrinks
// away and fades, then the new one grows in, on the firm standard curve.
void ControlPopout::swapGlyph(const std::string &id, const std::string &name, float cx, float cy, float size, Rgba color, float fillAxis) {
    Ui::Memo &m = ui_.memo(id + "#swap");
    if (!m.init) {
        m.init = true;
        m.s[0] = name;
        m.f[0] = 1;
        ui_.snap(id + "#swapk", 1);
    }
    if (name != m.s[0]) {
        m.s[1] = m.s[0];
        m.s[0] = name;
        m.f[0] = m.f[0] > 0.5f ? 0.f : 1.f;
    }
    const float v = ui_.ease(id + "#swapk", m.f[0], "standard", true);
    const float p = clamp01(m.f[0] > 0.5f ? v : 1 - v);  // 0 to 1 over the swap
    if (p < 0.5f && !m.s[1].empty()) {
        const float q = p * 2;
        glyph(ui_, m.s[1], cx, cy, size, fade(color, 1 - q), fillAxis, 400, 0, 1 - 0.4f * q);
    } else {
        const float q = m.s[1].empty() ? 1.f : clamp01(p * 2 - 1);
        glyph(ui_, m.s[0], cx, cy, size, fade(color, q), fillAxis, 400, 0, 0.6f + 0.4f * q);
    }
}

// One tab's pane, from its top at y (the scope's coordinates).
float ControlPopout::drawPane(const std::string &key, float y) {
    const float y0 = y, x = kPad, w = kW - 2 * kPad;
    if (key == "overview") drawOverview(x, w, y);
    else if (key == "audio") drawAudio(x, w, y);
    else if (key == "wifi") drawWifi(x, w, y);
    else if (key == "bluetooth") drawBluetooth(x, w, y);
    else if (key == "battery") drawBattery(x, w, y);
    else if (key == "tailscale") drawTailscale(x, w, y);
    else if (key == "display") drawDisplay(x, w, y);
    return y - y0;
}

void ControlPopout::draw(float sheetH) {
    const Palette &P = ui_.pal();
    // The sheet at its target height, nothing under it: the compositor fills
    // the box with the card's colour and cuts this to the box as it grows.
    SkCanvas *c = ui_.canvas();
    {
        const std::vector<Tab> ts = tabs();
        const Tab *cur = nullptr;
        for (const Tab &t : ts)
            if (t.key == tab_) cur = &t;
        if (!cur) cur = &ts[0], tab_ = cur->key;
        // Each tab's presence: the current one fades in, the one before it out, the rest
        // stay away (a quick run of switches leaves only the last two drawn).
        std::map<std::string, float> shown;
        for (const Tab &t : ts) {
            const std::string key = "pane:" + t.key;
            if (t.key != tab_ && t.key != prevTab_) ui_.snap(key, 0);
            shown[t.key] = ui_.ease(key, t.key == tab_ ? 1.f : 0.f, "fade");
        }
        {
        Ui::Group head(ui_, "head", Role::ToolBar, "Control menu");
        // The header: the tab's name (crossfading with the last), its Settings page (a
        // status tab's: the button fades in and out), close.
        for (const Tab &t : ts)
            if (shown[t.key] > 0.002f)
                text(ui_, t.name, kPad + space1, midBaseline(ui_, type::titleMedium, 0, kHeaderH), type::titleMedium, fade(P.colorOnSurface, shown[t.key]));
        IconButtonSpec close;
        close.icon = "close", close.size = 32, close.radius = ui_.shapeRadius(32);
        iconButton(ui_, "close", kW - space2 - 32, (kHeaderH - 32) / 2, close);
        const float setO = ui_.ease("settings#shown", cur->page.empty() ? 0.f : 1.f, "fade");
        if (setO > 0.002f) {
            const float sx = kW - space2 - 32 - space1 - 32, sy = (kHeaderH - 32) / 2;
            const SkRect sr = SkRect::MakeXYWH(sx - 4, sy - 4, 40, 40);
            if (setO < 0.999f) c->saveLayerAlphaf(&sr, setO);
            IconButtonSpec set;
            set.size = 32, set.radius = ui_.shapeRadius(32), set.tip = "Open in Settings";
            set.enabled = !cur->page.empty();
            set.flags = kClick | kHold;
            iconButton(ui_, "settings", sx, sy, set);
            drawStateGlyph(ui_, "settings", {sx + 5, sy + 5, 22, 22}, {StateGlyph::Settings, 0, "", false, 0}, P.windowCard, 1, &P.colorOnSurfaceVariant);
            if (setO < 0.999f) c->restore();
        }
        // The shortcuts, on a bar that has no button for them.
        if (cfg_.shortcuts) {
            IconButtonSpec q;
            q.icon = "apps", q.size = 32, q.radius = ui_.shapeRadius(32), q.tip = "Shortcuts";
            iconButton(ui_, "run:shortcuts", kW - space2 - 32 - (space1 + 32) * 2, (kHeaderH - 32) / 2, q);
        }
        }
        // The tab rail, the full width shared out: the checked tab's container fills out from its centre.
        const float n = float(ts.size()), cw = (kW - 2 * kPad - kTabGap * (n - 1)) / n;
        float tx = kPad;
        Ui::Group rail(ui_, "rail", Role::TabList, "Tabs");
        for (const Tab &t : ts) {
            IconButtonSpec b;
            b.size = kTabsH, b.w = cw, b.h = kTabsH, b.variant = Variant::Tonal, b.checkable = true, b.checked = t.key == tab_;
            b.radius = radiusMd, b.centerFill = true, b.zoomHover = true, b.tip = t.name;
            iconButton(ui_, "tab/" + t.key, tx, kHeaderH, b);
            if (ui_.access()) ui_.describe("tab/" + t.key, {tx, kHeaderH, cw, kTabsH}, {.role = Role::Tab, .name = t.name, .states = kAccSelectable | accIf(b.checked, kAccSelected)});
            const float on = ui_.ease("tab:" + t.key + "#on", b.checked ? 1.f : 0.f, "fade");
            tabGlyph("tab:" + t.key, t, tx + cw / 2, kHeaderH + kTabsH / 2, 22, mix(P.colorOnSurfaceVariant, P.colorOnSecondaryContainer, on),
                     mix(P.surfaceContainerHighest, P.secondaryContainer, on), on);
            tx += cw + kTabGap;
        }
        // The panes, scrolling once the sheet is as tall as it may be. A tab switch slides
        // the new pane in from the side of its tab (the rail's order) as it fades in, and
        // the last one out the other way; the outgoing one takes no pointer (an empty clip).
        const Box view{0, kBodyTop, kW, std::max(0.f, sheetH - kBodyTop - kPad)};
        scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, contentH_ - view.h));
        ui_.hit("pane", view, 0, kWheel);
        {
            Ui::Scope clip(ui_, view);
            const float outO = prevTab_.empty() || prevTab_ == tab_ ? 0.f : shown[prevTab_];
            if (outO > 0.002f) {
                c->save();
                const SkRect vr = view.sk();
                c->saveLayerAlphaf(&vr, outO);
                c->translate(-tabDir_ * kSlide * (1 - outO), -prevScroll_);
                Ui::Scope inert(ui_, Box{0, 0, 0, 0}, 0, 0, false);
                Ui::Quiet gone(ui_);
                drawPane(prevTab_, view.y);
                c->restore();
                c->restore();
            }
            const float inO = shown[tab_];
            const bool layered = inO < 0.999f;
            if (layered) {
                const SkRect vr = view.sk();
                c->saveLayerAlphaf(&vr, inO);
            }
            {
                Ui::Scope scope(ui_, view, tabDir_ * kSlide * (1 - inO), -scroll_);
                Ui::Group pane(ui_, "pane", Role::Panel);
                contentH_ = drawPane(tab_, view.y);
            }
            if (layered) c->restore();
        }
        // The scroll bar fades in once the pane overflows (not while the height is on its
        // way to the content's: it would flash).
        const bool overflow = contentH_ > view.h + 1 && boxH_ >= int32_t(std::floor(maxHeight()));
        const float barO = ui_.ease("scrollbar", overflow ? 1.f : 0.f, "fade");
        if (barO > 0.002f && contentH_ > view.h) {
            const float bh = std::max(24.f, view.h * view.h / contentH_), by = view.y + (view.h - bh) * (scroll_ / (contentH_ - view.h));
            fill(ui_, {kW - 6, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f * barO));
        }
    }
}

void ControlPopout::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const uint64_t now = host_.timeMs();
    // The canvas is the sheet's tallest; the content is laid out at the box's target height.
    const float s = float(t.width) / kW, texH = float(t.height) / s;
    const float sheetH = open_ && h1_ > 0 ? std::min(h1_, texH) : texH;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    c->translate(0, yOff());  // over the bottom bar: at the canvas's bottom, where the box stands
    keys_.before();
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, kW, texH);
    draw(sheetH);
    ui_.end();
    c->restore();
    painting.done();
    keys_.after();
    // The height the content asks for (a new tab, a list that grew): the tick follows it.
    if (open_) retarget(kBodyTop + contentH_ + kPad, now);
    // On its way (a wash, a swipe, a drag): the next frame again. The grow is the core's.
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
