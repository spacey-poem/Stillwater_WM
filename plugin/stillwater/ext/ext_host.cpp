// The plugin host (ext_host.hpp): loading, the swr_host callbacks that aren't drawing, wm-events,
// rules, commands and `msg plugin pkg`. Drawing is ext_draw.cpp.
//
// One rule runs through all of it: a plugin is never called while one of its calls is still
// running (wasmtime's store is in use). Callbacks that would call back in (refresh-face) queue the
// work for a zero-delay timer, and call() refuses a nested call.
#include "ext/ext_internal.hpp"
#include "ext/ext_bar.hpp"
#include "ext/ext_popout.hpp"
#include "ext/swr_dl.hpp"
#include "plugins/image.hpp"

#include "stillwater/desktop_widget.hpp"
#include "util/i18n.hpp"
#include "util/shortcuts.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <fstream>
#include <filesystem>
#include <chrono>
#include <cctype>
#include <cstring>
#include <fnmatch.h>
#include <sstream>
#include <sys/stat.h>

namespace stillwater::ext {

namespace {
constexpr size_t kLogTail = 64;
constexpr size_t kMaxRules = 64;
constexpr uint32_t kMinTimerMs = 10;
int64_t stampOf(const std::string &path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : 0;
}
// The person's package images as they are now (plugins/image.hpp): each folder, and each image's
// name, size and time; and each package folder's manifest time. A few readdirs a second.
std::string imagesStamp() {
    std::string out;
    for (const std::string &folder : plugins::image::folders()) {
        out += folder + ':' + std::to_string(stampOf(folder)) + ';';
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(folder, ec)) {
            const std::string p = e.path().string();
            if (plugins::image::kindOf(p) == plugins::image::Kind::None) continue;
            struct stat st {};
            if (::stat(p.c_str(), &st) == 0) out += p + '/' + std::to_string(st.st_size) + '/' + std::to_string(stampOf(p)) + ';';
        }
    }
    // The package folders too (the person's, the system's, the preinstalled): one appearing or going
    // can change which copy of an id runs (a developer's folder over a preinstalled one, an install).
    for (const std::string &root : plugins::packageRoots()) {
        out += root + ':' + std::to_string(stampOf(root)) + ';';
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(root, ec))
            out += e.path().filename().string() + '/' + std::to_string(stampOf(e.path().string() + "/manifest.json")) + ';';
    }
    return out;
}
}  // namespace

struct Host::Impl {
    Env &env;
    std::vector<std::unique_ptr<Instance>> plugins;
    std::map<ms_handle, Timer> timers;
    std::map<std::string, std::string> stashes;  // id -> bytes, until the plugin loads
    plugins::EnabledList enabled;
    int64_t enabledStamp = -1;
    std::string imagesStamp;  // imagesStamp(): an image added, replaced or removed
    std::set<std::pair<Instance *, std::string>> faceQueue;  // refresh-face, run after the call
    ms_handle deferTimer = 0;
    ms_handle frameTimer = 0;  // the surfaces that asked for a frame
    bool contributionsDirty = false;
    std::set<uint64_t> floated;     // windows a rule or a plugin floated
    std::set<uint64_t> announced;   // windows told as opened (mapped)
    uint64_t focused = 0;
    uint32_t activeWs = UINT32_MAX;
    uint32_t nextSerial = 1;
    swr_host table{};
    // Keys: "<mods> <sym>" -> qualified command.
    std::map<std::pair<uint32_t, uint32_t>, std::string> keys;
    std::map<std::string, std::string> unbound;  // qualified -> why
    std::unique_ptr<Popout> popout;  // the bar widget popout, open or fading out
    ui::PopoutFrame frame;           // the bar's latest (popoutFrame)
    bool framed = false;
    std::map<std::string, ui::hero::Launch> appOrigin;  // an app's xdg app id -> the button that last started it
    // Where app windows with place "last" were when they last moved or closed (app-places.conf:
    // "<xdg app id> x y w h" lines).
    std::map<std::string, ms_rect> places;
    bool placesLoaded = false;
    void loadPlaces();
    void savePlaces() const;
    std::string pressClosed;  // the popout a press outside just closed (its button's click mustn't reopen it)
    uint64_t pressClosedAt = 0;

    explicit Impl(Env &e) : env(e) {}
    Instance *find(const std::string &id) const {
        for (auto &p : plugins)
            if (p->id() == id) return p.get();
        return nullptr;
    }
    void load(const plugins::Package &pkg);
    void unloadOne(Instance &inst, bool keepStash);
    // The packages again after an image changed: a loaded one whose image went (or broke) goes, one
    // whose image was replaced is reloaded from its new view (its stash kept), an enabled one that
    // appeared loads. True if anything changed.
    bool syncPackages();
    void rebind();
    void defer();
    void runDeferred();
    void refreshFace(Instance &inst, const std::string &widget);
    // plugin-status.json for Settings (libs/plugins): written from poll() when something changed.
    bool statusDirty = true;
    void writeStatus();
};

// ---- the Instance --------------------------------------------------------------------------

void Instance::log(int severity, const std::string &line) {
    static const char *const kTag[] = {"debug", "info", "warn", "error"};
    logTail.push_back(std::string(kTag[std::clamp(severity, 0, 3)]) + ": " + line);
    while (logTail.size() > kLogTail) logTail.pop_front();
    host->statusDirty = true;
    host->env.log(severity, "plugin " + id() + ": " + line);
}

Instance::~Instance() {
    cards.clear();  // the desktop dropped them already (contributionsChanged)
    styles.clear();  // likewise the registry (and the bar built from one)
    painting = nullptr;
    if (p) swr_plugin_free(p);  // drops the plugin's objects
    p = nullptr;
    surfaces.clear();
    images.clear();
}

bool Instance::ownsSurface(uint64_t cookie) const { return surface(cookie) != nullptr; }

Surface *Instance::surface(uint64_t cookie) const {
    for (auto &s : surfaces)
        if (reinterpret_cast<uint64_t>(s.get()) == cookie) return s.get();
    return nullptr;
}

Env &envOf(Instance &inst) { return inst.host->env; }

const ui::Theme &Instance::theme() const { return host->env.theme(); }
float Instance::windowRadius() const { return host->env.windowRadius(); }
float Instance::scale() const { return host->env.scale(); }
ui::Gpu *Instance::gpu() const { return host->env.gpu(); }
uint64_t Instance::nowMs() const { return host->env.nowMs(); }
std::string Instance::appIconPath(const std::string &appId) const { return host->env.appIconPath(appId); }
swr_status Instance::call(const char *what, const std::function<swr_status()> &f) { return guarded(*this, what, f); }
void Instance::frameWanted(Surface &) { requestFrame(*this); }
void Instance::closeWanted(Surface &s) {
    if (s.kind == Surface::Popout) deferHost(*this);  // closed once this call is over
}
void Instance::keyboardChanged(Surface &) { host->env.popoutsChanged(); }
bool Instance::startTextDrag(Surface &s, const std::string &text, const ui::kit::Box &box, float hotX, float hotY) {
    return host->popout && host->popout->startTextDrag(s, text, box, hotX, hotY);
}

swr_status guarded(Instance &inst, const char *what, const std::function<swr_status()> &f) {
    static Instance *inCall = nullptr;  // the compositor's one thread
    if (!inst.alive()) return SWR_DEAD;
    if (inCall == &inst) {
        inst.log(0, std::string("nested call refused: ") + what);
        return SWR_BAD_ARG;
    }
    Instance *was = inCall;
    inCall = &inst;
    const swr_status st = f();
    inCall = was;
    if (st == SWR_TRAP) trapped(inst, what);
    return st;
}

void requestFrame(Instance &inst) {
    Host::Impl &h = *inst.host;
    if (!h.frameTimer) h.frameTimer = h.env.timerStart(16, false);
}

void deferHost(Instance &inst) { inst.host->defer(); }

void trapped(Instance &inst, const char *what) {
    if (!inst.error.empty()) return;
    swr_buf b{};
    if (inst.p) swr_plugin_last_error(inst.p, &b);
    std::string why = take(b);
    if (why.empty()) why = "stopped";
    inst.error = why;
    inst.log(3, std::string("stopped in ") + what + ": " + why);
    // Its timers are pointless now; its contributions go at the next quiet moment.
    for (auto &[id, h] : inst.timers) {
        inst.host->env.timerCancel(h);
        inst.host->timers.erase(h);
    }
    inst.timers.clear();
    inst.host->contributionsDirty = true;
    inst.host->statusDirty = true;
    inst.host->defer();
}

// ---- callbacks: host, settings ----------------------------------------------------------------

