#include "app.hpp"
#include "compiled.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/storage_client.hpp"
#include "util/i18n.hpp"
#include "util/json.hpp"

#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkFont.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <chrono>
#include <systemd/sd-bus.h>

#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iostream>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

extern char **environ;

namespace swapp {

namespace plugins = stillwater::plugins;
using draw::S;
using draw::str;

namespace {

constexpr uint32_t kMinTimerMs = 16;
constexpr uint32_t kEscape = 0xff1b;
// The edges don't resize app windows (the system lays them out); the bottom-right corner does: a
// grip with no picture, only the resize pointer. True brings every edge back.
constexpr bool kAllowWindowEdgeResize = false;
constexpr double kGrip = 16;  // the bottom-right corner's grip, logical px square

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

App &A(void *ctx) { return static_cast<App &>(*static_cast<draw::Owner *>(ctx)); }

sd_bus *userBus() {
    static sd_bus *bus = [] {
        sd_bus *b = nullptr;
        return sd_bus_open_user(&b) >= 0 ? b : nullptr;
    }();
    return bus;
}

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

std::string take(swr_buf &b) {
    std::string s = b.ptr ? std::string(b.ptr, b.len) : std::string();
    swr_buf_free(&b);
    return s;
}

// ---- the host callbacks draw.cpp doesn't fill ----

void cbLog(void *ctx, uint32_t severity, swr_str message) { A(ctx).log(int(severity), str(message)); }

uint32_t cbTimerStart(void *ctx, uint32_t ms, int32_t repeat) {
    App &a = A(ctx);
    if (a.timers.size() >= 64) {
        a.log(2, "timer refused: 64 running");
        return 0;
    }
    const uint32_t id = a.nextTimer++;
    const uint32_t every = std::max(ms, kMinTimerMs);
    a.timers[id] = {a.nowMs() + every, every, repeat != 0};
    return id;
}

void cbTimerCancel(void *ctx, uint32_t id) { A(ctx).timers.erase(id); }

// A background run (docs/plugins.md "Background apps") shows nothing: only what the person started may.
constexpr const char *kNoScreen = "not from the background: no window of the app is open";

int32_t cbOpenUrl(void *ctx, swr_str url, swr_out *err) {
    if (!A(ctx).mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), 1;
    std::string why;
    if (A(ctx).outside().start({"xdg-open", str(url)}, -1, why) > 0) return 0;
    swr_out_str(err, S(why));
    return 1;
}

int32_t cbSettingsGet(void *ctx, swr_str key, swr_out *out) {
    App &a = A(ctx);
    if (!a.settings) return 0;
    const auto v = a.settings->get(str(key));
    if (!v) return 0;
    const swr_value sv = toSwr(*v);
    swr_out_value(out, &sv);
    return 1;
}

int32_t cbSettingsSet(void *ctx, swr_str key, const swr_value *value, swr_out *err) {
    App &a = A(ctx);
    const std::string why = a.settings ? a.settings->set(str(key), fromSwr(*value)) : "no settings";
    if (why.empty()) return 0;
    swr_out_str(err, S(why));
    return 1;
}

uint32_t cbNotifySend(void *ctx, swr_str title, swr_str body, swr_str icon) {
    sd_bus *bus = userBus();
    if (!bus) return 0;
    App &a = A(ctx);
    const std::string name = a.manifest().name.empty() ? a.manifest().id : a.manifest().name;
    const std::string t = str(title), b = str(body), i = str(icon);
    sd_bus_message *reply = nullptr;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    uint32_t id = 0;
    if (sd_bus_call_method(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications", "Notify", &e, &reply, "susssasa{sv}i", name.c_str(), 0u,
                           i.c_str(), t.c_str(), b.c_str(), 0, 0, -1) >= 0)
        sd_bus_message_read(reply, "u", &id);
    else
        a.log(2, std::string("notify: ") + (e.message ? e.message : "failed"));
    sd_bus_error_free(&e);
    sd_bus_message_unref(reply);
    return id;
}

void cbNotifyWithdraw(void *ctx, uint32_t id) {
    if (sd_bus *bus = userBus())
        sd_bus_call_method(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                           "org.freedesktop.Notifications", "CloseNotification", nullptr, nullptr, "u", id);
}

int32_t cbLaunchApp(void *ctx, swr_str desktopId, swr_out *err) {
    if (!A(ctx).mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), 1;
    std::string id = str(desktopId);
    if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
    const bool ok = !id.empty() && id.size() <= 255 && id[0] != '-' &&
                    std::all_of(id.begin(), id.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'; });
    std::string why = "not a desktop id";
    if (ok && A(ctx).outside().start({"gtk-launch", id}, -1, why) > 0) return 0;
    swr_out_str(err, S(why));
    return 1;
}

int32_t cbOpenWindow(void *ctx, swr_str windowId, swr_out *err) {
    App &a = A(ctx);
    const std::string id = str(windowId);
    bool known = false;
    for (const auto &ap : a.manifest().apps)
        if (ap.window(id)) known = true;
    if (!known) {
        swr_out_str(err, S("no window '" + id + "' in the manifest"));
        return 1;
    }
    if (!a.mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), 1;
    if (std::find(a.pendingOpen.begin(), a.pendingOpen.end(), id) == a.pendingOpen.end()) a.pendingOpen.push_back(id);
    return 0;
}

void cbQuit(void *ctx) { A(ctx).quitFromApp(); }

int32_t cbFeeds(void *ctx, uint32_t op, swr_bytes in, swr_out *) { return A(ctx).feedsCall(op, in); }

int32_t cbFiles(void *ctx, const swr_files_call *c, swr_out *out, swr_out *err) {
    App &a = A(ctx);
    if (!a.folders || !c) return -1;
    if (c->op == SWR_FILES_PICK) {  // not a folder's: the host's file picker after the call
        auto mode = std::make_unique<FolderPicker::FileMode>();
        mode->title = str(c->path).substr(0, 200);
        std::stringstream types(str(c->path2));
        for (std::string t; std::getline(types, t);)
            if (!t.empty() && mode->types.size() < 64) mode->types.push_back(t.substr(0, 100));
        mode->multiple = c->truncate != 0;
        a.fileRequest = std::move(mode);
        return 0;
    }
    return a.folders->call(*c, out, err, a.folderRequest);
}

int32_t cbClipboard(void *ctx, uint32_t op, swr_bytes data, swr_out *out, swr_out *err) {
    if (!A(ctx).mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), -1;
    return A(ctx).clipboardCall(op, data, out, err);
}

int32_t cbStacks(void *ctx, uint32_t op, swr_bytes data, swr_out *err) { return A(ctx).stacksCall(op, data, err); }

void cbHostLocale(void *, swr_out *out) {
    const std::string loc = stillwater::i18n::activeLocale();
    swr_out_str(out, S(loc));
}

int32_t cbHostIsRtl(void *) { return stillwater::i18n::activeRtl() ? 1 : 0; }

int32_t cbStorageKey(void *ctx, uint8_t *out) { return out ? A(ctx).kvStorageKey(out) : 0; }

}  // namespace

int32_t App::kvStorageKey(uint8_t *out) {
    if (!haveKvKey_) {
        const uint64_t now = nowMs();
        if (now < kvRetryAt_) return 0;
        std::string why;
        if (!stillwater::storage::kvKey(pkg_.manifest.id, false, kvKey_, why)) {
            kvRetryAt_ = now + 10000;
            if (why != kvWhy_) {
                kvWhy_ = why;
                log(2, "KV storage locked: " + why);
            }
            return 0;
        }
        haveKvKey_ = true;
        kvWhy_.clear();
    }
    std::memcpy(out, kvKey_, sizeof kvKey_);
    return 1;
}

namespace {

int32_t cbHttp(void *ctx, const swr_http_call *c, swr_out *out, swr_out *err) {
    App &a = A(ctx);
    if (!c) return -1;
    if (!a.net) {
        swr_out_str(err, S("no hosts approved for this plugin"));
        return -1;
    }
    return a.net->call(*c, out, err);
}

int64_t cbSockets(void *ctx, uint32_t op, uint32_t id, uint32_t n, swr_bytes in, swr_out *out) {
    App &a = A(ctx);
    if (!a.sockets) return swr_out_str(out, S("not allowed")), -1;
    if (op == SWR_SOCKET_ASK && !a.mayShow()) return swr_out_str(out, S(std::string(kNoScreen))), -1;
    if (op == SWR_SOCKET_ASK && a.asksEndpoint()) return swr_out_str(out, S("it is being asked already")), -1;
    return a.sockets->call(op, id, n, in, out);
}

int32_t cbFrame(void *ctx, const swr_frame_call *c, swr_out *out) { return c ? A(ctx).frameCall(*c, out) : -1; }

int32_t cbMedia(void *ctx, const swr_media_call *c, swr_out *out, swr_out *err) {
    App &a = A(ctx);
    if (!c) return -1;
    if (!a.media) {
        swr_out_str(err, S("playback isn't available"));
        return -1;
    }
    return a.media->call(*c, out, err);
}

int32_t cbVideo(void *ctx, const swr_video_call *c, swr_out *err) {
    App &a = A(ctx);
    if (!c) return -1;
    if (!a.video) {
        swr_out_str(err, S("video playback isn't available"));
        return -1;
    }
    if (c->op == SWR_VIDEO_PLAY && !a.mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), -1;
    return a.video->call(*c, err);
}

int64_t cbMontage(void *ctx, uint32_t op, uint32_t id, double x, double y, swr_bytes in, swr_out *out) {
    App &a = A(ctx);
    if (!a.montage) return swr_out_str(out, S(std::string("editing isn't available"))), -1;
    if ((op == SWR_MONTAGE_SHOW || op == SWR_MONTAGE_SHOW_SOURCE || op == SWR_MONTAGE_LISTEN) && !a.mayShow()) return swr_out_str(out, S(std::string(kNoScreen))), -1;
    return a.montage->call(op, id, x, y, in, out);
}

int64_t cbPlayer(void *ctx, uint32_t op, double a, swr_str text, swr_out *out) {
    App &app = A(ctx);
    return app.player ? app.player->call(op, a, str(text), out) : -1;
}

int32_t cbResolver(void *ctx, const swr_resolve_call *c, swr_out *out, swr_out *err) {
    App &a = A(ctx);
    if (!c) return -1;
    if (!a.resolver) {
        swr_out_str(err, S("no hosts were approved for this app"));
        return -1;
    }
    if (c->op == SWR_RESOLVE_SIGN_IN && !a.mayShow()) return swr_out_str(err, S(std::string(kNoScreen))), -1;
    return a.resolver->call(*c, out, err);
}

int64_t stampOf(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

}  // namespace

// ---- App ----

App::App(Display &d, plugins::Package pkg, uint32_t perms, Outside &outside) : outside_(outside), d_(d), pkg_(std::move(pkg)), perms_(perms) {
    packageDir = pkg_.dir;
    stillwater::ui::loadTheme(theme_);
    stillwater::plugins::syncGlobalUiLanguage();
    langConfigStamp_ = stampOf(plugins::LanguageConfig::path());
    uiLocale_ = stillwater::i18n::activeLocale();
    themeStamp_ = stillwater::ui::themeStamp();
    d_.setUiFamily(theme_.font);
    settings = std::make_unique<plugins::SettingsStore>(pkg_.manifest, plugins::settingsPath(pkg_.manifest.id));
    settings->load();

    table_.struct_size = sizeof table_;
    draw::fillCallbacks(table_);
    table_.log = cbLog;
    table_.timer_start = cbTimerStart;
    table_.timer_cancel = cbTimerCancel;
    table_.open_url = cbOpenUrl;
    table_.settings_get = cbSettingsGet;
    table_.settings_set = cbSettingsSet;
    table_.notify_send = cbNotifySend;
    table_.notify_withdraw = cbNotifyWithdraw;
    table_.launch_app = cbLaunchApp;
    table_.app_open_window = cbOpenWindow;
    table_.app_quit = cbQuit;
    table_.files = cbFiles;
    folders = std::make_unique<Folders>(pkg_.manifest);
    folders->refresh();  // what is granted now (later changes are told to the app)
    table_.http = cbHttp;
    table_.sockets = cbSockets;
    if (perms_ & plugins::PermSockets) sockets = std::make_unique<Sockets>(pkg_.manifest, outside_);
    table_.frame = cbFrame;
    table_.media = cbMedia;
    table_.video = cbVideo;
    table_.montage = cbMontage;
    table_.player = cbPlayer;
    if (pkg_.system && plugins::videoWindow(pkg_.manifest.apps)) player = std::make_unique<SystemPlayer>(*this);
    table_.web_resolver = cbResolver;
    table_.clipboard = cbClipboard;
    table_.stacks = cbStacks;
    table_.feeds = cbFeeds;
    table_.locale = cbHostLocale;
    table_.is_rtl = cbHostIsRtl;
    table_.storage_key = cbStorageKey;
    if (const auto &hosts = outside_.hosts(); !hosts.empty()) {
        for (const auto &h : hosts) hostsText_ += h.text + ' ';
        resolver = std::make_unique<Resolver>(outside_, pkg_.manifest.id);
        const std::string httpCache = []() {
            const char *xdg = std::getenv("XDG_CACHE_HOME");
            if (xdg && *xdg) return std::string(xdg) + "/stillwater/http/";
            const char *home = std::getenv("HOME");
            return (home && *home ? std::string(home) : std::string("/tmp")) + "/.cache/stillwater/http/";
        }() + pkg_.manifest.id;
        net = std::make_unique<Net>(hosts, pkg_.manifest.id, httpCache);
    }
    if (perms_ & plugins::PermMedia) {
        Media::Hooks hooks;
        hooks.raise = [this] {  // the system's media controls: show the app
            const std::string app = currentApp.empty() && !pkg_.manifest.apps.empty() ? pkg_.manifest.apps.front().id : currentApp;
            if (!app.empty()) activate(app, {});
        };
        hooks.quit = [this] { quitFromApp(); };
        media = std::make_unique<Media>(*folders, pkg_.manifest, outside_, std::move(hooks));
        video = std::make_unique<Video>(pkg_.manifest, outside_);
        montage = std::make_unique<montage::Montage>(*folders, *this);
    }
    enabledStamp_ = stampOf(plugins::enabledPath());
    wireInput();
}

App::~App() {
    clearStacks();
    for (auto &w : windows_)
        if (w->s.obj && alive()) swr_obj_drop(p, w->s.obj);
    windows_.clear();
    if (p) swr_plugin_free(p);
    p = nullptr;
    media.reset();  // after the plugin: its last calls may still reach it
    montage.reset();
    video.reset();
    player.reset();
    resolver.reset();
    ::explicit_bzero(kvKey_, sizeof kvKey_);
    haveKvKey_ = false;
}

std::string App::load() {
    const plugins::Manifest &m = pkg_.manifest;
    for (const auto &w : m.warnings) log(2, "manifest: " + w);
    const std::string wasm = wasm_.empty() ? pkg_.dir + "/" + m.appPart : wasm_;
    const std::string data = plugins::dataDir(m.id);
    const std::string assets = pkg_.dir + "/assets";
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.id = S(m.id);
    cfg.world = SWR_WORLD_STANDALONE;
    cfg.wasm_path = S(wasm);
    cfg.data_dir = S(data);
    cfg.assets_dir = S(assets);
    cfg.permissions = perms_;
    cfg.memory_mib = m.memoryMiB;
    // Its own process: a slow call stalls only its own windows. 1 s, or what its manifest asks
    // (limits.callMs, at most 10 s: an editor decoding a large photo).
    cfg.deadline_ms = std::max<uint32_t>(1000, m.callMs);
    // A call past 16 ms is logged; STILLWATER_APP_SLOW_MS lowers it to profile (1: nearly every paint).
    cfg.slow_ms = 16;
    if (const char *v = getenv("STILLWATER_APP_SLOW_MS"); v && atoi(v) > 0) cfg.slow_ms = uint32_t(atoi(v));
    swr_buf err{};
    const uint64_t t0 = nowMs();
    p = swr_plugin_load(&cfg, &table_, static_cast<draw::Owner *>(this), &err);
    if (!p) return take(err);
    swr_buf_free(&err);
    const uint64_t t1 = nowMs();
    const bool compiled = swr_plugin_compiled(p) != 0;
    if (compiled) requestCompiledLater(wasm);  // for the next start
    clearStacks();
    swr_buf ierr{};
    const swr_status st = call("init", [&] { return swr_plugin_init(p, nullptr, &ierr); });
    const std::string why = take(ierr);
    if (st == SWR_ERR) return "init failed: " + why;
    if (st != SWR_OK) return deadWhy_.empty() ? "init failed" : deadWhy_;
    if (player)
        if (std::string no; !player->start(no)) return no;
    log(1, "loaded in " + std::to_string(nowMs() - t0) + " ms (" + (compiled ? "compiled here" : "compiled ahead") + ", " + std::to_string(t1 - t0) + " ms)");
    return {};
}

// After "--files": absolute paths of files handed over, each turned into its files id ("opened:<n>",
// folders.hpp); one that can't be (gone, not a regular file) is left out, and said.
std::vector<std::string> App::openedArgs(const std::vector<std::string> &args) {
    std::vector<std::string> out;
    bool files = false;
    for (const auto &a : args) {
        if (a == "--files") {
            files = true;
            out.push_back(a);
        } else if (files && folders) {
            std::string why;
            if (std::string id = folders->addOpened(a, why); !id.empty()) out.push_back(std::move(id));
            else log(2, "a file handed over was left out: " + why);
        } else {
            out.push_back(a);
        }
    }
    return out;
}

bool App::activate(const std::string &appId, const std::vector<std::string> &rawArgs) {
    if (rawArgs.size() == 1 && rawArgs[0] == "--background") return activateBackground();
    personUntil_ = nowMs() + 30000;
    currentApp = appId;
    const bool offer = std::find(rawArgs.begin(), rawArgs.end(), "--offer") != rawArgs.end();
    const std::vector<std::string> args = offer ? offerArgs(rawArgs) : openedArgs(rawArgs);
    if (offer && args.empty()) {  // nothing the app could read: answered here
        offersDue(nowMs());
        return !dead_;
    }
    std::vector<swr_str> a;
    for (const auto &s : args) a.push_back(S(s));
    call("activate", [&] { return swr_app_activate(p, S(appId), a.data(), a.size()); });
    afterCall();
    offersDue(nowMs());
    return !dead_;
}

// ---- the background run (docs/plugins.md "Background apps") ----

bool App::activateBackground() {
    const auto &bg = pkg_.manifest.background;
    if (!bg || !(perms_ & plugins::PermBackground)) {
        log(2, "a background run was asked for: not in the manifest, or not granted");
        return !dead_;
    }
    if (background_ == Background::Always) return !dead_;  // it runs
    background_ = bg->always ? Background::Always : Background::Interval;
    backgroundUntil_ = nowMs() + 120000;
    const std::string appId = pkg_.manifest.apps.empty() ? std::string() : pkg_.manifest.apps.front().id;
    const swr_str args[] = {{"--background", 12}, bg->always ? swr_str{"always", 6} : swr_str{"interval", 8}};
    call("activate", [&] { return swr_app_activate(p, S(appId), args, 2); });
    afterCall();
    return !dead_;
}

bool App::mayShow() const { return background_ == Background::None || !windows_.empty() || nowMs() < personUntil_; }

// app-host.quit. With a window open and a background run under it: the person's own quit (just after
// their press or key), or any of an app that always runs, closes the windows only; else it is the
// interval run saying that it is done.
void App::quitFromApp() {
    if (!edits_.empty()) {  // something is being edited in another app: the windows go, this stays for it
        pendingOpen.clear();
        for (auto &w : windows_)
            if (std::find(pendingClose_.begin(), pendingClose_.end(), w.get()) == pendingClose_.end()) pendingClose_.push_back(w.get());
    } else if (background_ == Background::None || windows_.empty()) {
        quitAsked = true;
    } else if (background_ == Background::Always || nowMs() < lastInputMs + 1000) {
        pendingOpen.clear();
        for (auto &w : windows_)
            if (std::find(pendingClose_.begin(), pendingClose_.end(), w.get()) == pendingClose_.end()) pendingClose_.push_back(w.get());
    } else {
        background_ = Background::None;
    }
}

// feeds.wit: an app part publishes; reading is the shell parts' (docs/plugins.md "Feeds"). What it says
// goes into a file the interface layer watches (plugins/feeds.hpp), written by flushFeeds.
int32_t App::feedsCall(uint32_t op, swr_bytes in) {
    if (op != SWR_FEEDS_PUBLISH) return -1;
    const std::string_view b(reinterpret_cast<const char *>(in.ptr), in.len);
    size_t at = 0;
    std::string kind, why, note;
    plugins::FeedData data, kept;
    if (!plugins::unpackText(b, at, kind, 32) || !plugins::unpackPairs(b, at, data)) return 0;
    auto noted = [&](const std::string &s) {
        if (feedNoted_.size() < 16 && feedNoted_.insert(kind + ": " + s).second) log(2, "feed '" + kind + "': " + s);
    };
    const auto &may = pkg_.manifest.publishes;
    if (std::find(may.begin(), may.end(), kind) == may.end()) return noted("dropped: the manifest's \"publishes\" doesn't list it"), 0;
    if (!feedsRead_) feeds_ = plugins::readAppFeeds(pkg_.manifest.id, may), feedsRead_ = true;  // an earlier run's other kinds
    if (data.empty()) {
        if (!feeds_.erase(kind)) return 0;
    } else {
        if (!plugins::checkFeed(kind, data, kept, why, note)) return noted("dropped: " + why), 0;
        if (!note.empty()) noted("left out: " + note);
        plugins::FeedSnapshot &f = feeds_[kind];
        f.published = int64_t(std::time(nullptr));
        f.data = std::move(kept);
    }
    if (!feedsDue_) feedsDue_ = std::max(nowMs(), feedsWritten_ + 250);
    return 0;
}

void App::flushFeeds(bool now) {
    if (!feedsDue_ || (!now && nowMs() < feedsDue_)) return;
    feedsDue_ = 0;
    feedsWritten_ = nowMs();
    plugins::EnabledList list;
    list.load();
    if (!list.enabled(pkg_.manifest.id)) return;  // turned off: the interface layer took the file away
    if (!plugins::writeAppFeeds(pkg_.manifest.id, feeds_)) log(2, "couldn't write its feeds");
}

draw::Surface *App::surface(uint64_t cookie) const {
    for (auto &w : windows_)
        if (reinterpret_cast<uint64_t>(&w->s) == cookie) return &w->s;
    return nullptr;
}

float App::scale() const { return windows_.empty() ? 1.f : windows_.front()->wl->scale; }

uint64_t App::nowMs() const { return monoMs(); }

swr_status App::call(const char *what, const std::function<swr_status()> &f) {
    if (dead_ || !p) return SWR_DEAD;
    if (inCall_) {
        log(2, std::string("nested call refused: ") + what);
        return SWR_BAD_ARG;
    }
    inCall_ = true;
    const swr_status st = f();
    inCall_ = false;
    if (st == SWR_TRAP || st == SWR_DEAD) {
        swr_buf b{};
        swr_plugin_last_error(p, &b);
        deadWhy_ = take(b);
        if (deadWhy_.empty()) deadWhy_ = "it stopped";
        dead_ = true;
        exitCode_ = 1;
        log(3, std::string(what) + " trapped: " + deadWhy_);
        for (auto &w : windows_) w->dirty = true;
    }
    return st;
}

void App::log(int severity, const std::string &line) {
    static const char *names[] = {"debug", "info", "warn", "error"};
    if (severity < 1 && !std::getenv("STILLWATER_APP_DEBUG")) return;
    std::cerr << "stillwater-app[" << pkg_.manifest.id << "] " << names[std::clamp(severity, 0, 3)] << ": " << line << '\n';
}

AppWindow *App::of(const draw::Surface &s) const {
    for (auto &w : windows_)
        if (&w->s == &s) return w.get();
    return nullptr;
}

AppWindow *App::find(Window *wl) const {
    for (auto &w : windows_)
        if (w->wl.get() == wl) return w.get();
    return nullptr;
}

AppWindow *App::find(const std::string &id) const {
    for (auto &w : windows_)
        if (w->id == id) return w.get();
    return nullptr;
}

void App::frameWanted(draw::Surface &s) {
    if (auto *w = of(s); w && !painting) w->dirty = true;  // asked for while it paints: paint() says when
}

void App::closeWanted(draw::Surface &s) {
    if (auto *w = of(s); w && std::find(pendingClose_.begin(), pendingClose_.end(), w) == pendingClose_.end())
        pendingClose_.push_back(w);
}

void App::moveWanted(draw::Surface &s) {
    if (auto *w = of(s); w && w->pressed) w->wl->move(w->pressSerial);
}

void App::keyboardChanged(draw::Surface &s) {
    if (auto *w = of(s)) w->dirty = true;
}

// The text's first line in a pill beside the pointer (a raster of its own: the window's pixels are
// on the GPU).
bool App::startTextDrag(draw::Surface &s, const std::string &text, const kit::Box &, float, float) {
    AppWindow *w = of(s);
    if (!w || !w->pressed) return false;
    const size_t from = std::min(text.find_first_not_of(" \t\r\n"), text.size());
    std::string line = text.substr(from, std::min(text.find_first_of("\r\n", from), from + 400) - from);
    while (!line.empty() && (static_cast<unsigned char>(text[std::min(from + line.size(), text.size() - 1)]) & 0xc0) == 0x80) line.pop_back();
    const int k = std::max(1, int(std::ceil(w->wl->scale)));
    const float f = float(k);
    SkFont font(d_.gpu().ui(500), 13 * f);
    line = d_.gpu().elide(line, font, 240 * f);
    const float tw = font.measureText(line.data(), line.size(), SkTextEncoding::kUTF8);
    const int lw = std::max(40, int(std::ceil(tw / f)) + 28), lh = 32;
    TextDnd::Icon ic;
    ic.w = lw * k, ic.h = lh * k, ic.scale = k, ic.dx = 10, ic.dy = 8;
    ic.px.resize(size_t(ic.w) * size_t(ic.h));
    SkBitmap bm;
    bm.installPixels(SkImageInfo::Make(ic.w, ic.h, kBGRA_8888_SkColorType, kPremul_SkAlphaType), ic.px.data(), size_t(ic.w) * 4);
    SkCanvas c(bm);
    const kit::Palette &P = w->ui.pal();
    auto color = [](const stillwater::ui::Rgba &v) { return SkColor4f{v.r, v.g, v.b, v.a}; };
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor4f(color(P.secondaryContainer));
    c.drawRRect(SkRRect::MakeRectXY(SkRect::MakeWH(float(ic.w), float(ic.h)), 16 * f, 16 * f), paint);
    paint.setColor4f(color(P.colorOnSecondaryContainer));
    c.drawSimpleText(line.data(), line.size(), SkTextEncoding::kUTF8, 14 * f, 20.5f * f, font, paint);
    return d_.dnd->start(w->wl.get(), w->pressSerial, text, ic);
}

void App::copyText(const std::string &text) {
    if (FILE *f = popen("wl-copy 2>/dev/null", "w")) {
        fwrite(text.data(), 1, text.size(), f);
        pclose(f);
    }
}

std::string App::pasteText() {
    std::string out;
    if (FILE *f = popen("timeout 1 wl-paste -n -t text/plain 2>/dev/null", "r")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0 && out.size() < (1u << 20)) out.append(buf, n);
        pclose(f);
    }
    return out;
}

// ---- the clipboard (clipboard.wit) ----
//
// Through wl-copy / wl-paste, as the text fields' copy and paste are. A read is allowed only within
// a second of the person's press or key in one of the app's windows: an app can't watch the
// clipboard in the background. Files on it (text/uri-list, as Files copies them) come as handed-
// over files: readable, new files beside them (folders.hpp).

namespace {

constexpr size_t kMaxClip = 64u << 20;

// The output of `argv` (no shell), at most kMaxClip bytes, killed after `ms`.
bool capture(const std::vector<std::string> &argv, uint64_t ms, std::string &out) {
    int pipeFd[2];
    if (::pipe2(pipeFd, O_CLOEXEC) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipeFd[0]), ::close(pipeFd[1]);
        return false;
    }
    if (pid == 0) {
        ::dup2(pipeFd[1], 1);
        const int null = ::open("/dev/null", O_RDWR);
        if (null >= 0) ::dup2(null, 0), ::dup2(null, 2);
        std::vector<char *> a;
        for (const auto &s : argv) a.push_back(const_cast<char *>(s.c_str()));
        a.push_back(nullptr);
        ::execvp(a[0], a.data());
        ::_exit(127);
    }
    ::close(pipeFd[1]);
    const uint64_t until = monoMs() + ms;
    char buf[65536];
    bool ok = true;
    while (true) {
        const uint64_t now = monoMs();
        if (now >= until) {
            ok = false;
            break;
        }
        pollfd pf{pipeFd[0], POLLIN, 0};
        if (::poll(&pf, 1, int(until - now)) <= 0) continue;
        const ssize_t n = ::read(pipeFd[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (out.size() + size_t(n) > kMaxClip) {
            ok = false;
            break;
        }
        out.append(buf, size_t(n));
    }
    ::close(pipeFd[0]);
    if (!ok) ::kill(pid, SIGKILL);  // too slow or too much (SIGCHLD is ignored: no zombie)
    return ok;
}

// Feeds `data` to `argv`'s stdin and leaves it running (wl-copy serves the clipboard until replaced).
bool feed(const std::vector<std::string> &argv, const std::string &data) {
    int pipeFd[2];
    if (::pipe2(pipeFd, O_CLOEXEC) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipeFd[0]), ::close(pipeFd[1]);
        return false;
    }
    if (pid == 0) {
        ::dup2(pipeFd[0], 0);
        const int null = ::open("/dev/null", O_RDWR);
        if (null >= 0) ::dup2(null, 1), ::dup2(null, 2);
        std::vector<char *> a;
        for (const auto &s : argv) a.push_back(const_cast<char *>(s.c_str()));
        a.push_back(nullptr);
        ::execvp(a[0], a.data());
        ::_exit(127);
    }
    ::close(pipeFd[0]);
    size_t put = 0;
    while (put < data.size()) {
        const ssize_t n = ::write(pipeFd[1], data.data() + put, data.size() - put);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        put += size_t(n);
    }
    ::close(pipeFd[1]);
    return put == data.size();
}

// file:///a%20b -> /a b; "" when it isn't a local file URI.
std::string pathOfUri(const std::string &uri) {
    std::string u = uri;
    if (u.rfind("file://", 0) != 0) return {};
    u = u.substr(7);
    if (!u.empty() && u[0] != '/') {  // file://host/path: only localhost
        const auto slash = u.find('/');
        if (slash == std::string::npos || u.substr(0, slash) != "localhost") return {};
        u = u.substr(slash);
    }
    std::string out;
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] == '%' && i + 2 < u.size() && std::isxdigit((unsigned char)u[i + 1]) && std::isxdigit((unsigned char)u[i + 2])) {
            out += char(std::stoi(u.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            out += u[i];
        }
    }
    return out.find('\0') == std::string::npos ? out : std::string();
}

}  // namespace

int32_t App::clipboardCall(uint32_t op, swr_bytes data, swr_out *out, swr_out *err) {
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    switch (op) {
    case SWR_CLIP_READ: {
        if (nowMs() > lastInputMs + 1000) return fail("the clipboard is read only right after the person's press or key");
        std::string types;
        if (!capture({"wl-paste", "--list-types"}, 500, types)) return 0;
        auto has = [&](const char *t) {
            std::stringstream in(types);
            for (std::string line; std::getline(in, line);)
                if (line == t) return true;
            return false;
        };
        std::string bytes;
        if (has("text/uri-list")) {
            if (!capture({"wl-paste", "-n", "-t", "text/uri-list"}, 800, bytes)) return 0;
            std::string ids;
            std::stringstream in(bytes);
            for (std::string line; std::getline(in, line);) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const std::string path = pathOfUri(line);
                std::string why;
                if (std::string id = path.empty() || !folders ? "" : folders->addOpened(path, why); !id.empty()) ids += id + "\n";
            }
            if (!ids.empty()) {
                swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(ids.data()), ids.size()});
                return 3;
            }
            bytes.clear();
        }
        if (has("image/png")) {
            if (capture({"wl-paste", "-t", "image/png"}, 800, bytes) && bytes.size() >= 8 && !bytes.compare(0, 8, "\x89PNG\r\n\x1a\n")) {
                swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()});
                return 2;
            }
            bytes.clear();
        }
        for (const char *t : {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT"})
            if (has(t)) {
                if (!capture({"wl-paste", "-n", "-t", t}, 800, bytes)) return 0;
                swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()});
                return 1;
            }
        return 0;
    }
    case SWR_CLIP_WRITE_TEXT:
        if (!feed({"wl-copy"}, std::string(reinterpret_cast<const char *>(data.ptr), data.len))) return fail("could not copy");
        return 0;
    case SWR_CLIP_WRITE_IMAGE:
        if (data.len < 8 || std::memcmp(data.ptr, "\x89PNG\r\n\x1a\n", 8) != 0) return fail("not a PNG");
        if (!feed({"wl-copy", "-t", "image/png"}, std::string(reinterpret_cast<const char *>(data.ptr), data.len))) return fail("could not copy");
        return 0;
    default: return fail("unknown clipboard call");
    }
}

