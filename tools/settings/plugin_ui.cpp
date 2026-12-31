#include "plugin_ui.hpp"

#include "ext/swr_dl.hpp"
#include "services/ui_service.hpp"
#include "ui/kit/controls.hpp"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace settings {
namespace plugins = stillwater::plugins;
namespace draw = stillwater::plugins::draw;
namespace kit = stillwater::ui::kit;
using draw::S;
using draw::str;

namespace {

constexpr uint32_t kDeadlineMs = 250;     // one call; loading it has its own (the runtime's)
constexpr size_t kMaxTimers = 16;
constexpr float kMaxHeight = 6000.f;
constexpr uint64_t kStoreLookMs = 1000;   // settings changed elsewhere

PluginUi &U(void *ctx) { return *static_cast<PluginUi *>(static_cast<draw::Owner *>(ctx)); }

swr_value toSwr(const plugins::Value &v) {
    swr_value s{};
    s.kind = uint32_t(v.kind);
    s.boolean = v.b ? 1 : 0;
    s.integer = v.i;
    s.number = v.n;
    s.text = S(v.s);
    return s;
}

std::string taken(swr_buf &b) {
    std::string s = b.ptr ? std::string(b.ptr, b.len) : std::string();
    swr_buf_free(&b);
    return s;
}

}  // namespace

struct PluginUi::Acting {
    PluginUi &u;
    explicit Acting(PluginUi &p) : u(p) { u.acting_ = true; }
    ~Acting() { u.acting_ = false; }
};

PluginUi::PluginUi(plugins::Package pkg, const std::string &page, Hooks hooks)
    : pkg_(std::move(pkg)), confined_(plugins::confined(pkg_)), hooks_(std::move(hooks)) {
    surface_.kind = draw::Surface::Page;
    surface_.owner = this;
    surface_.widget = page;
    surface_.serial = draw::nextSurfaceSerial();
    surface_.wake = [this] { hooks_.wake(); };
    store_ = std::make_unique<plugins::SettingsStore>(pkg_.manifest, plugins::settingsPath(pkg_.manifest.id));
    store_->load();
    callbacks();
    load(page);
}

PluginUi::~PluginUi() {
    if (p) {
        if (surface_.obj && alive()) swr_obj_drop(p, surface_.obj);
        swr_plugin_free(p);
    }
    p = nullptr;
}

void PluginUi::load(const std::string &page) {
    const plugins::Manifest &m = pkg_.manifest;
    if (!stillwater::ext::runtimeLoaded()) return fail("the plugin runtime isn't installed");
    const std::string wasm = pkg_.dir + "/" + m.settingsPart, data = plugins::dataDir(m.id), assets = pkg_.dir + "/assets";
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.id = S(m.id);
    cfg.world = SWR_WORLD_SETTINGS_UI;
    cfg.wasm_path = S(wasm);
    cfg.data_dir = S(data);
    cfg.assets_dir = S(assets);
    cfg.permissions = 0;  // its world has nothing that needs one but notifications, which Settings doesn't give
    cfg.memory_mib = m.memoryMiB;
    cfg.deadline_ms = m.callMs ? std::min(m.callMs, 1000u) : kDeadlineMs;
    swr_set_compiled_dir(S("/var/cache/stillwater-wasm"));  // made ahead by the compile service
    swr_buf err{};
    p = swr_plugin_load(&cfg, &host_, static_cast<draw::Owner *>(this), &err);
    if (!p) return fail(taken(err));
    packageDir = pkg_.dir;
    if (swr_plugin_init(p, nullptr, &err) != SWR_OK) return fail(taken(err));
    const swr_status st = call("page-new", [&] { return swr_page_new(p, S(page), reinterpret_cast<swr_cookie>(&surface_), &surface_.obj); });
    if (error_.empty() && (st != SWR_OK || !surface_.obj)) fail("it has no page '" + page + "'");
}

void PluginUi::fail(const std::string &why) {
    if (!error_.empty()) return;
    error_ = why.empty() ? "it stopped" : why.substr(0, why.find('\n'));
    timers_.clear();
    surface_.focusedField.clear();
    std::fprintf(stderr, "settings: %s: its settings page: %s\n", pkg_.manifest.id.c_str(), why.c_str());
    hooks_.wake();
}

