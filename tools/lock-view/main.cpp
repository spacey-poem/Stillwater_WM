// stillwater-lock-view --fd N [--confine]: draws a lock screen package's lock part (sdk/wit/lock.wit) for stillwater-lock,
// which starts it and shows its frames (protocol.md; docs/plugins.md "Lock screens").
//
// It is told what is typed while the person has it shown, so what the plugin sees must not leave: the lock world
// has no storage, files, network or launches; a settings write is refused; what the plugin logs is dropped, and a
// crash is reported without its text. Like the lock it can't be traced and leaves no core dump.
//
// --confine: for the login screen, before that person signed in (docs/split-plan.md, section 16). It runs as the display's account then,
// with their look laid out as its $HOME, and shuts itself off from everything else first (confine.hpp).
//
// It ends (and the lock goes back to its own look) when the plugin traps or is slow too often, when it can't be
// loaded, and when the lock goes.
#include "../app-host/compiled.hpp"
#include "confine.hpp"
#include "target.hpp"

#include "ext/swr_dl.hpp"
#include "plugins/checked_code.hpp"
#include "plugins/draw.hpp"
#include "plugins/feeds.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"
#include "ui/bar_theme.hpp"
#include "ui/draw_util.hpp"
#include "util/i18n.hpp"
#include "util/icons.hpp"
#include "util/json.hpp"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <poll.h>
#include <sstream>
#include <string>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <vector>

namespace plugins = stillwater::plugins;
namespace draw = stillwater::plugins::draw;
namespace ui = stillwater::ui;
namespace kit = stillwater::ui::kit;
namespace json = stillwater::json;
using draw::S;
using draw::str;

namespace {

constexpr size_t kMessage = 256 * 1024;
constexpr uint32_t kDeadlineMs = 250, kFirstMs = 2500;  // a call's; loading's and the first paint's
constexpr float kSlowPaintMs = 60;
constexpr int kSlowPaints = 12;  // that many more slow than quick ones: it can't keep up
constexpr uint32_t kActMs = 500;  // system.act answers input (ext/ext_internal.hpp)
constexpr int kBuffers = 3;
constexpr int kMaxSide = 16384;

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}
// STILLWATER_LOCK_VIEW_PROFILE: how long since the process started.
void stage(const char *what) {
    static const bool on = std::getenv("STILLWATER_LOCK_VIEW_PROFILE") != nullptr;
    if (!on) return;
    timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    static const uint64_t first = monoMs();
    std::fprintf(stderr, "stillwater-lock-view: %s after %llu ms (cpu %lld)\n", what, static_cast<unsigned long long>(monoMs() - first), static_cast<long long>(t.tv_sec * 1000 + t.tv_nsec / 1000000));
}


[[noreturn]] void giveUp(const std::string &why) {
    std::fprintf(stderr, "stillwater-lock-view: %s\n", why.c_str());
    std::fflush(stderr);
    _exit(1);  // nothing here is worth a tidy end, and a stuck driver mustn't keep the look up
}

struct Item {
    std::string id, art;
    std::vector<std::pair<std::string, std::string>> fields;
};
struct Part {
    uint64_t stampMs = 0;
    std::vector<Item> items;
};

void putText(std::string &b, const std::string &s) {
    const uint32_t n = uint32_t(s.size());
    b.append(reinterpret_cast<const char *>(&n), 4);
    b += s;
}

struct Screen {
    int id = 0;
    int w = 0, h = 0, pw = 0, ph = 0;  // logical, pixels
    float scale = 1;
    draw::Surface s;
    kit::Ui ui;
    std::unique_ptr<lockview::Target> target;
    lockview::Buffer buffers[kBuffers];
    bool announced[kBuffers] = {};
    bool dirty = true, ready = true;  // ready: the lock can show a frame
    int64_t minute = -1;              // the last frame's
    bool pressed = false, inside = false;
    float px = 0, py = 0;
};

class View : public draw::Owner {
public:
    View(int fd, plugins::Package pkg, std::string screen, uint32_t perms, std::string wasm)
        : fd_(fd), pkg_(std::move(pkg)), screenId_(std::move(screen)), perms_(perms), wasm_(std::move(wasm)) {}
    void run();