// ---- windows ----

void App::openWindow(const std::string &id) {
    if (AppWindow *w = find(id)) {  // already open: raised by the compositor's focus (no activation token here)
        w->dirty = true;
        return;
    }
    const plugins::AppDecl *app = pkg_.manifest.app(currentApp);
    const plugins::AppWindowDecl *decl = app ? app->window(id) : nullptr;
    if (!decl)
        for (const auto &ap : pkg_.manifest.apps)
            if ((decl = ap.window(id))) {
                app = &ap;
                break;
            }
    if (!decl || !app) return;
    auto w = std::make_unique<AppWindow>();
    w->id = id;
    w->appId = app->id;
    w->decl = *decl;
    WindowSpec spec;
    spec.appId = "sw." + pkg_.manifest.id + "." + app->id;
    spec.title = decl->title.empty() ? (app->title.empty() ? pkg_.manifest.name : app->title) : decl->title;
    spec.width = int(std::lround(decl->width));
    spec.height = int(std::lround(decl->height));
    spec.minWidth = int(std::lround(decl->minWidth));
    spec.minHeight = int(std::lround(decl->minHeight));
    spec.resizable = decl->resizable;
    w->wl = std::make_unique<Window>(d_, spec);
    w->title = spec.title;
    if (decl->frame.any()) w->frame = std::make_unique<Frame>(decl->frame, pkg_.manifest.id + "/" + id, decl->kind == "popout");
    AppWindow *raw = w.get();
    w->wl->changed = [raw] { raw->dirty = true; };
    w->wl->closeRequested = [this, raw] { requestClose(raw); };
    w->s.kind = draw::Surface::Window;
    w->s.owner = this;
    w->s.widget = id;
    w->s.serial = draw::nextSurfaceSerial();
    w->s.w = float(spec.width);
    w->s.h = float(spec.height);
    w->s.wake = [raw] { raw->dirty = true; };
    windows_.push_back(std::move(w));
    reachWindow(*raw);
    swr_obj obj = 0;
    const swr_status st = call("window.new", [&] { return swr_window_new(p, S(id), reinterpret_cast<swr_cookie>(&raw->s), &obj); });
    if (st == SWR_OK && obj) raw->s.obj = obj;
    else {
        raw->s.failed = true;
        log(3, "window '" + id + "' not made");
    }
}