namespace {

Instance &I(void *ctx) { return instanceOf(ctx); }

void cbLog(void *ctx, uint32_t severity, swr_str message) { I(ctx).log(int(severity), str(message)); }

uint32_t cbTimerStart(void *ctx, uint32_t ms, int32_t repeat) {
    Instance &inst = I(ctx);
    if (inst.timers.size() >= 64) {
        inst.log(2, "timer refused: 64 running");
        return 0;
    }
    const uint32_t id = inst.nextTimer++;
    const ms_handle h = inst.host->env.timerStart(std::max(ms, kMinTimerMs), repeat != 0);
    if (!h) return 0;
    inst.timers[id] = h;
    inst.host->timers[h] = {&inst, id, repeat != 0};
    return id;
}

void cbTimerCancel(void *ctx, uint32_t id) {
    Instance &inst = I(ctx);
    auto it = inst.timers.find(id);
    if (it == inst.timers.end()) return;
    inst.host->env.timerCancel(it->second);
    inst.host->timers.erase(it->second);
    inst.timers.erase(it);
}

int32_t cbOpenUrl(void *ctx, swr_str url, swr_out *err) {
    if (I(ctx).offline) {  // a URL is a message out (its query, its host)
        I(ctx).log(1, "open-url refused: an offline bar sends nothing out");
        swr_out_str(err, S(std::string("an offline bar cannot open URLs")));
        return 1;
    }
    const std::string why = I(ctx).host->env.openUrl(str(url));
    if (why.empty()) return 0;
    swr_out_str(err, S(why));
    return 1;
}

void cbHostLocale(void *, swr_out *out) {
    const std::string loc = stillwater::i18n::activeLocale();
    swr_out_str(out, S(loc));
}

int32_t cbHostIsRtl(void *) { return stillwater::i18n::activeRtl() ? 1 : 0; }

swr_value toSwr(const plugins::Value &v) {
    swr_value o{};
    o.kind = uint32_t(v.kind);
    o.boolean = v.b;
    o.integer = v.i;
    o.number = v.n;
    o.text = S(v.s);
    return o;
}

plugins::Value fromSwr(const swr_value &v) {
    plugins::Value o;
    o.kind = plugins::Value::Kind(std::min<uint32_t>(v.kind, plugins::Value::Choice));
    o.b = v.boolean != 0;
    o.i = v.integer;
    o.n = v.number;
    o.s = str(v.text);
    return o;
}

int32_t cbSettingsGet(void *ctx, swr_str key, swr_out *out) {
    Instance &inst = I(ctx);
    if (!inst.settings) return 0;
    const auto v = inst.settings->get(str(key));
    if (!v) return 0;
    const swr_value sv = toSwr(*v);
    swr_out_value(out, &sv);
    return 1;
}

int32_t cbSettingsSet(void *ctx, swr_str key, const swr_value *value, swr_out *err) {
    Instance &inst = I(ctx);
    const std::string why = inst.settings ? inst.settings->set(str(key), fromSwr(*value)) : "no settings";
    if (why.empty()) return 0;
    swr_out_str(err, S(why));
    return 1;
}

// ---- callbacks: wm ----------------------------------------------------------------------------

uint32_t stateOf(const Window &w) {
    uint32_t s = 0;
    if (w.focused()) s |= SWR_WIN_FOCUSED;
    if (w.minimized()) s |= SWR_WIN_MINIMIZED;
    if (w.maximized()) s |= SWR_WIN_MAXIMIZED;
    if (w.fullscreen()) s |= SWR_WIN_FULLSCREEN;
    if (w.floating()) s |= SWR_WIN_FLOATING;
    return s;
}

uint32_t mainOutputId(const World &world) {
    for (const auto &o : world.outputs)
        if (o.primary) return o.id;
    return world.outputs.empty() ? 0 : world.outputs.front().id;
}

swr_window toSwr(const World &world, const Window &w) {
    swr_window o{};
    o.id = w.id;
    o.app_id = S(w.appId);
    o.title = S(w.title);
    o.workspace = w.workspace;
    o.output = w.output ? w.output : mainOutputId(world);
    o.state = stateOf(w);
    o.geometry = {float(w.rect.x), float(w.rect.y), float(w.rect.w), float(w.rect.h)};
    return o;
}

void cbWmWindows(void *ctx, swr_out *out) {
    const World &world = I(ctx).host->env.world();
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped()) continue;
        const swr_window sw = toSwr(world, w);
        swr_out_window(out, &sw);
    }
}

void cbWmWorkspaces(void *ctx, swr_out *out) {
    const World &world = I(ctx).host->env.world();
    const uint32_t main = mainOutputId(world);
    for (uint32_t i = 0; i < world.workspaces.count; ++i) {
        std::vector<uint64_t> wins;
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && w.output == 0 && w.workspace == i) wins.push_back(id);
        swr_workspace ws{};
        ws.id = i;
        ws.index = i;
        ws.output = main;
        ws.active = i == world.workspaces.active;
        ws.windows = wins.data();
        ws.n_windows = wins.size();
        swr_out_workspace(out, &ws);
    }
}

void cbWmOutputs(void *ctx, swr_out *out) {
    const World &world = I(ctx).host->env.world();
    for (const auto &o : world.outputs) {
        swr_output so{};
        so.id = o.id;
        so.name = S(o.name);
        so.primary = o.primary;
        so.geometry = {float(o.rect.x), float(o.rect.y), float(o.rect.w), float(o.rect.h)};
        so.scale = float(o.scale);
        swr_out_output(out, &so);
    }
}

int32_t cbWmFocused(void *ctx, uint64_t *window) {
    const Window *w = I(ctx).host->env.world().focused();
    if (!w) return 0;
    *window = w->id;
    return 1;
}

uint32_t cbWmAction(void *ctx, uint32_t action, uint64_t window, uint64_t arg) {
    Instance &inst = I(ctx);
    const uint32_t r = inst.host->env.wmAction(action, window, arg);
    if (r == SWR_WM_OK && action == SWR_WM_SET_FLOATING) {
        if (arg) inst.host->floated.insert(window);
        else inst.host->floated.erase(window);
    }
    return r;
}

uint32_t cbWmSetGeometry(void *ctx, uint64_t window, swr_rect r) {
    if (!(r.w >= 1 && r.h >= 1 && r.w < 16384 && r.h < 16384 && std::abs(r.x) < 65536 && std::abs(r.y) < 65536)) return SWR_WM_UNSUPPORTED;
    return I(ctx).host->env.wmSetGeometry(window, int32_t(r.x), int32_t(r.y), int32_t(r.w), int32_t(r.h));
}

uint32_t cbWmActivateWorkspace(void *ctx, uint64_t ws) {
    const World &world = I(ctx).host->env.world();
    if (ws >= world.workspaces.count) return SWR_WM_NO_SUCH_WORKSPACE;
    return I(ctx).host->env.wmActivateWorkspace(uint32_t(ws));
}

uint32_t cbWmSetOverview(void *ctx, int32_t on) { return I(ctx).host->env.wmSetOverview(on != 0); }

uint32_t cbWmAddRule(void *ctx, const swr_rule_match *m, const swr_rule_effect *e, uint32_t *id) {
    Instance &inst = I(ctx);
    if (inst.rules.size() >= kMaxRules) return SWR_WM_NOT_ALLOWED;
    RuntimeRule r;
    if (m->app_id.ptr) r.appId = str(m->app_id);
    if (m->title.ptr) r.title = str(m->title);
    if (!r.appId && !r.title) return SWR_WM_UNSUPPORTED;  // a rule for every window: no
    if (e->has & SWR_RULE_WORKSPACE) r.effect.workspace = e->workspace_index;
    if (e->has & SWR_RULE_OUTPUT) r.effect.output = str(e->output_name);
    if (e->has & SWR_RULE_FLOATING) r.effect.floating = e->floating != 0;
    if (e->has & SWR_RULE_MAXIMIZED) r.effect.maximized = e->maximized != 0;
    if ((e->has & SWR_RULE_SIZE) && e->size.w >= 1 && e->size.h >= 1)
        r.effect.size = {std::min(e->size.w, 8192.f), std::min(e->size.h, 8192.f)};
    *id = inst.nextRule++;
    inst.rules[*id] = std::move(r);
    return SWR_WM_OK;
}

void cbWmRemoveRule(void *ctx, uint32_t id) { I(ctx).rules.erase(id); }

// ---- callbacks: notify, launch, bar-widget-host ------------------------------------------------

std::string capped(swr_str s, size_t n) {
    std::string o = str(s);
    if (o.size() > n) o.resize(n);
    return o;
}

uint32_t cbNotifySend(void *ctx, swr_str title, swr_str body, swr_str icon) {
    Instance &inst = I(ctx);
    return inst.host->env.notify(inst.pkg.manifest.name, capped(title, 256), capped(body, 4096), icon.ptr ? capped(icon, 256) : std::string());
}

void cbNotifyWithdraw(void *ctx, uint32_t id) { I(ctx).host->env.notifyWithdraw(id); }