void PluginUi::callbacks() {
    host_.struct_size = sizeof host_;
    draw::fillCallbacks(host_);
    host_.log = [](void *ctx, uint32_t level, swr_str msg) { U(ctx).log(int(level), str(msg)); };
    host_.open_url = [](void *ctx, swr_str url, swr_out *err) -> int32_t {
        PluginUi &u = U(ctx);
        std::string why;
        if (u.confined_) why = "a confined plugin cannot open URLs";  // a URL is a message out (its query, its host)
        else if (!u.acting_) why = "only in answer to a click or a key";
        else if (!u.hooks_.openUrl(str(url))) why = "it could not be opened";
        if (why.empty()) return 0;
        swr_out_str(err, S(why));
        return 1;
    };
    host_.timer_start = [](void *ctx, uint32_t ms, int32_t repeat) -> uint32_t {
        PluginUi &u = U(ctx);
        if (u.timers_.size() >= kMaxTimers) return 0;
        ms = std::max(ms, repeat ? 16u : 1u);
        u.timers_.push_back({u.nextTimer_, ms, repeat != 0, u.nowMs() + ms});
        return u.nextTimer_++;
    };
    host_.timer_cancel = [](void *ctx, uint32_t id) { std::erase_if(U(ctx).timers_, [id](const Timer &t) { return t.id == id; }); };
    host_.settings_get = [](void *ctx, swr_str key, swr_out *out) -> int32_t {
        const auto v = U(ctx).store_->get(str(key));
        if (!v) return 0;
        const swr_value s = toSwr(*v);
        swr_out_value(out, &s);
        return 1;
    };
    host_.settings_set = [](void *ctx, swr_str key, const swr_value *v, swr_out *err) -> int32_t {
        PluginUi &u = U(ctx);
        std::string why = "no value";
        if (u.hooks_.readOnly) why = "Settings is read-only";
        else if (v) {
            plugins::Value pv;
            pv.kind = plugins::Value::Kind(v->kind);
            pv.b = v->boolean != 0;
            pv.i = v->integer;
            pv.n = v->number;
            pv.s = str(v->text);
            why = u.store_->set(str(key), pv);
        }
        if (why.empty()) return 0;
        swr_out_str(err, S(why));
        return 1;
    };
    host_.bar_settings = [](void *ctx, uint32_t op, uint32_t value, swr_out *out) -> int32_t { return U(ctx).barSettings(op, value, out); };
}

int32_t PluginUi::barSettings(uint32_t op, uint32_t value, swr_out *out) {
    BarNow b;
    std::string why;
    if (!hooks_.bar(b)) why = "no bar of this package is in use";
    else if (op == SWR_BAR_SETTINGS_GET) {
        std::string s = b.style;
        for (int n : {b.thickness, b.min, b.max, int(b.canFloat), int(b.floats), int(b.canShrink), int(b.shrinks)}) s += " " + std::to_string(n);
        swr_out_str(out, S(s));
        return 0;
    } else if (hooks_.readOnly) why = "Settings is read-only";
    else if (!acting_) why = "only in answer to a click, a drag or a key";
    else if (op == SWR_BAR_SETTINGS_THICKNESS) hooks_.barSet(op, int(std::clamp(value, uint32_t(b.min), uint32_t(b.max))));
    else if (op == SWR_BAR_SETTINGS_FLOATS && b.canFloat) hooks_.barSet(op, value != 0);
    else if (op == SWR_BAR_SETTINGS_SHRINKS && b.canShrink) hooks_.barSet(op, value != 0);
    else why = "this bar can't";
    if (why.empty()) return 0;
    swr_out_str(out, S(why));
    return -1;
}

// ---- drawing --------------------------------------------------------------------------------

float PluginUi::height(kit::Ui &ui, float w) {
    ui_ = &ui;
    float h = 0;
    call("page-height", [&] { return swr_page_height(p, surface_.obj, w, &h); });
    return std::isfinite(h) ? std::clamp(std::ceil(h), 0.f, kMaxHeight) : 0.f;
}

void PluginUi::paint(kit::Ui &ui, const kit::Box &b) {
    ui_ = &ui;
    painted_ = true;
    at_ = b.moved(ui.origin().fX, ui.origin().fY);
    if (!error_.empty()) return;
    if (!draw::paintSurface(surface_, ui, b) && error_.empty()) fail("it could not be drawn");
}