void App::requestClose(AppWindow *w) {
    if (inCall_) {  // never re-enter: ask after the call
        closeWanted(w->s);
        return;
    }
    int32_t close = 1;
    if (alive() && w->s.obj) {
        const swr_status st = call("close-requested", [&] { return swr_window_close_requested(p, w->s.obj, &close); });
        if (st != SWR_OK) close = 1;
    }
    afterCall();
    if (close) closeWindow(w);
}

void App::closeWindow(AppWindow *w) {
    auto it = std::find_if(windows_.begin(), windows_.end(), [w](auto &u) { return u.get() == w; });
    if (it == windows_.end()) return;
    if (reaching()) {  // Enter on its close button: after that
        if (std::find(pendingClose_.begin(), pendingClose_.end(), w) == pendingClose_.end()) pendingClose_.push_back(w);
        return;
    }
    pendingClose_.erase(std::remove(pendingClose_.begin(), pendingClose_.end(), w), pendingClose_.end());
    if (w->s.obj && alive()) {
        const swr_obj obj = w->s.obj;
        call("drop", [&] { return swr_obj_drop(p, obj); });
    }
    if (player && w->decl.layer == "video") player->stop("user");  // (nothing when the film's end closed it)
    windows_.erase(it);
    if (windows_.empty()) personUntil_ = 0;
}

