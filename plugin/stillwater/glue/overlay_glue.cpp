// The critical overlay (shell_ui/prompts/critical_overlay.hpp): the one place for overlay cards, shared by
// the polkit prompt (ui/polkit_glue.cpp) and any process on myshell-wm.sock (myshell-overlay,
// tools/overlay, is the command line's way in):
//
//   OVERLAY_SHOW <name> <json>   show (or update, same name on the same connection) a card
//   OVERLAY_CLOSE <name>         take it down
//
// <json>, every field optional (title or body or items needed):
//   {"backdrop": "transparent" | "translucent" | "opaque",   (translucent; modal cards only)
//    "alpha": 0.6,                                            (translucent's dim)
//    "priority": 50,                                          (0..90; polkit is 100)
//    "modal": true,                     false: no backdrop, the desktop stays usable around it
//    "quiet": false,                    non-modal only: start hidden, in the bar's icon
//    "icon": "warning", "title": "...", "body": "...",
//    "buttons": [{"id": "ok", "label": "OK"}, ...],           (up to 4; the last is the filled one)
//    "destructive": false,
//    "items": [{"id": "a", "text": "...", "subtitle": "...", "icon": "..."}, ...],  (up to 200)
//    "multi": false, "selected": ["a", ...],                   (checkboxes; picked at the start)
//    "input": {"placeholder": "...", "text": "...", "password": false},
//    "timeout": 30}                                           (seconds, 1..3600; input restarts it)
//
// Back to the connection that asked:
//   OVERLAY_SHOWN <name>
//   OVERLAY_ERROR <name> <reason>
//   EVENT:OVERLAY_RESULT <name> <json>  {"action":..., "selected":[...], "text":...}: before the
//                                        CLOSED of a card with items or a field
//   EVENT:OVERLAY_CLOSED <name> <how>   how: a button's id, "select" (a row picked in a list
//                                        without buttons, or Enter there), "close" (the close
//                                        button or Escape), "timeout", "client" (OVERLAY_CLOSE),
//                                        "reload" (the plugin reloaded: show it again)
// A button or the close button takes the card down; to go on to another step, show again.
// Every client card says which program asked for it, and has the close button (the emergency exit):
// no process is trusted to hold the screen. A connection that closes takes its cards with it. Hiding a card (non-modal) is
// not an answer: the client hears nothing until it is answered.
#include "interface.hpp"

#if defined(MYSHELL_HAVE_SKIA)

#include "shell_ui/prompts/critical_overlay.hpp"
#include "ui/kit/controls.hpp"
#include "ui/skia_gpu.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <csignal>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

std::string exeOfPid(uint32_t pid, bool *verified = nullptr);  // cast_pick_glue.cpp