    // draw::Owner
    draw::Surface *surface(uint64_t cookie) const override {
        for (auto &s : screens_)
            if (reinterpret_cast<uint64_t>(&s->s) == cookie) return &s->s;
        return nullptr;
    }
    const ui::Theme &theme() const override { return theme_; }
    bool blinded() const override { return false; }  // a lock screen is confined (package.hpp)
    float windowRadius() const override { return 12; }
    float scale() const override { return screens_.empty() ? 1.f : screens_.front()->scale; }
    ui::Gpu *gpu() const override { return &graphics_->gpu(); }
    uint64_t nowMs() const override { return monoMs(); }
    std::string appIconPath(const std::string &appId) const override { return stillwater::iface::iconPathLocal(appId); }
    swr_status call(const char *what, const std::function<swr_status()> &f) override;
    void log(int severity, const std::string &line) override {
#ifdef MYSHELL_DEV_OVERRIDES
        if (std::getenv("STILLWATER_LOCK_VIEW_LOG")) std::fprintf(stderr, "stillwater-lock-view[%d]: %s\n", severity, line.c_str());
#endif
    }
    void frameWanted(draw::Surface &s) override { mark(s); }
    void closeWanted(draw::Surface &) override {}

    int32_t system(uint32_t op, std::string_view in, swr_out *out);

    struct Timer {
        uint64_t due;
        uint32_t every;
        bool repeat;
    };
    std::map<uint32_t, Timer> timers;
    uint32_t nextTimer = 1;
    std::unique_ptr<plugins::SettingsStore> settings;

private:
    void load();
    void message(const std::string &m);
    void output(int id, int w, int h, float scale);
    void part(const std::string &json);
    void pointer(std::istringstream &in);
    void paint(Screen &s);
    void changed(const std::string &key);
    void pointerCall(Screen &s, swr_pointer_event e);
    void send(const std::string &m, int fd = -1);
    void clockArm();
    void allowAct() {
        const uint64_t now = monoMs();
        actsLeft_ = std::min(2u, (now < actsUntil_ ? actsLeft_ : 0u) + 1), actsUntil_ = now + kActMs;
    }
    bool takeAct() { return monoMs() < actsUntil_ && actsLeft_ > 0 ? (--actsLeft_, true) : false; }
    Screen *screen(int id) {
        for (auto &s : screens_)
            if (s->id == id) return s.get();
        return nullptr;
    }
    void mark(draw::Surface &s) {
        for (auto &x : screens_)
            if (&x->s == &s) x->dirty = true;
    }
    void markAll() {
        for (auto &x : screens_) x->dirty = true;
    }

    int fd_;
    plugins::Package pkg_;
    std::string screenId_;
    uint32_t perms_;
    std::string wasm_;
    ui::Theme theme_;
    std::unique_ptr<lockview::Graphics> graphics_;
    swr_host table_{};
    std::vector<std::unique_ptr<Screen>> screens_;
    std::map<std::string, Part> parts_;
    std::vector<std::pair<std::string, sk_sp<SkImage>>> covers_;
    bool inCall_ = false;
    uint32_t actsLeft_ = 0;
    uint64_t actsUntil_ = 0;
    int slow_ = 0, painted_ = 0;
    int clock_ = -1;
};

View &V(void *ctx) { return static_cast<View &>(*static_cast<draw::Owner *>(ctx)); }