void cbNotifyOsd(void *ctx, swr_str icon, swr_str text, int32_t hasLevel, float level) {
    I(ctx).host->env.osd(capped(icon, 64), capped(text, 128), hasLevel ? std::clamp(level, 0.f, 1.f) : -1.f);
}

int32_t cbLaunchApp(void *ctx, swr_str desktopId, swr_out *err) {
    const std::string why = I(ctx).host->env.launch(str(desktopId));
    if (why.empty()) return 0;
    swr_out_str(err, S(why));
    return 1;
}

// bar-layout: the laid-out sealed bar whose surface this is (ext_bar.cpp, WasmBarView::layoutOp).
int32_t cbBarLayout(void *ctx, swr_cookie surface, uint32_t op, swr_bytes in, swr_out *out) {
    Surface *sf = I(ctx).surface(surface);
    if (!sf || sf->kind != Surface::Bar || !sf->user) return -1;
    return static_cast<WasmBarView *>(sf->user)->layoutOp(op, in.ptr, in.len, out);
}

// bar-widget-host.publish: the snapshot is kept for offline bars; nothing goes back to the widget
// (not whether any bar is in use, nor when one reads it).
void cbBarWidgetPublish(void *ctx, swr_str widget, swr_bytes data) {
    Instance &inst = I(ctx);
    const std::string w = str(widget);
    const plugins::BarWidgetDecl *d = inst.pkg.manifest.barWidget(w);
    if (!d || !d->shareWithBars) {
        if (!inst.publishRefusedLogged) inst.log(1, "publish: bar widget '" + w + "' doesn't share with bars (\"shareWithBars\": true)");
        inst.publishRefusedLogged = true;
        return;
    }
    std::vector<std::pair<std::string, std::string>> pairs;
    size_t at = 0;
    auto u32 = [&](uint32_t &v) {
        if (at + 4 > data.len) return false;
        std::memcpy(&v, data.ptr + at, 4);
        at += 4;
        return true;
    };
    auto text = [&](std::string &s, size_t cap) {
        uint32_t n = 0;
        if (!u32(n) || n > cap || at + n > data.len) return false;
        s.assign(reinterpret_cast<const char *>(data.ptr) + at, n);
        at += n;
        return true;
    };
    uint32_t n = 0;
    if (!u32(n)) return;
    for (uint32_t i = 0; i < n && i < 32; ++i) {
        std::string k, v;
        if (!text(k, 32) || !text(v, 256) || k.empty()) break;
        pairs.emplace_back(std::move(k), std::move(v));
    }
    auto &was = inst.published[w];
    if (was == pairs) return;
    was = std::move(pairs);
    inst.host->env.barChanged();
}

void cbRefreshFace(void *ctx, swr_str widget) {
    Instance &inst = I(ctx);
    const std::string w = str(widget);
    if (!inst.pkg.manifest.barWidget(w)) return;
    inst.host->faceQueue.insert({&inst, w});
    inst.host->defer();
}

template <typename F>
swr_status call(Instance &inst, const char *what, F &&f) {
    return guarded(inst, what, std::function<swr_status()>(std::forward<F>(f)));
}

bool globMatch(const std::optional<std::string> &pattern, const std::string &s) {
    return !pattern || ::fnmatch(pattern->c_str(), s.c_str(), 0) == 0;
}

void merge(RuleEffect &into, const RuleEffect &e) {
    if (e.workspace) into.workspace = e.workspace;
    if (e.output) into.output = e.output;
    if (e.floating) into.floating = e.floating;
    if (e.maximized) into.maximized = e.maximized;
    if (e.size) into.size = e.size;
    if (e.position) into.position = e.position;
}

// "Super+Alt+F" -> mods, keysym; false for what isn't understood.
bool parseKeys(const std::string &text, uint32_t &mods, uint32_t &sym) {
    mods = 0;
    sym = 0;
    std::string key;
    std::istringstream in(text);
    for (std::string part; std::getline(in, part, '+');) {
        std::string l = part;
        std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (l == "super" || l == "logo" || l == "meta") mods |= shortcuts::kSuper;
        else if (l == "alt") mods |= shortcuts::kAlt;
        else if (l == "ctrl" || l == "control") mods |= shortcuts::kCtrl;
        else if (l == "shift") mods |= shortcuts::kShift;
        else if (!key.empty()) return false;
        else key = l;
    }
    if (key.size() == 1 && (std::isalnum(static_cast<unsigned char>(key[0])))) sym = uint32_t(key[0]);
    else if (key.size() >= 2 && key.size() <= 3 && key[0] == 'f' && std::isdigit(static_cast<unsigned char>(key[1]))) {
        const int n = std::atoi(key.c_str() + 1);
        if (n >= 1 && n <= 12) sym = 0xffbe + uint32_t(n - 1);
    }
    return sym != 0;
}

}  // namespace

std::string hex(std::string_view b) {
    static const char *d = "0123456789abcdef";
    std::string o;
    o.reserve(b.size() * 2);
    for (unsigned char c : b) o += d[c >> 4], o += d[c & 15];
    return o;
}

std::string unhex(std::string_view h) {
    std::string o;
    auto v = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += char(v(h[i]) << 4 | v(h[i + 1]));
    return o;
}

// ---- loading -------------------------------------------------------------------------------

const World &Instance::world() const { return host->env.world(); }

void Host::Impl::load(const plugins::Package &pkg) {
    auto inst = std::make_unique<Instance>();
    inst->host = this;
    inst->pkg = pkg;
    const plugins::Manifest &m = inst->pkg.manifest;
    inst->perms = m.permissions & enabled.granted(m.id);
    inst->offline = plugins::offlineBar(inst->pkg);
    if (inst->offline) inst->perms &= plugins::PermWmRead;  // and the runtime enforces the mask
    inst->settings = std::make_unique<plugins::SettingsStore>(inst->pkg.manifest, plugins::settingsPath(m.id));
    inst->settings->load();
    for (const auto &w : m.warnings) inst->log(2, "manifest: " + w);
    if (!pkg.error.empty()) {
        inst->error = pkg.error;
    } else if (!m.shellPart.empty()) {
        const std::string wasm = pkg.dir + "/" + m.shellPart;
        const std::string data = plugins::dataDir(m.id);
        const std::string assets = pkg.dir + "/assets";
        swr_plugin_config cfg{};
        cfg.struct_size = sizeof cfg;
        cfg.id = S(m.id);
        cfg.world = SWR_WORLD_SHELL;
        cfg.wasm_path = S(wasm);
        cfg.data_dir = S(data);
        cfg.assets_dir = S(assets);
        cfg.permissions = inst->perms;
        cfg.memory_mib = std::min<uint32_t>(m.memoryMiB, 256);  // in the compositor's process: at most 256 MiB
        swr_buf err{};
        const uint64_t t0 = env.nowMs();
        inst->packageDir = inst->pkg.dir;
        inst->p = swr_plugin_load(&cfg, &table, static_cast<plugins::draw::Owner *>(inst.get()), &err);
        if (!inst->p) {
            inst->error = take(err);
            inst->log(3, "not loaded: " + inst->error);
        } else {
            swr_buf_free(&err);
            std::string stash;
            if (auto it = stashes.find(m.id); it != stashes.end()) stash = std::move(it->second), stashes.erase(it);
            const swr_bytes sb{reinterpret_cast<const uint8_t *>(stash.data()), stash.size()};
            swr_buf ierr{};
            Instance &ref = *inst;
            const swr_status st = call(ref, "init", [&] { return swr_plugin_init(ref.p, stash.empty() ? nullptr : &sb, &ierr); });
            const std::string why = take(ierr);
            if (st == SWR_ERR) {
                inst->error = "init failed: " + why;
                inst->log(3, inst->error);
            } else if (st == SWR_OK) {
                inst->loadMs = env.nowMs() - t0;
                inst->log(1, "loaded in " + std::to_string(env.nowMs() - t0) + " ms (permissions: " +
                                 [&] {
                                     std::string s;
                                     for (const auto &n : plugins::permNames(inst->perms)) s += (s.empty() ? "" : " ") + n;
                                     return s.empty() ? std::string("none") : s;
                                 }() +
                                 ")");
            }
        }
    }
    Instance &ref = *inst;
    plugins.push_back(std::move(inst));
    if (ref.error.empty()) {
        for (const auto &d : m.desktopWidgets) ref.cards.push_back(makeCard(ref, d));
        for (const auto &d : m.barStyles) ref.styles.push_back(std::make_unique<BarStyle>(ref, d));
        for (const auto &w : m.barWidgets) refreshFace(ref, w.id);
    }
}