namespace {
bool validName(const std::string &n) {
    if (n.empty() || n.size() > 64) return false;
    return std::all_of(n.begin(), n.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_' || c == '.'; });
}
bool reservedAction(const std::string &id) {
    return id == "close" || id == "client" || id == "reload" || id == "timeout" || id == "select" || id == "hide" || id == "paste";
}
std::string clip(std::string s, size_t n) {
    if (s.size() > n) s.resize(n);
    return s;
}
constexpr size_t kMaxItems = 200;
}  // namespace

void Interface::overlayStart() {
    if (!gpu_ || overlay_) return;
    overlay_ = new ui::CriticalOverlay(host, *gpu_);
    // Cards hidden or shown again: the bar's `overlay` icon follows.
    overlay_->setChanged([this] { skiaBarSync(); });
    // The hung-app prompt is the overlay's now (ui/hung_glue.cpp): the shell's stays shut.
    broadcast("EVENT:SHELL_FLAG skia_hung 1");
    broadcast("EVENT:SHELL_FLAG skia_session 1");  // the power menu too (ui/session_glue.cpp)
}

void Interface::overlayStop() {
    // Nothing of the plugin's memory survives a reload: the clients show again.
    if (overlay_) overlay_->setChanged(nullptr);  // no bar resync while it goes
    sessionStop();
    hungCardsStop();
    if (overlay_) broadcast("EVENT:SHELL_FLAG skia_hung 0"), broadcast("EVENT:SHELL_FLAG skia_session 0");
    for (auto &[key, o] : clientOverlays_) {
        if (o.timer) host.timerCancel(o.timer);
        if (overlay_) overlay_->close(o.id);
        if (clients_.count(key.first)) reply(key.first, "EVENT:OVERLAY_CLOSED " + key.second + " reload");
    }
    clientOverlays_.clear();
    delete overlay_;
    overlay_ = nullptr;
}

void Interface::overlaySync(const ui::Theme &theme, double scale) {
    if (!overlay_) return;
    ui::OverlayConfig c;
    c.theme = theme.plain();
    c.screenWidth = world.output.rect.w, c.screenHeight = world.output.rect.h;
    c.scale = scale;
    c.z = heights_.zFor(3.f) + 0.2f;  // over the banners: it covers everything
    // A non-modal column starts under the top bar; with the sidebar, at the top.
    c.topInset = topBarLayout() || styleStripPx() ? 56.f : 16.f;
    // Hiding needs a way back: the full Skia bar, where the `overlay` status icon shows.
    c.canHide = skiaBar_ && uiService_;
    overlay_->update(c);
}

// The bar's `overlay` status icon: how many cards wait hidden, and whether one is destructive.
size_t Interface::overlayHidden(bool *urgent) const {
    if (urgent) *urgent = false;
    if (!overlay_) return 0;
    if (urgent)
        for (const auto &[key, o] : clientOverlays_)
            if (o.content && overlay_->isHidden(o.id) && o.content->spec().destructive) *urgent = true;
    return overlay_->hiddenCount();
}

void Interface::overlayReveal() {
    if (overlay_) overlay_->reveal();
}

bool Interface::overlayTimer(ms_handle t) {
    if (!t) return false;
    if (overlay_ && overlay_->timer(t)) return true;
    for (auto &[key, o] : clientOverlays_) {
        if (o.timer != t) continue;
        o.timer = 0;
        const auto k = key;  // the entry goes in the call
        overlayClientAction(k.first, k.second, "timeout");
        return true;
    }
    return false;
}

// Input on a timed card: its countdown starts again.
void Interface::overlayRestartTimeout(ms_handle conn, const std::string &name) {
    const auto it = clientOverlays_.find({conn, name});
    if (it == clientOverlays_.end() || it->second.timeoutMs <= 0) return;
    ClientOverlay &o = it->second;
    if (o.timer) host.timerCancel(o.timer);
    o.timer = host.timerStart(uint32_t(o.timeoutMs), false);
    if (o.content) o.content->setDeadline(host.timeMs() + uint64_t(o.timeoutMs));
}

void Interface::overlayClientAction(ms_handle conn, std::string name, std::string action) {
    if (action == "hide") {  // not an answer: the card waits in the bar
        if (overlay_) overlay_->hideNonModal();
        return;
    }
    const auto it = clientOverlays_.find({conn, name});
    if (it == clientOverlays_.end()) return;
    ClientOverlay &o = it->second;
    // The answer's contents, before the card goes.
    std::string result;
    if (o.content && o.content->hasResult() && action != "client" && action != "reload") {
        result = "{\"action\":" + json::quote(action) + ",\"selected\":[";
        const std::vector<std::string> picked = o.content->picked();
        for (size_t i = 0; i < picked.size(); ++i) result += (i ? "," : "") + json::quote(picked[i]);
        result += "]";
        if (o.content->spec().input) result += ",\"text\":" + json::quote(o.content->fieldText());
        result += "}";
    }
    if (o.timer) host.timerCancel(o.timer);
    if (o.paste) host.processSignal(o.paste, SIGTERM);
    // This may run inside the content's own callback: NoticeContent copies what it needs
    // before calling, so it may go now. `name` and `action` are copies too.
    if (overlay_) overlay_->close(o.id);
    clientOverlays_.erase(it);
    if (!clients_.count(conn)) return;
    if (!result.empty()) reply(conn, "EVENT:OVERLAY_RESULT " + name + " " + result);
    reply(conn, "EVENT:OVERLAY_CLOSED " + name + " " + action);
}

// The program behind a connection, for its card: its file's name as it was when it connected (not
// what it says of itself, nor what it became since).
std::string Interface::overlayRequester(ms_handle conn) const {
    const auto c = clients_.find(conn);
    if (c == clients_.end() || c->second.exe.empty()) return "an unknown program";
    const std::string &exe = c->second.exe;
    std::string name = exe.substr(exe.rfind('/') + 1);
    for (char &ch : name)
        if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
    return clip(name, 64);
}

// A card from JSON (a client's, or `msg plugin overlay show` with conn 0): "" or the error.
std::string Interface::overlayShowJson(ms_handle conn, const std::string &name, const std::string &text) {
    if (!overlay_) return "unavailable";
    const json::Value v = json::parse(text);
    if (!v.isObject()) return "bad-json";

    ui::Backdrop backdrop = ui::Backdrop::Translucent;
    if (const std::string b = v.str("backdrop"); !b.empty() && !ui::parseBackdrop(b, backdrop)) return "bad-backdrop";
    const float alpha = float(std::clamp(v.num("alpha", 0.6), 0.0, 1.0));
    const int priority = std::clamp(int(v.num("priority", ui::CriticalOverlay::kPriorityDefault)), 0, ui::CriticalOverlay::kPriorityClientMax);
    auto flag = [&](const char *key, bool fallback) {
        const json::Value *f = v.get(key);
        return f && f->kind == json::Value::Bool ? f->b : fallback;
    };
    const bool modal = flag("modal", true), quiet = flag("quiet", false);
    ui::NoticeSpec spec;
    spec.icon = clip(v.str("icon", "warning"), 64);
    spec.title = clip(v.str("title"), 300);
    spec.body = clip(v.str("body"), 4000);
    spec.destructive = flag("destructive", false);
    if (const json::Value *bs = v.get("buttons"); bs && bs->isArray()) {
        for (const json::Value &b : bs->a) {
            if (!b.isObject() || spec.buttons.size() >= 4) continue;
            std::string id = b.str("id"), label = clip(b.str("label", id), 60);
            if (!validName(id) || reservedAction(id)) continue;
            spec.buttons.emplace_back(std::move(id), std::move(label));
        }
    }
    if (const json::Value *is = v.get("items"); is && is->isArray()) {
        for (const json::Value &i : is->a) {
            if (!i.isObject() || spec.items.size() >= kMaxItems) continue;
            ui::NoticeItem item;
            item.id = clip(i.str("id"), 256);
            item.text = clip(i.str("text", item.id), 200);
            item.subtitle = clip(i.str("subtitle"), 200);
            item.icon = clip(i.str("icon"), 64);
            if (item.id.empty()) continue;
            spec.items.push_back(std::move(item));
        }
        spec.multi = flag("multi", false);
        if (const json::Value *sel = v.get("selected"); sel && sel->isArray())
            for (const json::Value &s : sel->a)
                if (s.kind == json::Value::String) spec.selected.push_back(s.s);
    }
    if (const json::Value *in = v.get("input"); in && in->isObject()) {
        spec.input = true;
        spec.placeholder = clip(in->str("placeholder"), 100);
        spec.text = clip(in->str("text"), 1000);
        const json::Value *pw = in->get("password");
        spec.password = pw && pw->kind == json::Value::Bool && pw->b;
    }
    if (spec.title.empty() && spec.body.empty() && spec.items.empty()) return "empty";
    if (conn) spec.requester = overlayRequester(conn);
    const int timeoutMs = int(std::clamp(v.num("timeout", 0), 0.0, 3600.0) * 1000);

    auto &o = clientOverlays_[{conn, name}];
    if (o.timer) host.timerCancel(o.timer), o.timer = 0;
    if (o.content) {  // an update: same card, new contents; a new priority restacks it
        o.content->setSpec(std::move(spec));
        overlay_->close(o.id);
    } else {
        o.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, conn, name](const std::string &action) {
            overlayClientAction(conn, name, action);
        });
        o.content->setActivity([this, conn, name] { overlayRestartTimeout(conn, name); });
        o.content->setPaste([this, conn, name] { overlayPaste(conn, name); });
    }
    o.timeoutMs = timeoutMs;
    o.content->setDeadline(0);
    if (timeoutMs > 0) {
        o.timer = host.timerStart(uint32_t(timeoutMs), false);
        o.content->setDeadline(host.timeMs() + uint64_t(timeoutMs));
    }
    o.id = overlay_->show(o.content.get(), backdrop, alpha, priority, modal, quiet);
    return "";
}