void App::afterCall() {
    if (inCall_ || reaching()) return;
    // Opens first (an app that closes one window and opens another in one call keeps running).
    while (!pendingOpen.empty()) {
        const std::string id = pendingOpen.front();
        pendingOpen.erase(pendingOpen.begin());
        openWindow(id);
    }
    while (!pendingClose_.empty()) {
        AppWindow *w = pendingClose_.front();
        pendingClose_.erase(pendingClose_.begin());
        closeWindow(w);  // surface.close: no close-requested
    }
    if ((!folderRequest.empty() || fileRequest) && !mayShow()) {
        log(2, std::string("no picker: ") + kNoScreen);
        folderRequest.clear();
        fileRequest.reset();
    }
    if (!folderRequest.empty()) {
        const std::string id = folderRequest;
        folderRequest.clear();
        openPicker(id);
    }
    if (fileRequest) {
        FolderPicker::FileMode mode = std::move(*fileRequest);
        fileRequest.reset();
        openFilePicker(std::move(mode));
    }
    if (pickerDone_) pickerAnswered();
    if (sockets && !sockets->request.empty()) openCard(std::exchange(sockets->request, {}));
    if (cardAnswer_) cardAnswered();
}

// The window of the host's own that `w` is (nullptr: the app's).
HostWindow *App::hostWindow(const Window *w) const {
    for (HostWindow *h : {static_cast<HostWindow *>(picker_.get()), static_cast<HostWindow *>(card_.get())})
        if (h && h->wl() == w) return h;
    return nullptr;
}

// ---- sockets (docs/plugins.md "Sockets") ----

// sockets.ask: the host's card, over the app's window.
void App::openCard(const std::string &endpoint) {
    const plugins::EndpointDecl *e = pkg_.manifest.endpoint(endpoint);
    if (card_ || !e) return;
    try {
        card_ = std::make_unique<EndpointCard>(d_, theme_, pkg_.manifest.name.empty() ? pkg_.manifest.id : pkg_.manifest.name, *e, sockets->address(endpoint), sockets->search(*e));
    } catch (const std::exception &ex) {
        log(3, std::string("address card: ") + ex.what());
        endpointChanged(endpoint, !sockets->address(endpoint).empty());
        return;
    }
    if (!windows_.empty()) card_->wl()->setParent(windows_.front()->wl.get());
    card_->paste = [this] { return pasteText(); };
    card_->done = [this](const std::string &address) { cardAnswer_ = address; };
    log(1, "asks for the address of '" + endpoint + "'");
}

// From the loop, so that the card isn't destroyed in its own callback.
void App::cardAnswered() {
    const std::string address = *cardAnswer_, endpoint = card_ ? card_->endpoint() : std::string();
    cardAnswer_.reset();
    card_.reset();
    if (endpoint.empty()) return;
    std::string why;
    if (!address.empty()) why = sockets->give(endpoint, address);
    if (!why.empty()) log(2, "endpoint '" + endpoint + "': " + why);
    bool told = false;
    for (const auto &[id, has] : sockets->refresh()) endpointChanged(id, has), told = told || id == endpoint;
    if (!told) endpointChanged(endpoint, !sockets->address(endpoint).empty());  // cancelled, or the same again: still an answer
}

void App::tellBoolean(const std::string &key, bool yes) {
    swr_value v{};
    v.kind = SWR_VALUE_BOOLEAN;
    v.boolean = yes ? 1 : 0;
    call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
    afterCall();
}

void App::endpointChanged(const std::string &endpoint, bool has) { tellBoolean("endpoint:" + endpoint, has); }

// ---- folders (docs/plugins.md "Access") ----

// files.request: the host's picker, over the app's window, opening where the folder is now (else
// the manifest's suggestion). One at a time: a request while one is up is dropped.
void App::openPicker(const std::string &folder) {
    if (picker_) return;
    const plugins::FolderDecl *d = pkg_.manifest.folder(folder);
    if (!d) return;
    plugins::EnabledList list;
    list.load();
    const plugins::FolderGrant *g = list.folder(pkg_.manifest.id, folder);
    const std::string start = g ? g->path : xdgUserDir(d->suggest);
    const std::string name = pkg_.manifest.name.empty() ? pkg_.manifest.id : pkg_.manifest.name;
    try {
        picker_ = std::make_unique<FolderPicker>(d_, theme_, folder, name, d->title, d->write, start);
    } catch (const std::exception &e) {
        log(3, std::string("folder picker: ") + e.what());
        folderChanged(folder, g != nullptr);
        return;
    }
    if (!windows_.empty()) picker_->wl()->setParent(windows_.front()->wl.get());
    picker_->done = [this](const std::string &path) {
        pickerDone_ = true;
        pickerPath_ = path;
    };
    log(1, "folder picker for '" + folder + "'");
}

// files.pick: the host's file picker over the app's window, in the pictures folder for images, else
// home (a folder of the app's handed files, when it has one, would be nicer: later).
void App::openFilePicker(FolderPicker::FileMode mode) {
    if (picker_) {
        filesPicked("");  // one at a time: the app hears nothing was picked
        return;
    }
    // Where such files are: all of one kind (a bare suffix counts for any).
    auto all = [&](const char *kind) {
        return !mode.types.empty() && std::all_of(mode.types.begin(), mode.types.end(), [&](const std::string &t) { return t.rfind(kind, 0) == 0 || t[0] == '.'; });
    };
    const std::string start = xdgUserDir(all("image/") ? "PICTURES" : all("video/") ? "VIDEOS" : all("audio/") ? "MUSIC" : "");
    const std::string name = pkg_.manifest.name.empty() ? pkg_.manifest.id : pkg_.manifest.name;
    try {
        picker_ = std::make_unique<FolderPicker>(d_, theme_, name, std::move(mode), start);
    } catch (const std::exception &e) {
        log(3, std::string("file picker: ") + e.what());
        filesPicked("");
        return;
    }
    if (!windows_.empty()) picker_->wl()->setParent(windows_.front()->wl.get());
    picker_->done = [this](const std::string &path) {
        pickerDone_ = true;
        pickerPath_ = path;
    };
    log(1, "file picker");
}

// The picked paths, as files ids, to the window the app opened first: control "files.picked", the
// ids with '\n' between ("" nothing picked).
void App::filesPicked(const std::string &paths) {
    std::string ids;
    std::stringstream in(paths);
    for (std::string path; std::getline(in, path);) {
        std::string why;
        if (std::string id = folders ? folders->addOpened(path, why) : ""; !id.empty()) ids += (ids.empty() ? "" : "\n") + id;
        else log(2, "a picked file was left out: " + why);
    }
    AppWindow *w = nullptr;
    for (auto &u : windows_)
        if (u->s.obj) {
            w = u.get();
            break;
        }
    if (!w || !alive()) return;
    swr_control_value v{};
    v.kind = SWR_CONTROL_EDITED;
    v.text = S(ids);
    const swr_obj obj = w->s.obj;
    call("control", [&] { return swr_obj_control(p, obj, S("files.picked"), &v); });
    w->dirty = true;
    afterCall();
}

// Answered (in the picker's own event): handled here, from the loop, so the picker isn't destroyed
// inside its own callback.
void App::pickerAnswered() {
    pickerDone_ = false;
    if (!picker_) return;
    if (picker_->picksFiles()) {
        const std::string paths = pickerPath_;
        picker_.reset();
        log(1, paths.empty() ? "file picker cancelled" : "files picked");
        filesPicked(paths);
        return;
    }
    const std::string folder = picker_->folderId(), path = pickerPath_;
    picker_.reset();
    bool granted = false;
    if (!path.empty()) {
        if (const std::string why = folders->grant(folder, path); why.empty()) {
            granted = true;
            log(1, "folder '" + folder + "' granted");
        } else {
            log(2, "folder '" + folder + "' not granted: " + why);
        }
    } else {
        plugins::EnabledList list;
        list.load();
        granted = list.folder(pkg_.manifest.id, folder) != nullptr;  // cancelled: what it had stays
        log(1, "folder picker for '" + folder + "' cancelled");
    }
    folderChanged(folder, granted);
}

void App::folderChanged(const std::string &folder, bool granted) {
    const std::string key = "folder:" + folder;
    swr_value v{};
    v.kind = SWR_VALUE_BOOLEAN;
    v.boolean = granted ? 1 : 0;
    call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
    afterCall();
}

void App::netFinished() {
    if (!net) return;
    for (const auto &[id, ok] : net->finished()) {
        const std::string key = "http:" + std::to_string(id);
        swr_value v{};
        v.kind = SWR_VALUE_BOOLEAN;
        v.boolean = ok ? 1 : 0;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
        afterCall();
    }
}

// Pictures the decoder finished (image.decode-later): told as setting-changed("image:<ticket>").
void App::imagesDecoded() {
    if (!decoder) return;
    for (const auto &[ticket, ok] : decoder->finished()) {
        const std::string key = "image:" + std::to_string(ticket);
        swr_value v{};
        v.kind = SWR_VALUE_BOOLEAN;
        v.boolean = ok ? 1 : 0;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &v); });
        afterCall();
    }
}

// ---- paint ----