// Before an instance goes: its contributions leave the interface first (the desktop drops its
// cards), then it is freed.
void Host::Impl::unloadOne(Instance &inst, bool keepStash) {
    statusDirty = true;
    if (keepStash && inst.alive()) {
        swr_buf out{};
        if (call(inst, "stash", [&] { return swr_plugin_stash(inst.p, &out); }) == SWR_OK) stashes[inst.id()] = take(out);
        else swr_buf_free(&out);
    }
    for (auto &[id, h] : inst.timers) {
        env.timerCancel(h);
        timers.erase(h);
    }
    inst.timers.clear();
    if (popout && popout->instance() == &inst) {
        popout->orphan();
        env.popoutsChanged();
    }
    for (auto it = faceQueue.begin(); it != faceQueue.end();) it = it->first == &inst ? faceQueue.erase(it) : std::next(it);
}

void Host::Impl::defer() {
    if (!deferTimer) deferTimer = env.timerStart(0, false);
}

void Host::Impl::refreshFace(Instance &inst, const std::string &widget) {
    swr_face f{};
    if (call(inst, "bar-widget.get-face", [&] { return swr_bar_widget_face(inst.p, S(widget), &f); }) != SWR_OK) {
        swr_face_free(&f);
        return;
    }
    std::string face = std::string(f.icon.ptr ? f.icon.ptr : "") + '\t' + (f.label.ptr ? f.label.ptr : "") + '\t' + (f.badge.ptr ? f.badge.ptr : "");
    swr_face_free(&f);
    std::string &was = inst.faces[widget];
    if (was == face) return;
    was = std::move(face);
    env.barChanged();
}

void Host::Impl::runDeferred() {
    deferTimer = 0;
    auto queue = std::move(faceQueue);
    faceQueue.clear();
    for (auto &[inst, widget] : queue)
        if (inst->alive()) refreshFace(*inst, widget);
    // The plugin closed its popout (surface.close), or stopped: the card goes now that no call runs.
    if (popout && popout->isOpen() && (popout->closeAsked() || !popout->instance() || !popout->instance()->alive())) {
        popout->close();
        env.popoutsChanged();
    }
    if (contributionsDirty) {
        contributionsDirty = false;
        rebind();
        env.contributionsChanged();
        env.barChanged();
    }
}

// Which plugin commands get their suggested keys: free ones, first come.
void Host::Impl::rebind() {
    statusDirty = true;
    keys.clear();
    unbound.clear();
    for (auto &p : plugins) {
        if (!p->error.empty()) continue;
        for (const auto &c : p->pkg.manifest.commands) {
            if (c.keys.empty()) continue;
            const std::string q = p->id() + "/" + c.id;
            uint32_t mods = 0, sym = 0;
            if (!parseKeys(c.keys, mods, sym)) unbound[q] = "can't read '" + c.keys + "'";
            // Super alone, Super+Shift and the bare keys are the built-ins' (workspaces, windows).
            else if (!(mods & shortcuts::kSuper) || !(mods & (shortcuts::kAlt | shortcuts::kCtrl)))
                unbound[q] = "plugin keys need Super with Alt or Ctrl";
            else if (env.keyTaken(mods, sym)) unbound[q] = "taken by another binding";
            else if (keys.count({mods, sym})) unbound[q] = "taken by " + keys[{mods, sym}];
            else keys[{mods, sym}] = q;
        }
    }
}

// ---- Host ------------------------------------------------------------------------------------

Host::Host(Env &env) : d(std::make_unique<Impl>(env)) {
    swr_host &h = d->table;
    h.struct_size = sizeof h;
    h.log = cbLog;
    h.timer_start = cbTimerStart;
    h.timer_cancel = cbTimerCancel;
    h.open_url = cbOpenUrl;
    h.settings_get = cbSettingsGet;
    h.settings_set = cbSettingsSet;
    h.wm_windows = cbWmWindows;
    h.wm_workspaces = cbWmWorkspaces;
    h.wm_outputs = cbWmOutputs;
    h.wm_focused = cbWmFocused;
    h.wm_action = cbWmAction;
    h.wm_set_geometry = cbWmSetGeometry;
    h.wm_activate_workspace = cbWmActivateWorkspace;
    h.wm_set_overview = cbWmSetOverview;
    h.wm_add_rule = cbWmAddRule;
    h.wm_remove_rule = cbWmRemoveRule;
    h.notify_send = cbNotifySend;
    h.notify_withdraw = cbNotifyWithdraw;
    h.notify_osd = cbNotifyOsd;
    h.launch_app = cbLaunchApp;
    h.refresh_face = cbRefreshFace;
    h.bar_layout = cbBarLayout;
    h.bar_widget_publish = cbBarWidgetPublish;
    h.locale = cbHostLocale;
    h.is_rtl = cbHostIsRtl;
    fillDrawCallbacks(h);
}

Host::~Host() {
    // unload() normally ran; if not, drop everything without stashing.
    d->popout.reset();
    for (auto &p : d->plugins) d->unloadOne(*p, false);
    if (d->deferTimer) d->env.timerCancel(d->deferTimer);
    if (d->frameTimer) d->env.timerCancel(d->frameTimer);
    d->plugins.clear();  // swr_plugin_free in ~Instance
}

bool Host::available() { return runtimeLoaded(); }
std::string Host::unavailableReason() { return runtimeLoaded() ? std::string() : "no plugin runtime: " + runtimeError(); }

void Host::start(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    for (std::string line; std::getline(in, line);) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) d->stashes[line.substr(0, tab)] = unhex(std::string_view(line).substr(tab + 1));
    }
    d->enabledStamp = stampOf(plugins::enabledPath());
    d->imagesStamp = imagesStamp();
    d->enabled.load();
    const std::vector<plugins::Package> pkgs = plugins::discover();
    // The system's own packages that are on by default (the scratchpad), the first time they're seen.
    if (d->enabled.adoptDefaults(pkgs) && d->enabled.save()) d->enabledStamp = stampOf(plugins::enabledPath());
    for (const auto &pkg : pkgs)
        if (d->enabled.enabled(pkg.manifest.id)) d->load(pkg);
    d->rebind();
    d->env.contributionsChanged();
    d->stashes.clear();
    d->env.precompileApps();
}

std::string Host::unload() {
    std::string out;
    d->popout.reset();  // its card goes with this version
    for (auto &p : d->plugins) d->unloadOne(*p, true);
    for (auto &[id, bytes] : d->stashes) out += id + '\t' + hex(bytes) + '\n';
    d->stashes.clear();
    if (d->deferTimer) d->env.timerCancel(d->deferTimer);
    if (d->frameTimer) d->env.timerCancel(d->frameTimer);
    d->deferTimer = d->frameTimer = 0;
    d->plugins.clear();
    return out;
}

bool Host::timer(ms_handle t) {
    if (d->popout && d->popout->timer(t)) {
        d->env.popoutsChanged();
        return true;
    }
    if (t && t == d->deferTimer) {
        d->runDeferred();
        return true;
    }
    if (t && t == d->frameTimer) {
        d->frameTimer = 0;
        for (auto &p : d->plugins)
            if (p->alive())
                for (auto &s : p->surfaces)
                    if (s->wantsFrame && s->wake) s->wake();
        return true;
    }
    auto it = d->timers.find(t);
    if (it == d->timers.end()) return false;
    const Timer tm = it->second;
    if (!tm.repeat) {
        d->timers.erase(it);
        tm.inst->timers.erase(tm.id);
    }
    call(*tm.inst, "timer", [&] { return swr_plugin_timer(tm.inst->p, tm.id); });
    return true;
}

void Host::Impl::writeStatus() {
    statusDirty = false;
    std::map<std::string, plugins::PluginStatus> all;
    for (auto &p : plugins) {
        plugins::PluginStatus s;
        s.state = !p->error.empty() ? "stopped" : p->alive() ? "running" : "loading";
        s.error = p->error;
        s.loadMs = p->loadMs;
        const size_t from = p->logTail.size() > 20 ? p->logTail.size() - 20 : 0;
        for (size_t i = from; i < p->logTail.size(); ++i) s.log.push_back(p->logTail[i]);
        for (const auto &c : p->pkg.manifest.commands) {
            if (c.keys.empty()) continue;
            const std::string q = p->id() + "/" + c.id;
            auto u = unbound.find(q);
            s.keys.emplace_back(c.id, u == unbound.end() ? c.keys : "unbound: " + u->second);
        }
        all[p->id()] = std::move(s);
    }
    plugins::writeStatus(all);
}

// The plugins to run are compiled: loading them won't stop this thread (the compositor's) for it.
// Those that aren't are started on the runtime's own thread; the caller comes back a second later.
static bool compiledAhead() {
    plugins::EnabledList on;
    on.load();
    bool ready = true;
    for (const auto &pkg : plugins::discover()) {
        if (!pkg.error.empty() || pkg.manifest.shellPart.empty() || !on.enabled(pkg.manifest.id)) continue;
        const std::string wasm = pkg.dir + "/" + pkg.manifest.shellPart;
        ready = swr_precompile(S(wasm)) != 0 && ready;
    }
    return ready;
}