void Interface::overlayCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    std::string name;
    args >> name;
    if (!validName(name)) return reply(conn, "OVERLAY_ERROR " + (name.empty() ? std::string("-") : name) + " bad-name");
    if (cmd == "OVERLAY_CLOSE") {
        if (!clientOverlays_.count({conn, name})) return;
        return overlayClientAction(conn, name, "client");
    }
    std::string rest;
    std::getline(args, rest);
    const std::string err = overlayShowJson(conn, name, rest);
    reply(conn, err.empty() ? "OVERLAY_SHOWN " + name : "OVERLAY_ERROR " + name + " " + err);
}

// Ctrl+V in a card's field: wl-paste into a file, read when it exits (overlayProcessExit).
namespace {
std::string pastePath(ms_handle conn, const std::string &name) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell-overlay-" + std::to_string(getpid()) + "-" + std::to_string(conn) + "-" + name + "-paste";
}
}  // namespace

void Interface::overlayPaste(ms_handle conn, const std::string &name) {
    const auto it = clientOverlays_.find({conn, name});
    if (it == clientOverlays_.end() || it->second.paste) return;
    it->second.paste = pasteInto(pastePath(conn, name), "overlay-paste");
}

bool Interface::overlayProcessExit(ms_handle process, int32_t status) {
    for (auto &[key, o] : clientOverlays_) {
        if (o.paste != process) continue;
        o.paste = 0;
        const std::string path = pastePath(key.first, key.second);
        std::string text;
        if (std::ifstream f(path, std::ios::binary); f) text.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        std::remove(path.c_str());
        if (status == 0 && o.content) {
            o.content->pasted(text);
            if (overlay_) overlay_->damage(o.id);
        }
        return true;
    }
    return false;
}