void App::paint(AppWindow &w) {
    const auto t0 = std::chrono::steady_clock::now();
    w.dirty = false;
    SkCanvas *c = w.wl->record();
    const float W = float(w.wl->width), H = float(w.wl->height);
    w.s.w = W, w.s.h = H;
    if (player && w.decl.layer == "video") {
        const float k = w.wl->scale;
        player->window(std::max(1, int(std::ceil(W * k))), std::max(1, int(std::ceil(H * k))), k, w.wl->fullscreen);
    }
    w.reach->before();
    w.ui.begin(c, d_.gpu(), theme_, nowMs(), windowRadius(), W, H);
    const kit::Palette &P = w.ui.pal();
    // A frame: its glass and opaque parts under the app, its chrome over it (frame.hpp).
    const Frame::Look look = w.frame ? frameLook(w) : Frame::Look{};
    if (w.frame) {
        w.frame->layout(w.ui, W, H, look);
        w.frame->tellAreas(w.ui);
        w.frame->paintBack(w.ui, look);
    } else {
        kit::fill(w.ui, {0, 0, W, H}, 0, P.windowBody);
    }
    bool ok = false;
    if (!w.s.failed) ok = draw::paintSurface(w.s, w.ui, {0, 0, W, H});
    if (!ok) {
        const std::string why = dead_ ? (pkg_.manifest.name.empty() ? pkg_.manifest.id : pkg_.manifest.name) + " stopped: " + deadWhy_
                                      : "This window could not be made";
        kit::text(w.ui, why, W / 2, kit::midBaseline(w.ui, {13.f, 400}, 0, H), {13.f, 400}, P.colorOnSurfaceVariant, kit::Align::Center);
    }
    if (w.frame) {
        w.frame->paintChrome(w.ui, look);
        const kit::Box o = w.frame->opaque();
        w.wl->setRegions(look.glass, {int(std::ceil(o.x)), int(std::ceil(o.y)), int(std::floor(o.w)), int(std::floor(o.h))});
    }
    w.ui.end();
    if (w.frame) w.wl->touch(w.ui.touchAreas(Frame::kHeader, [&](const std::string &id) { return draw::ownDrawing(w.s, id); }));
    else w.wl->touch(w.ui.touchAreas());
    if (d_.logProfile) std::fprintf(stderr, "stillwater-app: profile record %.2f\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    if (player && w.decl.layer == "video") {
        w.wl->keepAwake(player->playing());
        w.wl->setRegions(false, {});  // all of it is opaque
    }
    w.wl->present([&](SkSurface *s) { draw::flushScrollTiles(w.s, s); });
    const uint64_t now = nowMs();
    w.repaintAt = w.s.focusedField.empty() ? 0 : now + 500;
    auto again = [&](uint64_t at) { w.repaintAt = w.repaintAt ? std::min(w.repaintAt, at) : at; };
    if (w.s.wantsFrame || (w.ui.moving() && !w.ui.movingAt())) {
        // Asked for frame after frame with nothing to show for it: slower, until something shows (or input comes).
        if (w.wl->nothingNew()) again(now + 100);
        else w.dirty = true;
    } else if (w.ui.moving()) {
        again(w.ui.movingAt());
    }
    if (w.scope != w.s.scope) {  // known only now: the next frame is the first that keeps to it
        w.scope = w.s.scope;
        w.reach->before();
        if (!w.scope.empty()) w.reach->opened(w.s.scopeIsMenu);
        w.dirty = true;
    }
    w.reach->window(w.frame && !w.frame->title().empty() ? w.frame->title() : w.title, w.wl->width, w.wl->height, w.wl->activated);
    w.reach->after(now);
    syncTextInput(w);
    afterCall();
}

// ---- the frame (frame.hpp, frame.wit) ----

Frame::Look App::frameLook(const AppWindow &w) const {
    Frame::Look l;
    const plugins::AppDecl *app = pkg_.manifest.app(w.appId);
    l.title = w.decl.title;
    l.appTitle = app && !app->title.empty() ? app->title : pkg_.manifest.name;
    if (app && plugins::validLocalId(app->icon)) l.appIcon = app->icon;  // a glyph (an assets/ picture isn't drawn here)
    l.glass = d_.blur && d_.effects && theme_.glassWindows;
    l.maximized = w.wl->maximized;
    l.focused = w.wl->activated;
    return l;
}

int32_t App::frameCall(const swr_frame_call &c, swr_out *out) {
    draw::Surface *s = surface(c.surface);
    AppWindow *w = s ? of(*s) : nullptr;
    if (!w) return -1;
    const std::string text = str(c.text);
    if (c.op == SWR_FRAME_SET_CURSOR) {  // any window, framed or not
        const uint32_t shape = cursorShape(text);
        if (!shape) return -1;
        if (w->cursor != shape) {
            w->cursor = shape;
            // Shown now when the pointer is over the app's own drawing (not a control, not an edge).
            if (w->inside && !w->edge && overApp(*w)) d_.cursor(shape);
        }
        return 0;
    }
    if (!w->frame) return -1;
    switch (c.op) {
    case SWR_FRAME_AREA: {
        const auto b = w->frame->area(text);
        if (!b || !c.area) return 0;
        *c.area = {b->x, b->y, b->w, b->h};
        return 1;
    }
    case SWR_FRAME_PAGE: swr_out_str(out, S(w->frame->page())); return 0;
    case SWR_FRAME_SET_PAGE:
        if (!w->frame->setPage(text)) return -1;
        w->dirty = true;
        return 0;
    case SWR_FRAME_SET_TITLE:
        w->frame->setTitle(text);
        w->dirty = true;
        return 0;
    default: return -1;
    }
}

void App::frameAct(AppWindow *w, Frame::Act act) {
    switch (act) {
    case Frame::Act::None: return;
    case Frame::Act::Minimize: w->wl->minimize(); break;
    case Frame::Act::Maximize: w->wl->setMaximized(!w->wl->maximized); break;
    case Frame::Act::Close: requestClose(w); return;  // may be gone after this
    case Frame::Act::Page:
        if (w->s.obj && alive()) {
            const std::string page = w->frame->page();
            swr_control_value v{};
            v.kind = SWR_CONTROL_EDITED;
            v.text = S(page);
            const swr_obj obj = w->s.obj;
            call("control", [&] { return swr_obj_control(p, obj, S("frame.page"), &v); });
        }
        break;
    case Frame::Act::Move:
    case Frame::Act::Repaint: break;
    }
    w->dirty = true;
    afterCall();
}

// The input method hears what has the keyboard now (the display sends it only when it changed).
void App::syncTextInput(AppWindow &w) {
    Display::TextField f;
    draw::TextState t;
    if (alive() && draw::textState(w.s, t)) {
        f.enabled = true;
        f.multiline = t.multiline;
        f.surrounding = std::move(t.surrounding);
        f.cursor = t.cursor;
        f.anchor = t.anchor;
        f.x = int(std::lround(t.caret.x)), f.y = int(std::lround(t.caret.y));
        f.w = std::max(1, int(std::lround(t.caret.w))), f.h = std::max(1, int(std::lround(t.caret.h)));
    }
    d_.textInput(w.wl.get(), f);
}

// ---- input ----

void App::pointerEvent(AppWindow &w, uint32_t kind, float x, float y, float dy, float dx) {
    if (!w.s.obj || !alive()) return;
    swr_pointer_event e{};
    e.kind = kind;
    e.pos = {x, y};
    e.dx = dx;
    e.dy = dy;
    call("pointer", [&] { return swr_obj_pointer(p, w.s.obj, &e, nullptr); });
}

// The resize edge at (x, y) in a resizable window: a band along each side, wider at the corners
// so a corner is easy to catch. 0 inside (and for a window that doesn't resize).
uint32_t App::resizeEdge(const AppWindow &w, double x, double y) const {
    const bool film = w.decl.layer == "video";  // its edges: it has no frame, and keeps its shape
    const double kBand = film ? 8 : 6, kCorner = film ? 20 : 16;
    if (!w.decl.resizable || !w.wl->resizable || w.wl->maximized) return 0;
    const double W = w.wl->width, H = w.wl->height;
    if (x < 0 || y < 0 || x > W || y > H) return 0;
    if (!kAllowWindowEdgeResize && !film)
        return x > W - kGrip && y > H - kGrip ? XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM | XDG_TOPLEVEL_RESIZE_EDGE_RIGHT : 0;
    const bool l = x < kBand, r = x > W - kBand, t = y < kBand, b = y > H - kBand;
    if (!l && !r && !t && !b) return 0;
    uint32_t e = 0;
    if (t || ((l || r) && y < kCorner)) e |= XDG_TOPLEVEL_RESIZE_EDGE_TOP;
    if (b || ((l || r) && y > H - kCorner)) e |= XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM;
    if (l || ((t || b) && x < kCorner)) e |= XDG_TOPLEVEL_RESIZE_EDGE_LEFT;
    if (r || ((t || b) && x > W - kCorner)) e |= XDG_TOPLEVEL_RESIZE_EDGE_RIGHT;
    return e;
}