uint32_t cbTimerStart(void *ctx, uint32_t ms, int32_t repeat) {
    View &v = V(ctx);
    if (v.timers.size() >= 64) return 0;
    const uint32_t id = v.nextTimer++, every = std::max<uint32_t>(ms, 16);
    v.timers[id] = {monoMs() + every, every, repeat != 0};
    return id;
}
void cbTimerCancel(void *ctx, uint32_t id) { V(ctx).timers.erase(id); }
int32_t cbOpenUrl(void *, swr_str, swr_out *err) { return swr_out_str(err, S("not from a lock screen")), 1; }
int32_t cbSettingsGet(void *ctx, swr_str key, swr_out *out) {
    const auto v = V(ctx).settings->get(str(key));
    if (!v) return 0;
    swr_value o{};
    o.kind = uint32_t(v->kind), o.boolean = v->b, o.integer = v->i, o.number = v->n, o.text = S(v->s);
    swr_out_value(out, &o);
    return 1;
}
int32_t cbSettingsSet(void *, swr_str, const swr_value *, swr_out *err) { return swr_out_str(err, S("a lock screen only reads its settings")), 1; }
void cbLog(void *ctx, uint32_t severity, swr_str message) { V(ctx).log(int(severity), str(message)); }
void cbLocale(void *, swr_out *out) {
    const std::string l = stillwater::i18n::activeLocale();
    swr_out_str(out, S(l));
}
int32_t cbIsRtl(void *) { return stillwater::i18n::activeRtl() ? 1 : 0; }
int32_t cbSystem(void *ctx, uint32_t op, swr_bytes in, swr_out *out) {
    return V(ctx).system(op, {reinterpret_cast<const char *>(in.ptr), in.ptr ? in.len : 0}, out);
}

swr_status View::call(const char *what, const std::function<swr_status()> &f) {
    if (!p || inCall_) return SWR_BAD_ARG;
    inCall_ = true;
    const swr_status st = f();
    inCall_ = false;
    if (st == SWR_TRAP || st == SWR_DEAD) giveUp("the lock screen crashed or hung in " + std::string(what));
    return st;
}