void Host::poll(bool wait) {
    if (d->statusDirty) d->writeStatus();  // what changed since the last second
    // The enabled list (Settings, sw-plugin, another host): load what was turned on, drop what was off.
    const int64_t enabledNow = stampOf(plugins::enabledPath());
    const std::string imagesNow = imagesStamp();
    const bool changes = (enabledNow != d->enabledStamp || imagesNow != d->imagesStamp) && (wait || compiledAhead());
    if (changes) d->env.precompileApps();
    if (changes && enabledNow != d->enabledStamp) {
        d->enabledStamp = enabledNow;
        {
            d->enabled.load();
            bool changed = false;
            // Disabled, or granted something else: it goes (and comes back with the new grants).
            for (auto it = d->plugins.begin(); it != d->plugins.end();) {
                Instance &p = **it;
                const bool on = d->enabled.enabled(p.id());
                if (on && (p.pkg.manifest.permissions & d->enabled.granted(p.id())) == p.perms) {
                    ++it;
                    continue;
                }
                d->unloadOne(p, on);
                p.log(1, on ? "permissions changed: reloading" : "disabled");
                std::unique_ptr<Instance> gone = std::move(*it);
                it = d->plugins.erase(it);
                d->env.contributionsChanged();  // before its cards are freed
                changed = true;
            }
            for (const auto &pkg : plugins::discover())
                if (d->enabled.enabled(pkg.manifest.id) && !d->find(pkg.manifest.id)) d->load(pkg), changed = true;
            if (changed) {
                d->rebind();
                d->env.contributionsChanged();
                d->env.barChanged();
            }
        }
    }
    // A package image added, replaced or removed (~/Applications, ~/Plugins; stillwater-pkg, Files).
    if (changes && imagesNow != d->imagesStamp) {
        d->imagesStamp = imagesNow;
        if (d->syncPackages()) {
            d->rebind();
            d->env.contributionsChanged();
            d->env.barChanged();
        }
    }
    // Settings edited elsewhere: setting-changed for each key that is different now.
    for (auto &p : d->plugins) {
        if (!p->alive() || !p->settings) continue;
        for (const std::string &key : p->settings->load()) {
            const auto v = p->settings->get(key);
            if (!v) continue;
            const swr_value sv = toSwr(*v);
            call(*p, "setting-changed", [&] { return swr_plugin_setting_changed(p->p, S(key), &sv); });
        }
    }
}

void Host::notifySettingChanged(std::string_view key, std::string_view value) {
    const swr_str ks{key.data(), key.size()};
    swr_value sv{};
    sv.kind = SWR_VALUE_TEXT;
    sv.text = {value.data(), value.size()};
    for (auto &p : d->plugins) {
        if (!p->alive()) continue;
        call(*p, "setting-changed", [&] { return swr_plugin_setting_changed(p->p, ks, &sv); });
    }
}

bool Host::Impl::syncPackages() {
    const std::vector<plugins::Package> pkgs = plugins::discover();
    auto pkgOf = [&](const std::string &id) -> const plugins::Package * {
        for (const auto &p : pkgs)
            if (p.manifest.id == id) return &p;
        return nullptr;
    };
    bool changed = false;
    for (auto it = plugins.begin(); it != plugins.end();) {
        Instance &p = **it;
        const plugins::Package *now = pkgOf(p.id());
        if (now && now->error.empty() && now->dir == p.pkg.dir) {
            ++it;
            continue;
        }
        const bool again = now && now->error.empty();
        unloadOne(p, again);
        p.log(1, again ? "its package image changed: reloading" : "its package image is gone");
        std::unique_ptr<Instance> gone = std::move(*it);
        it = plugins.erase(it);
        env.contributionsChanged();  // before its cards are freed
        changed = true;
    }
    for (const auto &pkg : pkgs)
        if (pkg.error.empty() && enabled.enabled(pkg.manifest.id) && !find(pkg.manifest.id)) load(pkg), changed = true;
    return changed;
}

void Host::windowEvent(uint32_t what, const Window &w) {
    const bool shown = what != MS_REMOVED && w.mapped();
    const bool was = d->announced.count(w.id) != 0;
    if (what == MS_REMOVED) windowGone(w.id);
    if (shown) d->announced.insert(w.id);
    else d->announced.erase(w.id);
    const World &world = d->env.world();
    const Window *f = world.focused();
    const uint64_t focus = f ? f->id : 0;
    const bool focusMoved = focus != d->focused;
    d->focused = focus;
    for (auto &p : d->plugins) {
        if (!p->alive() || !(p->perms & plugins::PermWmRead)) continue;
        if (p->pkg.manifest.events & plugins::EventWindows) {
            const swr_window sw = toSwr(world, w);
            if (shown && !was) call(*p, "window-opened", [&] { return swr_wm_window_opened(p->p, &sw); });
            else if (!shown && was) call(*p, "window-closed", [&] { return swr_wm_window_closed(p->p, w.id); });
            else if (shown) call(*p, "window-changed", [&] { return swr_wm_window_changed(p->p, &sw); });
        }
        if (focusMoved && (p->pkg.manifest.events & plugins::EventFocus))
            call(*p, "focus-changed", [&] { return swr_wm_focus_changed(p->p, focus != 0, focus); });
    }
}

void Host::workspaceEvent(uint32_t active) {
    if (active == d->activeWs) return;
    const bool first = d->activeWs == UINT32_MAX;
    d->activeWs = active;
    if (first) return;
    for (auto &p : d->plugins)
        if (p->alive() && (p->perms & plugins::PermWmRead) && (p->pkg.manifest.events & plugins::EventWorkspace))
            call(*p, "workspace-changed", [&] { return swr_wm_workspace_changed(p->p, active); });
}

// An opener's click: the app's window focused closes (close-requested: the app may keep it), shown
// elsewhere is focused, none starts the app (a running process for the package takes it over).
void Host::openApp(Instance &inst, const std::string &appId, const ui::hero::Launch &from, const std::vector<std::string> &args, bool toggle) {
    const plugins::AppDecl *app = inst.pkg.manifest.app(appId);
    if (!app) return;
    const std::string xdg = "sw." + inst.id() + "." + appId;
    const World &world = d->env.world();
    const Window *mine = nullptr;
    for (const auto &[id, w] : world.windows)
        if (w.appId == xdg && w.mapped() && (!mine || w.focused())) mine = &w;
    if (toggle && mine && mine->focused() && !mine->minimized()) {
        d->env.wmAction(SWR_WM_CLOSE, mine->id, 0);
        return;
    }
    if (mine) {
        if (mine->minimized()) d->env.wmAction(SWR_WM_SET_MINIMIZED, mine->id, 0);
        d->env.wmAction(SWR_WM_ACTIVATE, mine->id, 0);
        if (args.empty()) return;  // the running app has nothing new to hear
    } else if (from.hasOrigin) {
        d->appOrigin[xdg] = from;
    } else {
        d->appOrigin.erase(xdg);
    }
    if (const std::string why = d->env.startApp(inst.id(), appId, args); !why.empty()) inst.log(3, "app " + appId + " not started: " + why);
}

void Host::toggleApp(const std::string &pkg, const std::string &appId, const ui::hero::Launch &from) {
    if (Instance *inst = d->find(pkg); inst && inst->error.empty()) openApp(*inst, appId, from);
}

std::string Host::openerKey(const std::string &pkg, const std::string &appId) const {
    Instance *inst = d->find(pkg);
    if (!inst) return {};
    for (const auto &w : inst->pkg.manifest.barWidgets)
        if (w.opens == appId) return "ext:" + pkg + "/" + w.id;
    return {};
}

bool Host::hasApp(const std::string &pkg, const std::string &appId) const {
    Instance *inst = d->find(pkg);
    return inst && inst->error.empty() && inst->pkg.manifest.app(appId);
}

std::string Host::startApp(const std::string &pkg, const std::string &appId, const std::vector<std::string> &args) {
    Instance *inst = d->find(pkg);
    if (!inst || !inst->error.empty()) return "no such plugin running";
    if (!inst->pkg.manifest.app(appId)) return "no app '" + appId + "' in " + pkg;
    ui::hero::Launch from;
    if (const std::string key = openerKey(pkg, appId); !key.empty()) d->env.barLaunch(key, from);
    openApp(*inst, appId, from, args, false);
    return {};
}

// ---- where app windows go ----

void Host::Impl::loadPlaces() {
    placesLoaded = true;
    std::ifstream in(plugins::placesPath());
    std::string id;
    ms_rect r{};
    while (in >> id >> r.x >> r.y >> r.w >> r.h)
        if (r.w > 0 && r.h > 0 && id.rfind("sw.", 0) == 0) places[id] = r;
}