uint32_t App::cursorShape(const std::string &name) {
    static const std::pair<const char *, uint32_t> kNames[] = {
        {"default", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT},
        {"pointer", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER},
        {"text", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT},
        {"crosshair", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR},
        {"move", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE},
        {"grab", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB},
        {"grabbing", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING},
        {"not-allowed", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED},
        {"zoom-in", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_IN},
        {"zoom-out", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_OUT},
        {"cell", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CELL},
        {"copy", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COPY},
        {"alias", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALIAS},
        {"help", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_HELP},
        {"wait", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_WAIT},
        {"progress", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_PROGRESS},
        {"context-menu", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CONTEXT_MENU},
        {"all-scroll", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_SCROLL},
        {"ew-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE},
        {"ns-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE},
        {"nesw-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE},
        {"nwse-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE},
        {"col-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE},
        {"row-resize", WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ROW_RESIZE},
    };
    for (const auto &[n, shape] : kNames)
        if (name == n) return shape;
    return 0;
}

// The pointer is over what the app draws itself (its surface's own hit, no control on top).
bool App::overApp(AppWindow &w) {
    const std::string under = w.ui.under(kit::kClick | kit::kDrag);
    return under.empty() || draw::ownDrawing(w.s, under);
}

uint32_t App::resizeCursor(uint32_t edge) {
    switch (edge) {
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_TOP_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_LEFT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE;
    case XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE;
    default: return WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;
    }
}

// A window's controls by keyboard and on the accessibility bus (reach.hpp).
void App::reachWindow(AppWindow &w) {
    AppWindow *raw = &w;
    w.ui.setFocusable(true);
    w.reach = std::make_unique<Reach>(
        w.ui, w.dirty, pkg_.manifest.name.empty() ? pkg_.manifest.id : pkg_.manifest.name,
        Reach::Hooks{
            .button =
                [this, raw](SkPoint at, uint32_t b, bool down) {
                    const double x = raw->px, y = raw->py;
                    raw->px = at.x(), raw->py = at.y();
                    button(raw, b, down, 0, true);
                    raw->px = x, raw->py = y;
                },
            .key = [this, raw](uint32_t sym, uint32_t mods, const std::string &utf8) { key(raw, sym, mods, utf8, true); },
            .scroll =
                [this, raw](SkPoint at, float dx, float dy) {
                    if (!(dy && draw::surfaceScroll(raw->s, at.x(), at.y(), dy))) pointerEvent(*raw, SWR_POINTER_SCROLL, at.x(), at.y(), dy, dx);
                },
            .rules =
                [raw] {
                    kit::FocusMap::Rules r;
                    r.scope = raw->scope;
                    r.order = {"frame/top", "frame/left", "frame/content", "frame/right", "frame/bottom"};
                    r.asDrawn = {"frame/bottom"};  // a transport has two rows and no order by place
                    return r;
                },
            .typing = [raw] { return draw::typing(raw->s); },
            .stopTyping = [raw] { draw::stopTyping(raw->s); },
            .selectAll = [raw] { draw::selectField(raw->s); },
            .keepsTab = [raw] { bool area = false; return draw::typing(raw->s, &area) && area; },
            .replaceText =
                [raw](const std::string &text) {
                    draw::TextState ts;
                    if (!draw::textState(raw->s, ts)) return;
                    const uint32_t at = std::min<uint32_t>(ts.cursor, uint32_t(ts.surrounding.size()));
                    draw::imeCommit(raw->s, text, at, uint32_t(ts.surrounding.size()) - at);
                },
            .home = w.frame ? "frame/content" : "",
        });
}

bool App::reaching() const {
    return std::any_of(windows_.begin(), windows_.end(), [](const auto &w) { return w->reach && w->reach->acting(); });
}

void App::button(AppWindow *w, uint32_t button, bool down, uint32_t serial, bool made) {
    auto frameHit = [](const kit::Event &e) { return e.id.compare(0, 6, "frame/") == 0; };
    if (down) {
        w->pressed = true;
        w->pressSerial = serial;
        const kit::Event e = w->ui.press(button);
        // A press on the frame's header row that no control took moves the window (twice:
        // maximizes it); the app never sees it.
        if (w->frame && !made && button == 0x110 && draw::ownDrawing(w->s, e.id) && w->frame->movesAt(float(w->px), float(w->py))) {
            w->framePress = true;
            if (w->frame->movePress(nowMs())) w->wl->setMaximized(!w->wl->maximized);
            else w->wl->move(serial);
            return;
        }
        if (!e.id.empty() && !frameHit(e)) draw::surfaceEvent(w->s, e);
    } else {
        const kit::Event e = w->ui.release(button);
        w->pressed = false;
        if (w->framePress) {
            w->framePress = false;
            w->dirty = true;
            return;
        }
        if (w->frame && frameHit(e)) {
            w->ui.takeDirty();
            frameAct(w, w->frame->event(e, nowMs()));  // w may be gone (Close)
            return;
        }
        if (!e.id.empty()) draw::surfaceEvent(w->s, e);
    }
    w->ui.takeDirty();
    w->dirty = true;
    afterCall();
}

void App::key(AppWindow *w, uint32_t sym, uint32_t mods, const std::string &utf8, bool again) {
    const uint32_t m = mods & (SWR_MOD_SHIFT | SWR_MOD_CTRL | SWR_MOD_ALT | SWR_MOD_SUPER);  // MS_MOD_* share the bits
    const std::string text = (m & (SWR_MOD_CTRL | SWR_MOD_SUPER)) ? std::string() : utf8;
    // Tab goes through the window's controls, unless the app has a use of its own for it (while none of them has the ring)
    const bool travel = !(m & ~SWR_MOD_SHIFT) && (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab || sym == XKB_KEY_F6);
    if (travel && !again && !w->reach->holds() && !draw::typing(w->s) && alive() && draw::surfaceKey(w->s, sym, m, text)) return afterCall();
    if (w->reach->key(sym, mods, utf8)) return afterCall();
    if (travel) return;
    const bool taken = alive() && draw::surfaceKey(w->s, sym, m, text);
    afterCall();
    // A popout-kind window goes with Escape unless the app took it.
    if (!taken && sym == kEscape && (w->decl.kind == "popout" || !alive())) requestClose(w);
}

void App::wireInput() {
    d_.ime = [this](Window *wl, const Display::Ime &e) {
        AppWindow *w = find(wl);
        if (!w || !alive()) return;
        if (!e.commit.empty() || e.before || e.after) draw::imeCommit(w->s, e.commit, e.before, e.after);
        draw::imePreedit(w->s, e.preedit, e.preeditCursor);
        w->dirty = true;
        afterCall();
    };
    d_.motion = [this](Window *wl, double x, double y) {
        onMotion(wl, x, y, true);
    };
    // A drag of text: the drawing library finds what takes it under the ui's pointer (no pointer
    // events come while it lasts, so the pointer is ours to move).
    d_.dnd->over = [this](Window *wl, double x, double y) {
        AppWindow *w = find(wl);
        if (!w || !alive()) return false;
        w->ui.pointerMove(x, y);
        return draw::surfaceDragOver(w->s);
    };
    d_.dnd->leave = [this](Window *wl) {
        if (AppWindow *w = find(wl)) {
            draw::surfaceDragLeave(w->s);
            w->ui.pointerLeave();
            w->dirty = true;
        }
    };
    d_.dnd->drop = [this](Window *wl, double x, double y, const std::string &text) {
        AppWindow *w = find(wl);
        if (!w || !alive()) return;
        lastInputMs = nowMs();
        w->ui.pointerMove(x, y);
        draw::surfaceDrop(w->s, text);
        w->dirty = true;
        afterCall();
    };
    d_.dnd->ended = [this] {
        for (auto &w : windows_) draw::surfaceDragEnded(w->s);
    };
    d_.leave = [this](Window *wl) {
        if (HostWindow *h = hostWindow(wl)) {
            h->leave();
            return;
        }
        AppWindow *w = find(wl);
        if (!w) return;
        // A press still held here was taken by a compositor grab (begin-move, a resize): its
        // release never comes to us (an ordinary drag keeps the pointer: no leave until it's up).
        w->pressed = false;
        w->framePress = false;
        w->edge = 0;
        w->ui.pointerLeave();
        if (w->inside) pointerEvent(*w, SWR_POINTER_LEAVE, 0, 0);
        w->inside = false;
        w->dirty = true;
        afterCall();
    };
    d_.button = [this](Window *wl, uint32_t button, bool down, uint32_t serial) {
        if (kit::Ui::setTouchOnly(false)) {
            for (auto &win : windows_) win->dirty = true;
        }
        if (find(wl)) lastInputMs = nowMs();
        if (HostWindow *h = hostWindow(wl)) {
            h->button(button, down);
            afterCall();  // its answer
            return;
        }
        AppWindow *w = find(wl);
        if (!w) return;
        if (down) w->reach->pressed();
        if (down && (button == 0x116 || button == 0x113)) {  // BTN_SIDE / BTN_BACK -> XF86Back
            if (alive()) draw::surfaceKey(w->s, 0x1008ff26u, 0, {});
            w->ui.takeDirty();
            w->dirty = true;
            afterCall();
            return;
        }
        if (down && (button == 0x117 || button == 0x114)) {  // BTN_EXTRA / BTN_FORWARD -> XF86Forward
            if (alive()) draw::surfaceKey(w->s, 0x1008ff27u, 0, {});
            w->ui.takeDirty();
            w->dirty = true;
            afterCall();
            return;
        }
        if (down && w->edge && button == 0x110) {  // BTN_LEFT on the edge band: the compositor resizes it
            w->wl->resize(serial, w->edge);
            w->edge = 0;
            return;
        }
        this->button(w, button, down, serial, false);
    };
    d_.scroll = [this](Window *wl, double dx, double dy, int v120, uint32_t source) {
        const double sy = kit::scrollDelta(dy, v120, source);
        const double sx = kit::scrollDelta(dx, 0, source);
        if (HostWindow *h = hostWindow(wl)) {
            if (sy) h->scroll(sy);
            return;
        }
        AppWindow *w = find(wl);
        if (!w) return;
        // Host scroll areas take vertical scrolls; a sideways one goes to the app.
        if (!(sy && draw::surfaceScroll(w->s, float(w->px), float(w->py), float(sy))))
            pointerEvent(*w, SWR_POINTER_SCROLL, float(w->px), float(w->py), float(sy), float(sx));
        afterCall();
    };
    d_.key = [this](Window *wl, uint32_t sym, uint32_t mods, const std::string &utf8) {
        if (find(wl)) lastInputMs = nowMs();
        if (HostWindow *h = hostWindow(wl)) {
            h->typed(sym, mods, utf8);
            afterCall();
            return;
        }
        if (AppWindow *w = find(wl)) key(w, sym, mods, utf8, false);
    };
    // Releases go to the app's key() only (pressed false), never to a host control: an app tracks
    // what is held with them (an editor's Space to pan, Shift and Alt during a drag).
    d_.keyUp = [this](Window *wl, uint32_t sym, uint32_t mods) {
        AppWindow *w = find(wl);
        if (!w || !w->s.obj || !alive()) return;
        swr_key_event ke{};
        ke.sym = sym;
        ke.mods = mods;
        ke.pressed = 0;
        const swr_obj obj = w->s.obj;
        call("key", [&] { return swr_obj_key(p, obj, &ke, nullptr); });
        afterCall();
    };
    d_.keyboardFocus = [this](Window *wl, bool) {
        if (AppWindow *w = find(wl)) w->dirty = true;
    };
    d_.touchDown = [this](Window *wl, int32_t id, double x, double y, uint32_t serial) {
        if (kit::Ui::setTouchOnly(true)) {
            for (auto &win : windows_) win->dirty = true;
        }
        if (HostWindow *h = hostWindow(wl)) {
            auto &hand = hostTouch_[wl];
            for (const auto &a : hand.down(id, x, y, nowMs(), serial, kit::TouchHand::Grab::No)) {
                if (a.kind == kit::TouchHand::Action::Scroll) h->scroll(a.dy);
            }
            return;
        }
        AppWindow *w = find(wl);
        if (!w) return;
        lastInputMs = nowMs();
        applyTouch(*w, w->touchHand.down(id, x, y, nowMs(), serial, touchGrabAt(*w, x, y)));
    };
    d_.touchMotion = [this](Window *wl, int32_t id, double x, double y) {
        if (HostWindow *h = hostWindow(wl)) {
            if (auto it = hostTouch_.find(wl); it != hostTouch_.end()) {
                for (const auto &a : it->second.motion(id, x, y, nowMs())) {
                    if (a.kind == kit::TouchHand::Action::Scroll) h->scroll(a.dy);
                }
            }
            return;
        }
        if (AppWindow *w = find(wl)) applyTouch(*w, w->touchHand.motion(id, x, y, nowMs()));
    };
    d_.touchUp = [this](Window *wl, int32_t id) {
        if (HostWindow *h = hostWindow(wl)) {
            if (auto it = hostTouch_.find(wl); it != hostTouch_.end()) {
                for (const auto &a : it->second.up(id, nowMs())) {
                    if (a.kind == kit::TouchHand::Action::Tap) {
                        h->motion(a.x, a.y);
                        h->button(0x110, true);
                        h->button(0x110, false);
                        h->leave();
                    } else if (a.kind == kit::TouchHand::Action::RightClick) {
                        h->motion(a.x, a.y);
                        h->button(0x111, true);
                        h->button(0x111, false);
                        h->leave();
                    } else if (a.kind == kit::TouchHand::Action::Scroll) {
                        h->scroll(a.dy);
                    }
                }
                afterCall();
            }
            return;
        }
        if (AppWindow *w = find(wl)) applyTouch(*w, w->touchHand.up(id, nowMs()));
    };
    d_.touchCancel = [this](Window *wl) {
        if (auto it = hostTouch_.find(wl); it != hostTouch_.end()) it->second.cancel();
        if (AppWindow *w = find(wl)) applyTouch(*w, w->touchHand.cancel());
    };
    d_.enableTouch();
}

void App::onMotion(Window *wl, double x, double y, bool fromPointer) {
    if (fromPointer && kit::Ui::setTouchOnly(false)) {
        for (auto &win : windows_) win->dirty = true;
    }
    if (HostWindow *h = hostWindow(wl)) {
        h->motion(x, y);
        return;
    }
    AppWindow *w = find(wl);
    if (!w) return;
    w->px = x, w->py = y;
    // A resizable window's edge band: the resize cursor, and a press there resizes (the app
    // never sees the pointer there: it has left the content).
    w->edge = (!fromPointer || w->pressed) ? 0 : resizeEdge(*w, x, y);
    if (w->edge) {
        d_.cursor(resizeCursor(w->edge));
        if (w->inside) {
            w->ui.pointerLeave();
            pointerEvent(*w, SWR_POINTER_LEAVE, 0, 0);
            w->inside = false;
            w->dirty = true;
        }
        afterCall();
        return;
    }
    w->ui.pointerMove(x, y);
    if (w->pressed)
        if (const kit::Event e = w->ui.drag()) draw::surfaceEvent(w->s, e);
    pointerEvent(*w, w->inside ? SWR_POINTER_MOTION : SWR_POINTER_ENTER, float(x), float(y));
    w->inside = true;
    if (fromPointer) {
        // The app's own shape over its drawing (frame.set-cursor, which `pointerEvent` may just have
        // changed), a hand over a control.
        const bool hidden = player && !player->pointerShown() && w == playerWindow();
        d_.cursor(hidden ? Display::kNoCursor : overApp(*w) ? w->cursor : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
    }
    if (w->ui.takeDirty()) w->dirty = true;
    afterCall();
}

kit::TouchHand::Grab App::touchGrabAt(AppWindow &w, double x, double y) const {
    if (w.frame && w.frame->movesAt(float(x), float(y))) {
        w.ui.pointerMove(x, y);
        const bool own = w.ui.over().empty() || draw::ownDrawing(w.s, w.ui.over());
        w.ui.pointerLeave();
        if (own) return kit::TouchHand::Grab::TitleBar;
    }
    const auto kind = w.ui.touchGrabAt(x, y, 0);
    if (kind == kit::Ui::TouchArea::Sideways) return kit::TouchHand::Grab::Sideways;
    if (kind == kit::Ui::TouchArea::Any) return kit::TouchHand::Grab::Any;
    return kit::TouchHand::Grab::No;
}

void App::applyTouch(AppWindow &w, const kit::TouchHand::Out &actions) {
    for (const auto &a : actions) {
        switch (a.kind) {
        case kit::TouchHand::Action::Tap:
            w.px = a.x; w.py = a.y;
            w.ui.pointerMove(a.x, a.y);
            pointerEvent(w, SWR_POINTER_ENTER, float(a.x), float(a.y));
            w.inside = true;
            button(&w, 0x110, true, a.serial, false);
            button(&w, 0x110, false, a.serial, false);
            w.ui.pointerLeave();
            if (w.inside) pointerEvent(w, SWR_POINTER_LEAVE, 0, 0);
            w.inside = false;
            w.dirty = true;
            afterCall();
            break;
        case kit::TouchHand::Action::RightClick:
            w.px = a.x; w.py = a.y;
            w.ui.pointerMove(a.x, a.y);
            pointerEvent(w, SWR_POINTER_ENTER, float(a.x), float(a.y));
            w.inside = true;
            button(&w, 0x111, true, a.serial, false);
            button(&w, 0x111, false, a.serial, false);
            w.ui.pointerLeave();
            if (w.inside) pointerEvent(w, SWR_POINTER_LEAVE, 0, 0);
            w.inside = false;
            w.dirty = true;
            afterCall();
            break;
        case kit::TouchHand::Action::DragStart:
            if (a.titleBar) {
                w.touchDragging = false;
                w.wl->move(a.serial);
            } else {
                w.touchDragging = true;
                w.px = a.fromX; w.py = a.fromY;
                w.ui.pointerMove(a.fromX, a.fromY);
                pointerEvent(w, SWR_POINTER_ENTER, float(a.fromX), float(a.fromY));
                w.inside = true;
                button(&w, 0x110, true, a.serial, false);
                onMotion(w.wl.get(), a.x, a.y, false);
            }
            break;
        case kit::TouchHand::Action::DragMove:
            if (w.touchDragging) onMotion(w.wl.get(), a.x, a.y, false);
            break;
        case kit::TouchHand::Action::DragEnd:
            if (w.touchDragging) {
                w.touchDragging = false;
                if (a.cancelled) {
                    w.pressed = false;
                    w.framePress = false;
                    w.ui.cancelPress();
                } else {
                    onMotion(w.wl.get(), a.x, a.y, false);
                    button(&w, 0x110, false, 0, false);
                }
                w.ui.pointerLeave();
                if (w.inside) pointerEvent(w, SWR_POINTER_LEAVE, 0, 0);
                w.inside = false;
                w.dirty = true;
                afterCall();
            }
            break;
        case kit::TouchHand::Action::Scroll:
            w.px = a.x; w.py = a.y;
            if (!(a.dy && draw::surfaceScroll(w.s, float(a.x), float(a.y), float(a.dy))))
                pointerEvent(w, SWR_POINTER_SCROLL, float(a.x), float(a.y), float(a.dy), float(a.dx));
            w.dirty = true;
            afterCall();
            break;
        case kit::TouchHand::Action::ScrollStop:
        case kit::TouchHand::Action::PinchBegin:
        case kit::TouchHand::Action::PinchUpdate:
        case kit::TouchHand::Action::PinchEnd:
            break;
        }
    }
}

// ---- the loop ----

void App::tick() {
    const uint64_t now = nowMs();
    // Timers due (a callback may cancel or add timers: walk a copy of the ids).
    std::vector<uint32_t> due;
    for (auto &[id, t] : timers)
        if (t.due <= now) due.push_back(id);
    for (uint32_t id : due) {
        auto it = timers.find(id);
        if (it == timers.end()) continue;
        if (it->second.repeat) it->second.due = now + it->second.interval;
        else timers.erase(it);
        call("timer", [&] { return swr_plugin_timer(p, id); });
        afterCall();
    }
    for (auto &w : windows_) {
        if (w->repaintAt && w->repaintAt <= now) w->dirty = true, w->repaintAt = 0;
        if (w->touchHand.active()) applyTouch(*w, w->touchHand.tick(now));
    }
    for (HostWindow *h : {static_cast<HostWindow *>(picker_.get()), static_cast<HostWindow *>(card_.get())}) {
        if (!h) continue;
        auto it = hostTouch_.find(h->wl());
        if (it == hostTouch_.end() || !it->second.active()) continue;
        for (const auto &a : it->second.tick(now)) {
            if (a.kind == kit::TouchHand::Action::Scroll) h->scroll(a.dy);
        }
    }
    if (leaveAsked && background_ != Background::None) {  // the interface layer's SIGUSR1: not wanted any more
        log(1, "the background run was ended");
        background_ = Background::None;
    }
    if (background_ == Background::Interval && now >= backgroundUntil_) {
        log(2, "the background run took 2 minutes: ended (call app-host.quit when done)");
        background_ = Background::None;
    }
    if (regranted_ && background_ != Background::None && windows_.empty() && edits_.empty()) {
        log(1, "its permissions changed: starting again");
        exitCode_ = 76;  // ext_background.cpp kAgain
        quitAsked = true;
        return;
    }
    flushFeeds(false);
    if (now >= nextFileCheck_) {
        nextFileCheck_ = now + (windows_.empty() && background_ != Background::None ? 5000 : 1000);
        if (const int64_t st = stillwater::ui::themeStamp(); st != themeStamp_) {
            themeStamp_ = st;
            stillwater::ui::loadTheme(theme_);
            d_.setUiFamily(theme_.font);
            for (auto &w : windows_) w->dirty = true;
        }
        auto syncLang = [&] {
            stillwater::plugins::syncGlobalUiLanguage();
            if (d_.drawing()) d_.gpu().invalidateTextCache();
            if (const std::string loc = stillwater::i18n::activeLocale(); loc != uiLocale_) {
                uiLocale_ = loc;
                swr_value sv{};
                sv.kind = SWR_VALUE_TEXT;
                sv.text = S(loc);
                call("setting-changed", [&] { return swr_plugin_setting_changed(p, S("locale"), &sv); });
                afterCall();
            }
            for (auto &w : windows_) w->dirty = true;
        };
        // Turned off (Settings, sw-plugin, the package removed): the app ends, its playback with it.
        if (const int64_t st = stampOf(plugins::enabledPath()); st != enabledStamp_) {
            enabledStamp_ = st;
            plugins::EnabledList list;
            list.load();
            if (!list.enabled(pkg_.manifest.id)) {
                log(1, "the package was turned off: quitting");
                quitAsked = true;
                return;
            }
            std::string hosts;
            const uint32_t perms = pkg_.manifest.permissions & list.granted(pkg_.manifest.id);
            if (perms & plugins::PermNet)
                for (const auto &h : list.hosts(pkg_.manifest)) hosts += h.text + ' ';
            regranted_ = perms != perms_ || hosts != hostsText_;
            if (sockets)
                for (const auto &[id, has] : sockets->refresh()) endpointChanged(id, has);
            syncLang();
        }
        if (const int64_t st = stampOf(plugins::LanguageConfig::path()); st != langConfigStamp_) {
            langConfigStamp_ = st;
            syncLang();
        }
        // A folder granted or taken back elsewhere (Settings' Remove): tell the app.
        if (folders)
            for (const auto &[folder, granted] : folders->refresh()) folderChanged(folder, granted);
        // Settings may have changed it (its page in Settings): tell the app what changed.
        if (settings)
            for (const std::string &key : settings->load())
                if (const auto v = settings->get(key)) {
                    const swr_value sv = toSwr(*v);
                    call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(key), &sv); });
                    afterCall();
                }
    }
}

void App::accept(int listenFd) {
    const int fd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return;
    // "<app id>\0<arg>\0<arg>..." until the sender closes; at most 64 KiB, 1 s.
    std::string msg;
    char buf[4096];
    const uint64_t until = nowMs() + 1000;
    while (msg.size() < 65536 && nowMs() < until) {
        pollfd pf{fd, POLLIN, 0};
        if (poll(&pf, 1, int(until - nowMs())) <= 0) break;
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n <= 0) break;
        msg.append(buf, size_t(n));
    }
    // An offer to a stack, or word of an item edited elsewhere (stacks.cpp): the sender waits on this
    // connection for the answers.
    const bool stack = msg.find(std::string("\0--stack\0", 9)) == msg.find('\0') && msg.find('\0') != std::string::npos;
    const bool offer = msg.find(std::string("\0--offer\0", 9)) != std::string::npos;
    if (offer) offerReplyFd = fd;
    else if (!stack) ::close(fd);
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= msg.size()) {
        const size_t end = msg.find('\0', at);
        parts.push_back(msg.substr(at, end == std::string::npos ? std::string::npos : end - at));
        if (end == std::string::npos) break;
        at = end + 1;
    }
    if (!parts.empty() && parts.back().empty()) parts.pop_back();
    if (parts.size() == 2 && parts[0].empty() && parts[1] == "--background") {  // stillwater-app --service
        activateBackground();
        return;
    }
    if (parts.empty() || !pkg_.manifest.app(parts[0])) {
        log(2, "activation for an unknown app ignored");
        if (offer || stack) ::close(fd), offerReplyFd = -1;
        return;
    }
    const std::string appId = parts[0];
    parts.erase(parts.begin());
    if (stack) return stackAsked(parts, fd);
    activate(appId, parts);
}

void App::mediaEvents() {
    if (!media) return;
    const Media::Events e = media->takeEvents();
    auto tell = [&](const char *key, int64_t n) {
        swr_value v{};
        v.kind = SWR_VALUE_INTEGER;
        v.integer = n;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(std::string(key)), &v); });
        afterCall();
    };
    if (e.queue) tell("media:queue", e.queueSerial);
    if (e.status) tell("media:status", e.statusSerial);
    for (uint32_t id : e.scans) tell("media:scan", id);
    for (uint32_t id : e.covers) tell("media:cover", id);
    for (uint32_t idx : e.needUrl) tell("media:need-url", idx);
}