void Interface::overlayClientGone(ms_handle conn) {
    for (auto it = clientOverlays_.begin(); it != clientOverlays_.end();) {
        if (it->first.first != conn) {
            ++it;
            continue;
        }
        if (it->second.timer) host.timerCancel(it->second.timer);
        if (overlay_) overlay_->close(it->second.id);
        it = clientOverlays_.erase(it);
    }
}

// `msg plugin overlay [test [transparent|translucent|opaque] | show <name> <json> | close [name] |
// hide | reveal]`: cards without a client (conn 0), for headless runs; with no argument, the stack.
std::string Interface::overlayMsg(std::string_view arg) {
    if (!overlay_) return "no critical overlay (the Skia bar is off)";
    // A card nobody asked for, or a client's taken down: test runs only, never a live session.
    if (!host.testInput() && (arg.rfind("test", 0) == 0 || arg.rfind("show ", 0) == 0 || arg.rfind("close", 0) == 0))
        return "test runs only (MYSHELL_CORE_TEST_INPUT=1)";
    if (arg.rfind("test", 0) == 0) {
        std::string mode(arg.size() > 5 ? arg.substr(5) : std::string_view{"translucent"});
        ui::Backdrop b;
        if (!ui::parseBackdrop(mode, b)) return "backdrop: transparent, translucent or opaque";
        const std::string err = overlayShowJson(0, "test",
                                                "{\"backdrop\":\"" + mode +
                                                    "\",\"icon\":\"battery_alert\",\"title\":\"Battery critically low\","
                                                    "\"body\":\"The computer will suspend in 60 seconds unless it is plugged in.\","
                                                    "\"buttons\":[{\"id\":\"later\",\"label\":\"Remind me\"},{\"id\":\"suspend\",\"label\":\"Suspend now\"}],"
                                                    "\"destructive\":true}");
        return err.empty() ? "test overlay up (" + mode + ")" : "error: " + err;
    }
    if (arg.rfind("show ", 0) == 0) {
        const std::string rest(arg.substr(5));
        const size_t sp = rest.find(' ');
        const std::string name = rest.substr(0, sp), body = sp == std::string::npos ? "" : rest.substr(sp + 1);
        if (!validName(name)) return "error: bad-name";
        const std::string err = overlayShowJson(0, name, body);
        return err.empty() ? "shown " + name : "error: " + err;
    }
    if (arg == "close" || arg.rfind("close ", 0) == 0) {
        const std::string name = arg.size() > 6 ? std::string(arg.substr(6)) : "test";
        overlayClientAction(0, name, "client");
        return "closed " + name;
    }
    if (arg == "hide") return overlay_->hideNonModal(), "hid the non-modal cards (" + std::to_string(overlay_->hiddenCount()) + " hidden)";
    if (arg == "reveal") return overlay_->reveal(), "revealed";
    std::string o = overlay_->describe() + "\n" + std::to_string(clientOverlays_.size()) + " from clients";
    for (const auto &[key, c] : clientOverlays_)
        if (key.first) o += "\n" + key.second + ": asked for by " + overlayRequester(key.first);
    return o;
}