void Host::Impl::savePlaces() const {
    const std::string path = plugins::placesPath();
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream out(path + ".tmp", std::ios::trunc);
    for (const auto &[id, r] : places) out << id << ' ' << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h << '\n';
    out.close();
    std::filesystem::rename(path + ".tmp", path, ec);
}

void Host::rememberPlace(const std::string &xdgAppId, const ms_rect &r) {
    if (r.w <= 0 || r.h <= 0) return;
    if (!d->placesLoaded) d->loadPlaces();
    auto it = d->places.find(xdgAppId);
    if (it != d->places.end() && it->second.x == r.x && it->second.y == r.y && it->second.w == r.w && it->second.h == r.h) return;
    d->places[xdgAppId] = r;
    d->savePlaces();
}

std::optional<AppPlace> Host::appPlace(const Window &w, bool consume) const {
    for (auto &p : d->plugins) {
        const std::string prefix = "sw." + p->id() + ".";
        if (!p->error.empty() || w.appId.rfind(prefix, 0) != 0) continue;
        const plugins::AppDecl *app = p->pkg.manifest.app(w.appId.substr(prefix.size()));
        if (!app || app->windows.empty()) return std::nullopt;
        const auto &decl = app->windows.front();
        if (decl.kind != "popout") return std::nullopt;
        AppPlace a;
        a.appId = w.appId;
        a.pip = decl.layer == "pip";
        a.minW = int32_t(std::lround(decl.minWidth));
        a.minH = int32_t(std::lround(decl.minHeight));
        a.resizable = decl.resizable;
        a.remember = decl.place == "last";
        const World &world = d->env.world();
        const ms_rect u = world.output.usable.w > 0 ? world.output.usable : world.output.rect;
        const float gap = 8;
        float W = decl.width, H = decl.height, x = u.x + (u.w - W) / 2.f, y = u.y + (u.h - H) / 2.f;
        bool placed = false;
        if (a.remember) {
            if (!d->placesLoaded) d->loadPlaces();
            if (auto r = d->places.find(w.appId); r != d->places.end()) {
                x = r->second.x, y = r->second.y;
                if (decl.resizable) W = std::max<float>(r->second.w, a.minW), H = std::max<float>(r->second.h, a.minH);
                placed = true;
            }
        }
        if (auto o = d->appOrigin.find(w.appId); o != d->appOrigin.end()) {
            a.hasOrigin = true;
            a.origin = o->second.origin;
            a.originRadius = o->second.originRadius;
            if (!placed) {
                // Beside the button that started it, on the side away from the bar.
                const ms_rect b = o->second.origin;
                const float cx = b.x + b.w / 2.f, cy = b.y + b.h / 2.f;
                if (cx > u.x + u.w * 0.75f) x = b.x - gap - W, y = cy - H / 2;                      // a bar on the right
                else if (cx < u.x + u.w * 0.25f && b.h > b.w) x = b.x + b.w + gap, y = cy - H / 2;  // on the left
                else if (cy < u.y + u.h / 2.f) x = cx - W / 2, y = b.y + b.h + gap;                 // at the top
                else x = cx - W / 2, y = b.y - gap - H;                                             // at the bottom
            }
            if (consume) d->appOrigin.erase(o);
        }
        W = std::min<float>(W, std::max(1, u.w - 2 * int(gap)));
        H = std::min<float>(H, std::max(1, u.h - 2 * int(gap)));
        x = std::clamp(x, float(u.x) + gap, std::max(float(u.x) + gap, float(u.x + u.w) - gap - W));
        y = std::clamp(y, float(u.y) + gap, std::max(float(u.y) + gap, float(u.y + u.h) - gap - H));
        a.rect = {int32_t(std::lround(x)), int32_t(std::lround(y)), int32_t(std::lround(W)), int32_t(std::lround(H))};
        return a;
    }
    return std::nullopt;
}

// ---- the command palette ----

namespace {
// A row's icon for the palette: a glyph, or a picture in the package or the plugin's storage
// (decoded by the palette after it has answered, a few a frame). "" for what isn't allowed.
std::string paletteIcon(const Instance &inst, const std::string &icon) {
    auto safeRel = [](const std::string &rel) {
        return !rel.empty() && rel.size() < 256 && rel.front() != '/' && rel.find("..") == std::string::npos && rel.find('\0') == std::string::npos;
    };
    if (icon.rfind("asset:", 0) == 0) {
        const std::string rel = icon.substr(6);
        if (!safeRel(rel)) return "symbol:extension";
        const std::string path = inst.pkg.dir + "/assets/" + rel;
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) ? "thumb:" + path : "symbol:extension";
    }
    if (icon.rfind("storage:", 0) == 0) {
        const std::string key = icon.substr(8);
        if (key.empty() || key.size() > 256) return "symbol:extension";
        static const char *hexd = "0123456789abcdef";
        std::string name;
        for (unsigned char c : key) name += hexd[c >> 4], name += hexd[c & 15];
        const std::string path = plugins::dataDir(inst.id()) + "/storage/" + name;
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec) ? "thumb:" + path : "symbol:extension";
    }
    return plugins::validLocalId(icon) ? "symbol:" + icon : "symbol:extension";
}

// A bar or shortcut icon for the bar's drawing (kit::glyph): a glyph name as it is, or a picture in
// the package as its checked absolute path (plugins::iconFile); "extension" for anything else.
std::string barIcon(const Instance &inst, const std::string &icon) {
    if (icon.rfind("assets/", 0) == 0 || icon.rfind("asset:", 0) == 0) {
        std::string f = plugins::iconFile(inst.pkg.dir, icon);
        return f.empty() ? "extension" : f;
    }
    return !icon.empty() && icon.size() <= 48 && plugins::validLocalId(icon) ? icon : "extension";
}