void App::videoEvents() {
    if (!video) return;
    const Video::Events e = video->takeEvents();
    auto tellInt = [&](const char *key, int64_t n) {
        swr_value v{};
        v.kind = SWR_VALUE_INTEGER;
        v.integer = n;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(std::string(key)), &v); });
        afterCall();
    };
    auto tellBool = [&](const char *key, bool b) {
        swr_value v{};
        v.kind = SWR_VALUE_BOOLEAN;
        v.boolean = b ? 1 : 0;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(std::string(key)), &v); });
        afterCall();
    };
    auto tellStr = [&](const char *key, const std::string &s) {
        swr_value v{};
        v.kind = SWR_VALUE_TEXT;
        v.text = S(s);
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(std::string(key)), &v); });
        afterCall();
    };
    if (e.status) tellInt("video:status", e.statusSerial);
    if (e.ended) tellBool("video:ended", true);
    if (e.failed) tellBool("video:failed", true);
    if (e.hasClosed) tellStr("video:closed", e.closedReason);
    if (e.next) tellBool("video:next", true);
    if (e.prev) tellBool("video:prev", true);
    for (const auto &[name, arg] : e.actions) {
        stillwater::json::Value obj;
        obj.kind = stillwater::json::Value::Object;
        stillwater::json::Value n, a;
        n.kind = stillwater::json::Value::String;
        n.s = name;
        a.kind = stillwater::json::Value::String;
        a.s = arg;
        obj.o.emplace_back("name", std::move(n));
        obj.o.emplace_back("argument", std::move(a));
        tellStr("video:action", stillwater::json::dump(obj));
    }
}