bool Interface::overlayHasKeys() const { return overlay_ && overlay_->focused() != 0; }
// A remote desktop session's input (overlayRemoteHeld) stops here: no card takes an answer from it.
bool Interface::overlayPointer(double x, double y) { return overlay_ && overlay_->pointer(x, y); }
bool Interface::overlayButton(uint32_t button, bool pressed) {
    return overlayRemoteHeld(false) || (overlay_ && overlay_->button(button, pressed));
}
bool Interface::overlayAxis(double dy, int32_t v120y, uint32_t source) {
    return overlayRemoteHeld(false) || (overlay_ && overlay_->axis(dy, v120y, source));
}
bool Interface::overlayKey(uint32_t sym, uint32_t mods) {
    if (!overlay_) return false;
    if (overlayRemoteHeld(true)) return true;
    // What the key types with the layout and modifiers applied (Shift+8: '*'), for the fields.
    struct KeyChar {
        explicit KeyChar(uint32_t c) { ui::kit::setKeyChar(c); }
        ~KeyChar() { ui::kit::setKeyChar(0); }
    } keyChar(host.keyChar());
    return overlay_->key(sym, mods);
}
bool Interface::overlayPaint(ms_handle node, const ms_canvas_target &t) {
    if (overlay_ && overlay_->owns(node)) return overlay_->paint(node, t), true;
    return false;
}

}  // namespace stillwater::iface

#else

namespace stillwater::iface {
void Interface::overlayStart() {}
void Interface::overlayStop() {}
void Interface::overlaySync(const ui::Theme &, double) {}
std::string Interface::overlayMsg(std::string_view) { return "no Skia in this build"; }
void Interface::overlayCommand(ms_handle conn, const std::string &, std::istringstream &args) {
    std::string name;
    args >> name;
    reply(conn, "OVERLAY_ERROR " + name + " unavailable");
}
void Interface::overlayClientGone(ms_handle) {}
void Interface::overlayClientAction(ms_handle, std::string, std::string) {}
bool Interface::overlayPointer(double, double) { return false; }
bool Interface::overlayButton(uint32_t, bool) { return false; }
bool Interface::overlayAxis(double, int32_t, uint32_t) { return false; }
bool Interface::overlayKey(uint32_t, uint32_t) { return false; }
bool Interface::overlayPaint(ms_handle, const ms_canvas_target &) { return false; }
bool Interface::overlayTimer(ms_handle) { return false; }
bool Interface::overlayProcessExit(ms_handle, int32_t) { return false; }
size_t Interface::overlayHidden(bool *urgent) const {
    if (urgent) *urgent = false;
    return 0;
}
void Interface::overlayReveal() {}
bool Interface::overlayHasKeys() const { return false; }
}  // namespace stillwater::iface

#endif