std::string lowered(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

std::vector<PaletteGroup> Host::paletteGroups(const std::vector<std::string> &reservedTitles, const std::vector<std::string> &reservedWords) {
    std::vector<PaletteGroup> out;
    std::set<std::string> titles, words;
    for (const auto &t : reservedTitles) titles.insert(lowered(t));
    for (const auto &w : reservedWords) words.insert(lowered(w));
    for (auto &p : d->plugins) {
        const auto &decl = p->pkg.manifest.palette;
        if (!decl || !p->alive() || p->paletteOff) continue;
        PaletteGroup g;
        g.pkg = p->id();
        g.group = decl->group;
        g.abbr = decl->abbr;
        // The system's groups and words stay the system's (and another plugin's stays its own).
        if (titles.count(lowered(g.group)) || (!g.abbr.empty() && words.count(lowered(g.abbr)))) {
            if (!p->paletteClashLogged) p->log(2, "palette: the group '" + g.group + "' or word '" + g.abbr + "' is taken: left out");
            p->paletteClashLogged = true;
            continue;
        }
        struct Sink {
            Instance *inst;
            std::vector<PaletteRow> *rows;
        } sink{p.get(), &g.rows};
        const auto t0 = std::chrono::steady_clock::now();
        const swr_status st = call(*p, "palette-entries", [&] {
            return swr_palette_entries(p->p, kPaletteDeadlineMs, [](void *ud, const swr_palette_entry *e) {
                auto &k = *static_cast<Sink *>(ud);
                if (k.rows->size() >= 200 || !e->id.ptr || !e->id.len) return;
                PaletteRow r;
                r.id = str(e->id).substr(0, 128);
                r.title = str(e->title).substr(0, 200);
                r.detail = str(e->detail).substr(0, 400);
                r.icon = paletteIcon(*k.inst, str(e->icon));
                r.parent = str(e->parent).substr(0, 128);
                r.query = e->query != 0;
                k.rows->push_back(std::move(r));
            }, &sink);
        });
        g.micros = uint32_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
        if (st != SWR_OK) continue;
        if (g.micros > kPaletteCeilingMs * 1000) {
            ++p->paletteStrikes;
            p->paletteOff = p->paletteStrikes >= 3;
            p->log(2, "palette: answered in " + std::to_string(g.micros / 1000) + " ms, past the " + std::to_string(kPaletteCeilingMs) +
                          " ms ceiling: left out" + (p->paletteOff ? " (third time: off until it is reloaded)" : ""));
            continue;
        }
        words.insert(lowered(g.abbr));
        titles.insert(lowered(g.group));
        out.push_back(std::move(g));
    }
    return out;
}

std::string Host::paletteActivate(const std::string &pkg, const std::string &rowId, const std::string &query) {
    Instance *inst = d->find(pkg);
    if (!inst || !inst->alive() || !inst->pkg.manifest.palette) return "no such plugin running";
    int32_t open = 0;
    swr_buf app{}, args{};
    const swr_status st = call(*inst, "palette-activate", [&] {
        return swr_palette_activate(inst->p, kPaletteDeadlineMs, S(rowId), S(query), &open, &app, &args);
    });
    std::string appId = app.ptr ? std::string(app.ptr, app.len) : std::string();
    std::vector<std::string> list;
    for (size_t i = 0, start = 0; args.ptr && i < args.len; ++i)
        if (args.ptr[i] == '\0') list.emplace_back(args.ptr + start, i - start), start = i + 1;
    swr_buf_free(&app);
    swr_buf_free(&args);
    if (st != SWR_OK) return "the plugin failed";
    if (!open) return {};
    // Only its own package's apps.
    if (!inst->pkg.manifest.app(appId)) return "asked for app '" + appId + "', which isn't in its package";
    if (list.size() > 32) list.resize(32);
    for (auto &a : list)
        if (a.size() > 4096) a.resize(4096);
    return startApp(pkg, appId, list);
}

RuleEffect Host::rulesFor(const Window &w) const {
    RuleEffect e;
    // An app's main window (its first) of kind popout: floating at its place (remembered, beside the
    // button that started it, or centred). One on the PiP layer is the PiP role's (roles/pip.cpp).
    if (auto a = appPlace(w, false)) {
        if (a->pip) return e;
        appPlace(w, true);  // the opener is used up
        e.floating = true;
        e.size = std::make_pair(float(a->rect.w), float(a->rect.h));
        e.position = std::make_pair(float(a->rect.x), float(a->rect.y));
        d->floated.insert(w.id);
        return e;
    }
    for (auto &p : d->plugins) {
        if (!(p->perms & plugins::PermWmRules) || !p->pkg.error.empty()) continue;
        for (const auto &r : p->pkg.manifest.windowRules) {
            if (!globMatch(r.appId, w.appId) || !globMatch(r.title, w.title)) continue;
            RuleEffect x;
            x.workspace = r.workspace;
            x.output = r.output;
            x.floating = r.floating;
            x.maximized = r.maximized;
            x.size = r.size;
            merge(e, x);
        }
        if (!p->alive()) continue;
        for (const auto &[id, r] : p->rules)
            if (globMatch(r.appId, w.appId) && globMatch(r.title, w.title)) merge(e, r.effect);
    }
    if (e.floating && *e.floating) d->floated.insert(w.id);
    return e;
}

bool Host::keepsFloating(uint64_t window) const { return d->floated.count(window) != 0; }

void Host::windowGone(uint64_t window) { d->floated.erase(window); }

std::vector<Command> Host::commands() const {
    std::vector<Command> out;
    for (auto &p : d->plugins) {
        if (!p->alive()) continue;
        for (const auto &c : p->pkg.manifest.commands) {
            Command o;
            o.qualified = p->id() + "/" + c.id;
            o.title = c.title;
            o.plugin = p->pkg.manifest.name;
            o.keys = c.keys;
            if (auto u = d->unbound.find(o.qualified); u != d->unbound.end()) o.unbound = u->second;
            else o.bound = !c.keys.empty();
            out.push_back(std::move(o));
        }
    }
    return out;
}

std::string Host::run(const std::string &qualified, const std::vector<std::string> &args, std::string *reply) {
    const size_t slash = qualified.rfind('/');
    if (slash == std::string::npos) return "commands are <plugin id>/<command id>";
    Instance *p = d->find(qualified.substr(0, slash));
    const std::string cmd = qualified.substr(slash + 1);
    if (!p) return "no plugin " + qualified.substr(0, slash) + " is loaded";
    if (!p->alive()) return "plugin " + p->id() + " isn't running: " + p->error;
    if (!p->pkg.manifest.command(cmd)) return "plugin " + p->id() + " has no command '" + cmd + "'";
    std::vector<swr_str> a;
    for (const auto &s : args) a.push_back(S(s));
    swr_buf out{};
    const swr_status st = call(*p, "run-command", [&] { return swr_plugin_run_command(p->p, S(cmd), a.data(), a.size(), &out); });
    const std::string text = take(out);
    if (st == SWR_OK) {
        if (reply) *reply = text;
        return {};
    }
    if (st == SWR_ERR) return text.empty() ? "failed" : text;
    return st == SWR_TRAP ? "the plugin stopped: " + p->error : "not run";
}

bool Host::key(uint32_t sym, uint32_t mods) {
    if (d->keys.empty()) return false;
    const uint32_t s = shortcuts::normalizeSym(sym);
    const uint32_t m = mods & shortcuts::kModMask;
    auto it = d->keys.find({m, s});
    if (it == d->keys.end()) return false;
    const std::string q = it->second;
    d->env.log(1, "plugin keys: " + q);
    if (const std::string err = run(q, {}); !err.empty()) d->env.log(2, "plugin command " + q + ": " + err);
    return true;
}

std::vector<desktop::DesktopWidgetPlugin *> Host::desktopWidgets() {
    std::vector<desktop::DesktopWidgetPlugin *> out;
    for (auto &p : d->plugins)
        if (p->alive())
            for (auto &c : p->cards) out.push_back(c.get());
    return out;
}

std::vector<bar::BarStylePlugin *> Host::barStyles() const {
    std::vector<bar::BarStylePlugin *> out;
    for (auto &p : d->plugins)
        if (p->alive() && p->error.empty())
            for (auto &s : p->styles) out.push_back(s.get());
    return out;
}

bool Host::ownsBar(const ui::BarView *v) { return dynamic_cast<const WasmBarView *>(v) != nullptr; }

std::string Host::barStyleOf(const ui::BarView *v) {
    const auto *w = dynamic_cast<const WasmBarView *>(v);
    return w ? w->styleId() : std::string();
}

std::vector<BarButton> Host::barButtons() const {
    std::vector<BarButton> out;
    for (auto &p : d->plugins) {
        // An opener (it starts an app) needs no shell part: its package only has to be sound.
        if (!p->alive() && !p->error.empty()) continue;
        for (const auto &w : p->pkg.manifest.barWidgets) {
            if (!p->alive() && w.opens.empty()) continue;
            if (w.slot == "shortcut") continue;  // the bar's shortcuts and the control centre open it, not a status icon
            BarButton b;
            b.key = "ext:" + p->id() + "/" + w.id;
            b.title = w.title;
            b.icon = barIcon(*p, w.icon);
            if (w.shareWithBars)
                if (auto pub = p->published.find(w.id); pub != p->published.end()) b.published = pub->second;
            if (auto f = p->faces.find(w.id); f != p->faces.end()) {
                std::istringstream in(f->second);
                std::string icon;
                std::getline(in, icon, '\t');
                std::getline(in, b.label, '\t');
                std::getline(in, b.badge, '\t');
                if (!icon.empty()) b.icon = barIcon(*p, icon);
            }
            out.push_back(std::move(b));
        }
    }
    return out;
}

std::vector<AppInfo> Host::apps() const {
    std::vector<AppInfo> out;
    for (auto &p : d->plugins) {
        if (!p->alive() && !p->error.empty()) continue;  // as an opener: the package only has to be sound
        const plugins::Manifest &m = p->pkg.manifest;
        if (m.appPart.empty()) continue;
        for (const auto &a : m.apps)
            out.push_back({m.id, a.id, a.title.empty() ? (m.name.empty() ? m.id : m.name) : a.title, a.icon, m.description, p->pkg.dir});
    }
    return out;
}

std::vector<BarButton> Host::shortcuts() const {
    std::vector<BarButton> out;
    for (auto &p : d->plugins) {
        if (!p->error.empty()) continue;  // an opener needs only a sound package (no shell part)
        for (const auto &w : p->pkg.manifest.barWidgets) {
            if (w.slot != "shortcut") continue;
            BarButton b;
            b.key = "ext:" + p->id() + "/" + w.id;
            b.title = w.title;
            b.icon = barIcon(*p, w.icon);
            out.push_back(std::move(b));
        }
    }
    return out;
}

bool Host::barClick(const std::string &key, const ui::hero::Launch &from) {
    if (key.rfind("ext:", 0) != 0) return false;
    const size_t slash = key.find('/', 4);
    if (slash == std::string::npos) return true;
    Instance *inst = d->find(key.substr(4, slash - 4));
    if (!inst || !inst->error.empty()) return true;
    const std::string widget = key.substr(slash + 1);
    const plugins::BarWidgetDecl *decl = nullptr;
    for (const auto &w : inst->pkg.manifest.barWidgets)
        if (w.id == widget) decl = &w;
    if (decl && !decl->opens.empty()) {
        openApp(*inst, decl->opens, from);
        return true;
    }
    if (!inst->alive()) return true;
    if (!decl || !decl->hasPopout) return true;
    ui::Gpu *gpu = d->env.gpu();
    if (!gpu) return true;
    // Its own button again: it closes (the press outside already closed it: nothing reopens).
    const bool pressedShut = d->pressClosed == key && d->env.nowMs() - d->pressClosedAt < 1500;
    d->pressClosed.clear();
    if (pressedShut) return true;
    const bool wasThis = d->popout && d->popout->key() == key && d->popout->isOpen();
    if (d->popout) d->popout->close();
    if (!wasThis) {
        if (!d->framed) d->frame.theme = d->env.theme(), d->frame.radius = d->env.windowRadius(), d->frame.scale = d->env.scale();
        d->popout = std::make_unique<Popout>(d->env.msHost(), *gpu, d->env.dnd(), *inst, *decl);
        d->popout->open(d->frame, from);
    }
    d->env.popoutsChanged();
    return true;
}

bool Host::popoutHeld() const { return d->popout && (d->popout->isOpen() || d->popout->canvas()); }
bool Host::popoutOpen() const { return d->popout && d->popout->isOpen(); }

bool Host::opensPopout(const std::string &key) const {
    for (const auto &inst : d->plugins)
        if (inst->alive())
            for (const auto &w : inst->pkg.manifest.barWidgets)
                if (key == "ext:" + inst->id() + "/" + w.id) return w.hasPopout && w.opens.empty() && !(popoutOpen() && d->popout->key() == key);
    return false;
}

void Host::dragOpen(const std::string &key, const ui::hero::Launch &from) {
    // The press that began the drag may have closed this very popout: that was no click on its button.
    d->pressClosed.clear();
    if (opensPopout(key)) barClick(key, from);
}

ms_rect Host::popoutBox() const { return d->popout ? d->popout->box() : ms_rect{}; }

void Host::popoutFrame(const ui::PopoutFrame &f) {
    d->frame = f;
    d->framed = true;
    if (d->popout) d->popout->update(f);
}

void Host::popoutGlass(uint32_t material) {
    if (d->popout) d->popout->setGlass(material);
}

void Host::popoutPointer(double x, double y) {
    if (d->popout) d->popout->pointer(x, y);
}

bool Host::popoutButton(uint32_t button, bool pressed) {
    if (!d->popout) return false;
    const bool was = d->popout->isOpen();
    const bool took = d->popout->button(button, pressed);
    if (was && !d->popout->isOpen()) {
        if (pressed) d->pressClosed = d->popout->key(), d->pressClosedAt = d->env.nowMs();
        d->env.popoutsChanged();
    }
    return took;
}

bool Host::popoutKey(uint32_t sym, uint32_t mods, uint32_t keyChar) {
    if (!d->popout || !d->popout->isOpen()) return false;
    struct KeyChar {  // what the key types with the layout applied, for the text fields
        explicit KeyChar(uint32_t c) { kit::setKeyChar(c); }
        ~KeyChar() { kit::setKeyChar(0); }
    } guard(keyChar);
    const bool took = d->popout->key(sym, mods);
    if (!d->popout->isOpen()) d->env.popoutsChanged();
    return took;
}

bool Host::popoutSettled(ms_handle node) { return d->popout && d->popout->settled(node); }

bool Host::popoutPaint(ms_handle node, const ms_canvas_target &t) {
    if (!d->popout || !node || node != d->popout->canvas()) return false;
    d->popout->paint(t);
    return true;
}

void Host::closePopout() {
    if (!d->popout || !d->popout->isOpen()) return;
    d->popout->close();
    d->env.popoutsChanged();
}

std::string Host::msg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb, id;
    in >> verb >> id;
    auto status = [&](const Instance &p) {
        return p.error.empty() ? std::string(p.alive() ? "running" : "loaded") + (p.offline ? " (offline)" : "") : "stopped: " + p.error;
    };
    if (verb == "popout") {  // popout [close]: the bar widget popout's state
        if (id == "close") closePopout();
        if (!d->popout || !d->popout->isOpen()) return "no popout open";
        const ms_rect b = d->popout->box();
        return d->popout->key() + " open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h);
    }
    if (verb.empty() || verb == "list") {
        std::ostringstream o;
        d->enabled.load();
        for (const auto &pkg : plugins::discover()) {
            const std::string &pid = pkg.manifest.id;
            o << pid << ' ' << pkg.manifest.version << (pkg.system ? " (system)" : pkg.preinstalled ? (pkg.image.empty() ? " (preinstalled)" : " (preinstalled, updated)") : "") << ": ";
            if (const Instance *p = d->find(pid)) o << status(*p);
            else if (!pkg.error.empty()) o << "broken: " << pkg.error;
            else o << (d->enabled.enabled(pid) ? "enabled, not loaded" : "disabled");
            o << '\n';
        }
        const std::string s = o.str();
        return s.empty() ? "no plugins installed (" + plugins::packageRoots().front() + ")" : s;
    }
    if (verb == "enable" || verb == "disable") {
        d->enabled.load();
        const plugins::Package *pkg = nullptr;
        const auto all = plugins::discover();
        for (const auto &p : all)
            if (p.manifest.id == id) pkg = &p;
        if (!pkg) return "no package " + id;
        if (verb == "enable") {  // everything it asks (Settings will ask first), its Files menu entries too
            d->enabled.enable(id, pkg->manifest.permissions, pkg->manifest.net);
            std::vector<std::string> acts;
            for (const auto &a : pkg->manifest.fileActions) acts.push_back(a.id);
            d->enabled.setFileActions(id, std::move(acts));
        }
        else d->enabled.disable(id);
        if (!d->enabled.save()) return "could not write " + plugins::enabledPath();
        poll(true);  // the answer says how it went
        if (Instance *p = d->find(id)) return id + ": " + status(*p);
        return id + ": " + (verb == "enable" ? "enabled" : "disabled");
    }
    if (verb == "reload") {
        Instance *p = d->find(id);
        if (!p) return "no plugin " + id + " is loaded";
        d->unloadOne(*p, true);
        std::unique_ptr<Instance> gone;
        for (auto it = d->plugins.begin(); it != d->plugins.end(); ++it)
            if (it->get() == p) {
                gone = std::move(*it);
                d->plugins.erase(it);
                break;
            }
        d->env.contributionsChanged();
        gone.reset();
        for (const auto &pkg : plugins::discover())
            if (pkg.manifest.id == id) d->load(pkg);
        d->rebind();
        d->env.contributionsChanged();
        d->env.barChanged();
        p = d->find(id);
        return id + ": " + (p ? status(*p) : std::string("gone"));
    }
    if (verb == "log" || verb == "info") {
        const Instance *p = d->find(id);
        if (!p) return "no plugin " + id + " is loaded";
        std::ostringstream o;
        if (verb == "info") {
            const auto &m = p->pkg.manifest;
            o << m.name << ' ' << m.version << " (" << p->pkg.dir << ")\n" << status(*p) << "\npermissions:";
            for (const auto &n : plugins::permNames(p->perms)) o << ' ' << n;
            o << "\ncommands: " << m.commands.size() << ", rules: " << m.windowRules.size() << " + " << p->rules.size()
              << " at run time, bar widgets: " << m.barWidgets.size() << ", desktop widgets: " << m.desktopWidgets.size() << ", timers: " << p->timers.size()
              << '\n';
            for (const auto &c : commands())
                if (c.qualified.rfind(id + "/", 0) == 0)
                    o << "  " << c.qualified << " \"" << c.title << "\"" << (c.keys.empty() ? "" : " " + c.keys + (c.bound ? "" : " (unbound: " + c.unbound + ")"))
                      << '\n';
            for (const auto &[wid, face] : p->faces) o << "  face " << wid << ": " << face << '\n';
            return o.str();
        }
        for (const auto &l : p->logTail) o << l << '\n';
        return o.str().empty() ? "nothing logged" : o.str();
    }
    if (verb == "run") {
        std::vector<std::string> a;
        for (std::string s; in >> s;) a.push_back(s);
        std::string reply;
        const std::string err = run(id, a, &reply);
        return err.empty() ? (reply.empty() ? "ok" : reply) : "error: " + err;
    }
    if (verb == "rules") {
        std::ostringstream o;
        for (auto &p : d->plugins) {
            if (p->perms & plugins::PermWmRules)
                for (const auto &r : p->pkg.manifest.windowRules)
                    o << p->id() << " manifest: app " << r.appId.value_or("*") << " title " << r.title.value_or("*") << (r.floating ? (*r.floating ? " floating" : " tiled") : "")
                      << '\n';
            for (const auto &[rid, r] : p->rules)
                o << p->id() << " #" << rid << ": app " << r.appId.value_or("*") << " title " << r.title.value_or("*")
                  << (r.effect.floating ? (*r.effect.floating ? " floating" : " tiled") : "") << '\n';
        }
        o << "floated windows:";
        for (uint64_t w : d->floated) o << ' ' << w;
        return o.str();
    }
    return "usage: pkg [list | enable <id> | disable <id> | reload <id> | info <id> | log <id> | run <id>/<command> [args] | rules]";
}

}  // namespace stillwater::ext