void App::montageEvents() {
    if (!montage) return;
    for (const auto &e : montage->takeEvents()) {
        swr_value v{};
        v.kind = e.isBool ? SWR_VALUE_BOOLEAN : SWR_VALUE_INTEGER;
        v.boolean = e.n != 0, v.integer = e.n;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(e.key), &v); });
        afterCall();
    }
}

AppWindow *App::playerWindow() const {
    for (auto &w : windows_)
        if (w->decl.layer == "video") return w.get();
    return nullptr;
}

void App::playerEvents() {
    if (dead_) {  // the package stopped: its owner hears of it, and the next film gets a new process
        player->stop("crashed");
        quitAsked = true;
        return;
    }
    for (const auto &e : player->takeEvents()) tellBoolean(e.key, e.yes);
    AppWindow *w = playerWindow();
    if (!w) return;
    if (player->takeRepaint()) w->dirty = true;
    if (const auto full = player->takeFullscreenWish(); full && *full != w->wl->fullscreen) w->wl->setFullscreen(*full);
    // The film's shape is said by the smallest size: whoever sizes the window goes by that (roles/pip.cpp). Of the sizes
    // about as small, the one whose whole px come nearest to it.
    if (const auto [fw, fh] = player->shape(); fw > 0 && fh > 0) {
        const double shape = std::clamp(double(fw) / fh, 0.3, 4.0);
        int bw = 0, bh = 0;
        double off = 1e9;
        for (int h = shape < 1 ? 200 : 113; h <= (shape < 1 ? 400 : 226); ++h) {
            const int at = int(std::lround(h * shape));
            if (const double o = std::abs(double(at) / h - shape); o < off - 1e-9) bw = at, bh = h, off = o;
        }
        w->wl->setMinSize(bw, bh);
    }
    if (d_.pointerWindow() == w->wl.get() && w->inside && !w->edge) d_.cursor(!player->pointerShown() ? Display::kNoCursor : w->cursor);
}

void App::resolverEvents() {
    if (!resolver) return;
    for (const auto &ev : resolver->finished()) {
        const char *prefix = ev.kind == Resolver::Kind::Auth ? "auth:" : ev.kind == Resolver::Kind::Extract ? "extract:" : "resolve:";
        swr_value v{};
        v.kind = SWR_VALUE_BOOLEAN;
        v.boolean = ev.ok ? 1 : 0;
        call("setting-changed", [&] { return swr_plugin_setting_changed(p, S(std::string(prefix) + std::to_string(ev.id)), &v); });
        afterCall();
    }
}

bool App::keepForMedia(uint64_t now) {
    if (!media || dead_) return false;
    if (!windows_.empty() || media->playing()) {
        static const uint64_t idle = [] {  // tests shorten it: STILLWATER_MEDIA_IDLE_S
            const char *s = std::getenv("STILLWATER_MEDIA_IDLE_S");
            return (s && *s ? std::strtoull(s, nullptr, 10) : 600) * 1000;
        }();
        mediaIdleUntil_ = now + idle;
        return media->playing();
    }
    return media->active() && now < mediaIdleUntil_;
}

int App::run(int listenFd) {
    auto keep = [&] { return !windows_.empty() || !offers_.empty() || (!edits_.empty() && !dead_) || picker_ || card_ || keepForMedia(nowMs()) || (video && video->open() && !dead_) || player || (montage && montage->saving() && !dead_) || (background_ != Background::None && !dead_); };
    while (!quitAsked && keep()) {
        tick();
        for (size_t i = 0; i < windows_.size(); ++i) {
            AppWindow &w = *windows_[i];
            if (w.dirty && w.wl->ready(nowMs())) paint(w);
        }
        for (HostWindow *h : {static_cast<HostWindow *>(picker_.get()), static_cast<HostWindow *>(card_.get())})
            if (h && h->dirty() && h->ready(nowMs())) h->draw(nowMs());
        if (media) {
            mediaEvents();
            media->flush();
        }
        if (video) videoEvents();
        if (montage) montageEvents();
        if (player) {
            playerEvents();
            if (windows_.empty() && player->idle(nowMs())) break;
        }
        if (resolver) resolverEvents();
        if (quitAsked || !keep()) break;

        // How long to sleep: the next timer, a caret blink, the next file check.
        uint64_t next = std::min(nextFileCheck_, nextOfferDue());
        for (auto &[id, t] : timers) next = std::min(next, t.due);
        if (feedsDue_) next = std::min(next, feedsDue_);
        if (background_ == Background::Interval) next = std::min(next, backgroundUntil_);
        for (auto &w : windows_) {
            if (w->repaintAt) next = std::min(next, w->repaintAt);
            if (const uint64_t t = w->touchHand.nextMs(); t) next = std::min(next, t);
            if (w->dirty && !w->wl->framePending) next = std::min(next, w->wl->restUntil);  // a frame that changed nothing
        }
        for (HostWindow *h : {static_cast<HostWindow *>(picker_.get()), static_cast<HostWindow *>(card_.get())}) {
            if (!h) continue;
            if (h->dirty()) next = std::min(next, h->restUntil());
            if (auto it = hostTouch_.find(h->wl()); it != hostTouch_.end())
                if (const uint64_t t = it->second.nextMs(); t) next = std::min(next, t);
        }
        const uint64_t now = nowMs();
        int timeout = next <= now ? 0 : int(std::min<uint64_t>(next - now, windows_.empty() && background_ != Background::None ? 5000 : 1000));
        if (media) {
            if (const int t = media->timeoutMs(); t >= 0) timeout = std::min(timeout, t);
            if (media->hasEvents()) timeout = 0;  // what a call just changed: tell the app now
        }
        if (video) {
            if (const int t = video->timeoutMs(); t >= 0) timeout = std::min(timeout, t);
            if (video->hasEvents()) timeout = 0;
        }
        if (montage && montage->hasEvents()) timeout = 0;
        if (player) {
            if (const int t = player->timeoutMs(nowMs()); t >= 0) timeout = std::min(timeout, t);
            if (player->hasEvents()) timeout = 0;
        }
        if (resolver && resolver->hasFinished()) timeout = 0;
        if (!stackSay_.empty()) timeout = 0;

        while (wl_display_prepare_read(d_.display) != 0) wl_display_dispatch_pending(d_.display);
        if (wl_display_flush(d_.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(d_.display);
            log(3, "lost the Wayland connection");
            return 1;
        }
        std::vector<pollfd> fds = {{wl_display_get_fd(d_.display), POLLIN, 0}, {d_.repeatFd(), POLLIN, 0}, {listenFd, POLLIN, 0},
                          {net ? net->fd() : -1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0},
                          {video ? video->fd() : -1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0},
                          {decoder ? decoder->fd() : -1, POLLIN, 0}, {sockets ? sockets->fd() : -1, POLLIN, 0}, {card_ ? card_->fd() : -1, POLLIN, 0},
                          {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0},
                          {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}, {-1, POLLIN, 0}};  // a negative fd is skipped by poll
        if (media) {
            const std::vector<int> mf = media->fds();
            for (size_t i = 0; i < mf.size() && i < 4; ++i) fds[4 + i].fd = mf[i];
        }
        if (resolver) {
            const std::vector<int> rf = resolver->fds();
            for (size_t i = 0; i < rf.size() && i < 2; ++i) fds[9 + i].fd = rf[i];
        }
        if (montage) {
            const std::vector<int> mf = montage->fds();
            for (size_t i = 0; i < mf.size() && i < 3; ++i) fds[14 + i].fd = mf[i];
        }
        if (player) {
            const auto pf = player->fds();
            for (size_t i = 0; i < pf.size(); ++i) fds[17 + i].fd = pf[i];
        }
        // The accessibility bus, by window (one may be gone by the time it is read: find it again)
        std::vector<std::pair<const Window *, size_t>> readers;
        for (auto &w : windows_) readers.push_back({w->wl.get(), fds.size()}), fds.push_back({w->reach->fd(), POLLIN, 0});
        for (HostWindow *h : {static_cast<HostWindow *>(picker_.get()), static_cast<HostWindow *>(card_.get())})
            if (h) readers.push_back({h->wl(), fds.size()}), fds.push_back({h->reach().fd(), POLLIN, 0});
        const int r = poll(fds.data(), fds.size(), timeout);
        if (r > 0 && (fds[0].revents & POLLIN)) {
            if (wl_display_read_events(d_.display) < 0) {
                log(3, "lost the Wayland connection");
                return 1;
            }
        } else {
            wl_display_cancel_read(d_.display);
        }
        if (r > 0 && (fds[0].revents & (POLLERR | POLLHUP))) {
            log(3, "the Wayland connection closed");
            return 1;
        }
        if (wl_display_dispatch_pending(d_.display) < 0) return 1;
        if (r > 0 && (fds[1].revents & POLLIN)) d_.repeat();
        if (r > 0 && listenFd >= 0 && (fds[2].revents & POLLIN)) accept(listenFd);
        if (r > 0 && net && (fds[3].revents & POLLIN)) netFinished();
        if (r > 0 && decoder && (fds[11].revents & POLLIN)) imagesDecoded();
        if (r > 0 && sockets && (fds[12].revents & POLLIN))
            for (const auto &[id, open] : sockets->changed()) tellBoolean("socket:" + std::to_string(id), open);
        if (r > 0 && card_ && fds[13].revents) card_->readable();
        if (r > 0)
            for (const auto &[wl, at] : readers) {
                if (!fds[at].revents) continue;
                if (HostWindow *h = hostWindow(wl)) h->reach().readable();
                else for (auto &w : windows_)
                    if (w->wl.get() == wl) { w->reach->readable(); break; }
                afterCall();
            }
        if (media) media->dispatch();  // mpv, the workers, the bus: cheap when nothing is there
        if (video) video->dispatch();
        if (montage) montage->dispatch();
        if (player) player->dispatch(nowMs());
        if (resolver) resolver->dispatch();
        afterCall();
        offersDue(nowMs());
        stackEvents();
    }
    offersDue(nowMs(), true);
    flushFeeds(true);
    return exitCode_;
}

}  // namespace swapp