void View::send(const std::string &m, int fd) {
    msghdr h{};
    iovec v{const_cast<char *>(m.data()), m.size()};
    h.msg_iov = &v, h.msg_iovlen = 1;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        h.msg_control = control, h.msg_controllen = sizeof control;
        cmsghdr *c = CMSG_FIRSTHDR(&h);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t n;
    do n = ::sendmsg(fd_, &h, MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    if (n < 0) _exit(0);  // the lock is gone
}

// What a lock screen may read, from what the lock last said of each part; the lock leaves out what isn't its
// to know (app names while locked).
int32_t View::system(uint32_t op, std::string_view in, swr_out *out) {
    if (op == SWR_SYSTEM_READ) {
        const std::string name(in);
        if (name != "lock" && name != "accounts") {
            const uint32_t needs = plugins::systemPartNeeds(name);
            if (!needs || (perms_ & needs) != needs) return -1;
        }
        const auto it = parts_.find(name);
        std::string b;
        if (it != parts_.end())
            for (const Item &i : it->second.items) {
                std::vector<std::pair<std::string, std::string>> f = i.fields;
                if (name == "players") {  // where it is now, not when it was told
                    auto get = [&](const char *k) -> std::string * {
                        for (auto &[key, v] : f)
                            if (key == k) return &v;
                        return nullptr;
                    };
                    const std::string *playing = get("playing"), *length = get("length");
                    if (std::string *at = get("position"); at && playing && *playing == "true") {
                        const double most = length ? std::atof(length->c_str()) : 0, now = std::atof(at->c_str()) + double(monoMs() - std::min(monoMs(), it->second.stampMs)) / 1000;
                        *at = std::to_string(most > 0 ? std::min(most, now) : now);
                    }
                }
                putText(b, i.id);
                const uint32_t n = uint32_t(std::min<size_t>(f.size(), 32));
                b.append(reinterpret_cast<const char *>(&n), 4);
                for (uint32_t k = 0; k < n; ++k) putText(b, f[k].first), putText(b, f[k].second);
            }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        if (!b.empty()) explicit_bzero(b.data(), b.size());
        return 0;
    }
    if (op == SWR_SYSTEM_COVER) {
        if (!(perms_ & plugins::PermMediaRead)) return -1;
        std::string file;
        for (const Item &i : parts_["players"].items)
            if (i.id == in) file = i.art;
        if (file.empty()) return -1;
        auto it = std::find_if(covers_.begin(), covers_.end(), [&](const auto &c) { return c.first == file; });
        if (it == covers_.end()) {
            sk_sp<SkImage> img = ui::loadArt("file://" + file, 512);  // the interface layer's own PNG, never the player's file
            if (!img) return -1;
            if (covers_.size() >= 6) covers_.erase(covers_.begin());
            covers_.emplace_back(file, std::move(img));
            it = covers_.end() - 1;
        }
        const swr_cookie cookie = draw::giveImage(*this, it->second);
        if (!cookie) return -1;
        const uint32_t size[2] = {uint32_t(it->second->width()), uint32_t(it->second->height())};
        std::string b(reinterpret_cast<const char *>(&cookie), 8);
        b.append(reinterpret_cast<const char *>(size), 8);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    if (op != SWR_SYSTEM_ACT || in.size() < 8) return -1;
    double value = 0;
    std::memcpy(&value, in.data(), 8);
    size_t at = 8;
    std::string action, target;
    if (!plugins::unpackText(in, at, action, 32) || !plugins::unpackText(in, at, target, 64)) return -1;
    if (!std::isfinite(value) || (action + target).find_first_of("\t\n") != std::string::npos) return 0;
    if (!plugins::lockActionAllowed(perms_, action) || !takeAct()) return log(2, "act " + action + " refused"), 0;
    char num[32];
    std::snprintf(num, sizeof num, "%.3f", value);
    send("ACT " + action + "\t" + target + "\t" + num);
    return 1;
}

void View::load() {
    table_.struct_size = sizeof table_;
    draw::fillCallbacks(table_);
    table_.log = cbLog;
    table_.timer_start = cbTimerStart;
    table_.timer_cancel = cbTimerCancel;
    table_.open_url = cbOpenUrl;
    table_.settings_get = cbSettingsGet;
    table_.settings_set = cbSettingsSet;
    table_.locale = cbLocale;
    table_.is_rtl = cbIsRtl;
    table_.system = cbSystem;
    packageDir = pkg_.dir;
    settings = std::make_unique<plugins::SettingsStore>(pkg_.manifest, plugins::settingsPath(pkg_.manifest.id));
    settings->load();
    const std::string wasm = wasm_.empty() ? pkg_.dir + "/" + pkg_.manifest.lockPart : wasm_, assets = pkg_.dir + "/assets";
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.id = S(pkg_.manifest.id);
    cfg.world = SWR_WORLD_LOCK;
    cfg.wasm_path = S(wasm);
    cfg.assets_dir = S(assets);
    cfg.permissions = perms_;
    cfg.memory_mib = std::min(pkg_.manifest.memoryMiB ? pkg_.manifest.memoryMiB : 64u, 256u);
    cfg.deadline_ms = kDeadlineMs;
    cfg.slow_ms = 1000;
    swr_buf err{};
    p = swr_plugin_load(&cfg, &table_, static_cast<draw::Owner *>(this), &err);
    if (!p) giveUp("can't load it: " + std::string(err.ptr ? err.ptr : ""));  // the runtime's words: nothing of the plugin's ran
    swr_buf_free(&err);
    swr_buf ierr{};
    const swr_status st = call("init", [&] { return swr_plugin_init(p, nullptr, &ierr); });
    if (st != SWR_OK) giveUp("its init failed");
    swr_buf_free(&ierr);
}

void View::output(int id, int w, int h, float scale) {
    if (w <= 0 || h <= 0 || !(scale > 0.2f && scale < 16)) return;
    Screen *s = screen(id);
    if (!s) {
        if (screens_.size() >= 16) return;
        auto n = std::make_unique<Screen>();
        n->id = id;
        n->s.kind = draw::Surface::Window;
        n->s.owner = this;
        n->s.widget = screenId_;
        n->s.serial = draw::nextSurfaceSerial();
        n->target = std::make_unique<lockview::Target>(*graphics_);
        s = n.get();
        screens_.push_back(std::move(n));
        s->s.wake = [s] { s->dirty = true; };
    }
    s->w = w, s->h = h, s->scale = scale;
    const int pw = std::max(1, int(std::ceil(w * double(scale)))), ph = std::max(1, int(std::ceil(h * double(scale))));
    if (pw > kMaxSide || ph > kMaxSide) giveUp("too large a monitor");
    if (pw != s->pw || ph != s->ph) {
        s->pw = pw, s->ph = ph;
        s->target->resize(pw, ph);
        for (int i = 0; i < kBuffers; ++i) s->buffers[i].drop(), s->announced[i] = false;  // the lock drops its own on OUT
    }
    s->dirty = s->ready = true;
    s->s.w = float(w), s->s.h = float(h);
    if (!s->s.obj) {
        const swr_status st = call("screen", [&] { return swr_screen_new(p, S(screenId_), reinterpret_cast<swr_cookie>(&s->s), &s->s.obj); });
        if (st != SWR_OK || !s->s.obj) giveUp("it made no screen");
    }
}

void View::changed(const std::string &key) {
    swr_value v{};
    v.kind = SWR_VALUE_BOOLEAN, v.boolean = 1;
    call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
    markAll();
}

void View::part(const std::string &text) {
    const json::Value v = json::parse(text);
    const std::string name = v.str("part");
    if (name.empty()) return;
    Part next;
    next.stampMs = uint64_t(v.num("stampMs"));
    if (const json::Value *items = v.get("items"); items && items->isArray())
        for (const json::Value &i : items->a) {
            Item it{i.str("id"), i.str("art"), {}};
            if (const json::Value *f = i.get("f"); f && f->isArray())
                for (const json::Value &kv : f->a)
                    if (kv.a.size() == 2) it.fields.emplace_back(kv.a[0].s, kv.a[1].s);
            next.items.push_back(std::move(it));
        }
    parts_[name] = std::move(next);
    changed("system:" + name);
}

void View::pointerCall(Screen &s, swr_pointer_event e) {
    call("pointer", [&] { return swr_obj_pointer(p, s.s.obj, &e, nullptr); });
}

void View::pointer(std::istringstream &in) {
    int id = 0;
    char kind = 0;
    float x = 0, y = 0, dy = 0, dx = 0;
    uint32_t button = 0;
    in >> id >> kind >> x >> y >> button >> dy >> dx;
    Screen *s = screen(id);
    if (!in || !s) return;
    s->px = x, s->py = y;
    swr_pointer_event e{};
    e.pos = {x, y};
    switch (kind) {
    case 'l':
        s->ui.pointerLeave();
        s->pressed = s->inside = false;
        e.kind = SWR_POINTER_LEAVE;
        pointerCall(*s, e);
        s->dirty = true;
        return;
    case 'e':
    case 'm':
        s->ui.pointerMove(x, y);
        if (s->pressed) {
            allowAct();
            if (const kit::Event ev = s->ui.drag()) draw::surfaceEvent(s->s, ev);
        }
        e.kind = s->inside ? SWR_POINTER_MOTION : SWR_POINTER_ENTER;
        s->inside = true;
        pointerCall(*s, e);
        if (s->ui.takeDirty()) s->dirty = true;
        return;
    case 'p':
    case 'r': {
        allowAct();
        s->ui.pointerMove(x, y);
        const kit::Event ev = kind == 'p' ? s->ui.press(button) : s->ui.release(button);
        s->pressed = kind == 'p';
        if (!ev.id.empty()) draw::surfaceEvent(s->s, ev);
        s->ui.takeDirty();
        s->dirty = true;
        return;
    }
    case 's':
        allowAct();
        if (dy && draw::surfaceScroll(s->s, x, y, dy)) return;
        e.kind = SWR_POINTER_SCROLL, e.dx = dx, e.dy = dy;
        pointerCall(*s, e);
        return;
    }
}

void View::message(const std::string &m) {
    std::istringstream in(m);
    std::string what;
    in >> what;
    if (what == "PART") {
        part(m.substr(5));
    } else if (what == "PTR") {
        pointer(in);
    } else if (what == "KEY") {
        int id = 0;
        uint32_t sym = 0, mods = 0;
        in >> id >> sym >> mods;
        if (Screen *s = screen(id)) allowAct(), draw::surfaceKey(s->s, sym, mods & 15u, {}), s->dirty = true;
    } else if (what == "FRAME") {
        int id = 0;
        in >> id;
        if (Screen *s = screen(id)) s->ready = true;
    } else if (what == "FREE") {
        int id = 0, n = -1;
        in >> id >> n;
        if (Screen *s = screen(id); s && n >= 0 && n < kBuffers) s->buffers[n].busy = false;
    } else if (what == "OUT") {
        int id = 0, w = 0, h = 0;
        float scale = 1;
        in >> id >> w >> h >> scale;
        if (in) output(id, w, h, scale);
    } else if (what == "GONE") {
        int id = 0;
        in >> id;
        if (Screen *s = screen(id)) {
            const swr_obj obj = s->s.obj;
            call("drop", [&] { return swr_obj_drop(p, obj); });
            screens_.erase(std::find_if(screens_.begin(), screens_.end(), [&](const auto &x) { return x.get() == s; }));
        }
    } else if (what == "DARK") {
        int dark = 0;
        in >> dark;
        ui::setDarkOverride(dark);
        ui::loadTheme(theme_);
        markAll();
    } else if (what == "PING") {
        std::string n;
        in >> n;
        send("PONG " + n);
    }
}

void View::paint(Screen &s) {
    int n = 0;
    while (n < kBuffers && s.buffers[n].busy) ++n;
    if (n == kBuffers) return;  // FREE brings us back
    lockview::Buffer &b = s.buffers[n];
    if (!b.data && !b.make(s.pw, s.ph)) giveUp("no memory for a frame");
    const timespec t0 = [] { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t; }();
    s.dirty = false;
    const int64_t minute = ::time(nullptr) / 60;
    SkSurface *to = s.target->begin(b);
    if (!to) giveUp("can't draw");
    SkCanvas *c = to->getCanvas();
    c->save();
    c->clear(SK_ColorBLACK);
    c->scale(float(s.pw) / float(s.w), float(s.ph) / float(s.h));
    const float W = float(s.w), H = float(s.h);
    s.s.w = W, s.s.h = H;
    s.ui.begin(c, graphics_->gpu(), theme_, monoMs(), windowRadius(), W, H);
    const bool ok = draw::paintSurface(s.s, s.ui, {0, 0, W, H});
    s.ui.end();
    c->restore();
    draw::flushScrollTiles(s.s, to);
    if (!ok || !s.target->end(b)) giveUp("its paint failed");
    if (s.ui.moving() || s.s.wantsFrame) s.dirty = true;
    if (!s.announced[n]) {
        send("BUF " + std::to_string(s.id) + ' ' + std::to_string(n) + ' ' + std::to_string(s.pw) + ' ' + std::to_string(s.ph), b.fd);
        s.announced[n] = true;
    }
    b.busy = true;
    if (s.minute < 0) stage("first frame");
    s.ready = false;
    s.minute = minute;
    send("SHOW " + std::to_string(s.id) + ' ' + std::to_string(n) + ' ' + std::to_string(minute));
    timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const float ms = float(t1.tv_sec - t0.tv_sec) * 1000 + float(t1.tv_nsec - t0.tv_nsec) / 1e6f;
    if (std::getenv("STILLWATER_LOCK_VIEW_PROFILE")) std::fprintf(stderr, "stillwater-lock-view: frame %.2f ms\n", ms);
    if (++painted_ > 3) {  // the first ones fill caches
        slow_ = ms > kSlowPaintMs ? slow_ + 1 : std::max(0, slow_ - 1);
        if (slow_ >= kSlowPaints) giveUp("it is too slow");
    }
}

// The next minute, and at once when the clock is set (waking counts as that).
void View::clockArm() {
    itimerspec t{};
    t.it_value.tv_sec = (::time(nullptr) / 60 + 1) * 60;
    ::timerfd_settime(clock_, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &t, nullptr);
}

void View::run() {
    ui::loadTheme(theme_);
    plugins::syncGlobalUiLanguage();
    stage("theme");
    graphics_ = std::make_unique<lockview::Graphics>();
    stage("graphics");
    graphics_->gpu().setUiFamily(theme_.font);
    clock_ = ::timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    clockArm();
    // Not prepared yet (just turned on, or a new runtime): compiled here this once, and by the service for the next lock.
    const std::string part = wasm_.empty() ? pkg_.dir + "/" + pkg_.manifest.lockPart : wasm_;
    if (!swr_has_compiled(S(part))) swapp::requestCompiledLater(part);
    load();
    stage("loaded");
    send("READY");
    std::string buf(kMessage, '\0');
    for (;;) {
        int wait = -1;
        const uint64_t now = monoMs();
        for (const auto &[id, t] : timers) {
            const int left = t.due <= now ? 0 : int(std::min<uint64_t>(t.due - now, 60000));
            wait = wait < 0 ? left : std::min(wait, left);
        }
        for (const auto &s : screens_)
            if (s->dirty && (s->ready || s->minute != ::time(nullptr) / 60) && std::any_of(std::begin(s->buffers), std::end(s->buffers), [](const auto &b) { return !b.busy; })) wait = 0;
        pollfd f[2] = {{fd_, POLLIN, 0}, {clock_, POLLIN, 0}};
        if (::poll(f, 2, wait) < 0 && errno != EINTR) giveUp("poll");
        if (f[0].revents) {
            for (;;) {
                const ssize_t n = ::recv(fd_, buf.data(), buf.size(), MSG_DONTWAIT);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && errno == EAGAIN) break;
                if (n <= 0) _exit(0);
                std::string m(buf.data(), size_t(n));
                explicit_bzero(buf.data(), size_t(n));
                message(m);
                explicit_bzero(m.data(), m.size());
            }
        }
        if (f[1].revents) {
            uint64_t n;
            [[maybe_unused]] const ssize_t r = ::read(clock_, &n, sizeof n);
            clockArm();
            markAll();
        }
        std::vector<uint32_t> due;
        for (const auto &[id, t] : timers)
            if (t.due <= monoMs()) due.push_back(id);
        for (uint32_t id : due) {
            auto it = timers.find(id);
            if (it == timers.end()) continue;
            if (it->second.repeat) it->second.due = monoMs() + it->second.every;
            else timers.erase(it);
            call("timer", [&] { return swr_plugin_timer(p, id); });
        }
        for (auto &s : screens_)
            if (s->dirty && (s->ready || s->minute != ::time(nullptr) / 60)) paint(*s);
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (::access("/etc/stillwater/allow-core-dumps", F_OK) != 0) ::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    const rlimit none{0, 0};
    ::setrlimit(RLIMIT_CORE, &none);
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    ::signal(SIGPIPE, SIG_IGN);
    stage("main");
    const bool confined = argc == 4 && std::strcmp(argv[3], "--confine") == 0;
    if ((argc != 3 && !confined) || std::strcmp(argv[1], "--fd") != 0) giveUp("started by stillwater-lock only");
    const int fd = std::atoi(argv[2]);
    int type = 0;
    socklen_t len = sizeof type;
    if (fd < 3 || ::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 || type != SOCK_SEQPACKET) giveUp("no socket");

    if (confined) {
        const char *home = std::getenv("HOME");
        if (const std::string why = lockview::confine(home ? home : ""); !why.empty()) giveUp("it can't be shut off (" + why + ")");
    }

    const plugins::LockChoice want = plugins::lockChoice();
    plugins::EnabledList list;
    list.load();
    for (plugins::Package &pkg : plugins::discover()) {
        if (pkg.manifest.id != want.package) continue;
        if (!pkg.error.empty()) giveUp(pkg.error);
        const auto &all = pkg.manifest.lockScreens;
        if (pkg.manifest.lockPart.empty() || std::none_of(all.begin(), all.end(), [&](const auto &l) { return l.id == want.screen; }))
            giveUp("'" + want.package + "' has no lock screen '" + want.screen + "'");
        if (!list.enabled(want.package)) giveUp("'" + want.package + "' isn't turned on");
        if (!stillwater::ext::runtimeLoaded()) giveUp("no plugin runtime");
        std::string wasm, publisher;
        if (const std::string why = plugins::checkedCode(pkg, &plugins::Manifest::lockPart, wasm, publisher); !why.empty()) giveUp(why);
        swapp::useCompiled();
        View v(fd, pkg, want.screen, list.granted(want.package) & pkg.manifest.permissions, wasm);
        v.run();
    }
    giveUp("'" + want.package + "' isn't installed");
}