bool PluginUi::paintedSince() { return std::exchange(painted_, false); }

float PluginUi::scale() const { return ui_ && ui_->canvas() ? ui_->canvas()->getLocalToDeviceAs3x3().getScaleX() : 1.f; }
const stillwater::ui::Theme &PluginUi::theme() const { return ui_ ? ui_->theme() : noTheme_; }
stillwater::ui::Gpu *PluginUi::gpu() const { return ui_ ? &ui_->gpu() : nullptr; }
uint64_t PluginUi::nowMs() const { return stillwater::svc::monoMs(); }
draw::Surface *PluginUi::surface(uint64_t cookie) const { return cookie == reinterpret_cast<uint64_t>(&surface_) ? &surface_ : nullptr; }

swr_status PluginUi::call(const char *what, const std::function<swr_status()> &f) {
    if (!p || inCall_ || !error_.empty()) return SWR_DEAD;
    inCall_ = true;
    const swr_status st = f();
    inCall_ = false;
    if (!alive()) fail(std::string("it stopped, or took too long (") + what + ")");
    return st;
}

void PluginUi::log(int severity, const std::string &line) {
    static const char *const names[] = {"debug", "info", "warning", "error"};
    std::fprintf(stderr, "settings: %s: %s: %s\n", pkg_.manifest.id.c_str(), names[std::clamp(severity, 0, 3)], line.substr(0, 2000).c_str());
}

void PluginUi::frameWanted(draw::Surface &s) {
    s.wantsFrame = true;
    hooks_.wake();
}
void PluginUi::copyText(const std::string &text) { hooks_.copy(text); }

// ---- input ----------------------------------------------------------------------------------

bool PluginUi::event(const kit::Event &e) {
    if (e.id.rfind(surface_.prefix(), 0) != 0) return false;
    const Acting a(*this);
    draw::surfaceEvent(surface_, e);
    hooks_.wake();
    return true;
}

void PluginUi::stopTyping() {
    if (!typing()) return;
    surface_.focusedField.clear();
    surface_.preedit.clear();
    hooks_.wake();
}

bool PluginUi::key(uint32_t sym, uint32_t mods, const std::string &text) {
    const Acting a(*this);
    const bool taken = draw::surfaceKey(surface_, sym, mods, text);
    hooks_.wake();
    return taken;
}

void PluginUi::ime(const std::string &text, const std::string &preedit, uint32_t before, uint32_t after) {
    if (!typing()) return;
    const Acting a(*this);
    if (!text.empty() || before || after) draw::imeCommit(surface_, text, before, after);
    draw::imePreedit(surface_, preedit, -1);
    hooks_.wake();
}

bool PluginUi::scroll(float x, float y, float dy) {
    if (!error_.empty() || !at_.contains(x, y)) return false;
    const Acting a(*this);
    return draw::surfaceScroll(surface_, x - at_.x, y - at_.y, dy);
}

bool PluginUi::textState(draw::TextState &out) const {
    if (!draw::textState(surface_, out)) return false;
    out.caret = out.caret.moved(at_.x, at_.y);
    return true;
}

void PluginUi::tick(uint64_t now) {
    if (!error_.empty()) return;
    std::vector<uint32_t> due;
    for (auto it = timers_.begin(); it != timers_.end();) {
        if (it->due > now) { ++it; continue; }
        due.push_back(it->id);
        if (it->repeat) it->due = now + it->ms, ++it;
        else it = timers_.erase(it);
    }
    for (uint32_t id : due) call("timer", [&] { return swr_plugin_timer(p, id); });
    if (now >= nextStoreLook_) {
        nextStoreLook_ = now + kStoreLookMs;
        for (const std::string &key : store_->load()) {
            const auto v = store_->get(key);
            if (!v) continue;
            const swr_value s = toSwr(*v);
            call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &s); });
            hooks_.wake();
        }
    }
    if (typing()) hooks_.wake();  // the caret
}

uint64_t PluginUi::nextMs() const {
    if (!error_.empty()) return UINT64_MAX;
    uint64_t at = nextStoreLook_;
    for (const Timer &t : timers_) at = std::min(at, t.due);
    if (typing()) at = std::min(at, nowMs() + 500);
    return at;
}

}  // namespace settings
