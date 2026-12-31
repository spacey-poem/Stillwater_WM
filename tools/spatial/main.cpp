// stillwater-spatial: what a window plays, heard from its side of the screen (docs/spatial-audio-plan.md).
//
// The interface says which stream is whose and where that window is; this program does the sound, so that a reload, a
// hang or a crash over there is never heard. For each stream it is told of it makes a sink of its own, has PipeWire send
// the stream there, and plays what comes in to whatever output is in use.
//
//     app's stream -> [our sink -> the engine in use (engine.hpp), a plugin's -> our stream] -> the output
//
// Beside the engine there is always a plain way (two gains a side: pan.hpp; on headphones the sound as it came), faded to and from: until
// there is an engine, while another takes over, and when one fails.
//
// The stream is sent by our sink's *name*. WirePlumber remembers a stream's target only by its serial, so nothing is
// remembered of us: if this program dies, the sink goes, and the stream is on the usual output again.
// Nor does it remember us when it is started anew, which it is each time another person comes on screen (system/userswitch/devices.cpp):
// where streams are sent goes with it, and is said again to the next one.
// A stream someone has sent somewhere (a mixer's "play on") is left alone, also when they do it later.
//
// It hears from the interface on myshell-wm.sock (HELLO spatial), a line each; --stdin: there instead, for tests.
//     EVENT:SPATIAL <node> <left> <right> <top> <bottom> <away>  from here on (spatial::Place); again: moved
//     EVENT:PLACES                                         with it a page the core writes where windows are drawn into, with each
//                                                          frame (plugin.h ms_place). Read for each block of sound: nobody is woken
//     EVENT:SPATIAL_SCREEN <x> <y> <w> <h> <width> <height>  what a place there means (spatial::Screen)
//     EVENT:SPATIAL_LIVE <node> <slot|-1> <fades 0|1>      its place is that slot's; empty: as last told
//     EVENT:SPATIAL_PLAIN <node> <away>                    as the app made it, but still through here: no gap
//     EVENT:SPATIAL_MINIMIZED <node>                       its window is: what is done with it is the engine's to say
//     EVENT:SPATIAL_MODE speakers | headphones             what they are heard on, for all; speakers until told
//     EVENT:SPATIAL_ENGINE <package>                       the engine to use; again: it may have changed
//     EVENT:SPATIAL_FREE <node>                            its own again
//     EVENT:SPATIAL_END                                    all of them, and that was it
// and says
//     SPATIAL_STATE <node> placed | free | taken | gone | failed
//     SPATIAL_PHONES ok | <why not>                        the answer to headphones; "why not": sounds stay as they are on them
//     SPATIAL_ENGINE <package|-> [<why it isn't the chosen one>]  the one in use
// The socket closed: everything is let go, and it ends.
//
// --check PACKAGE_DIR, --render ...: for who writes an engine (check.cpp).
#include "engine.hpp"
#include "pan.hpp"
#include "spatial/where.hpp"

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr size_t kMost = 16;  // streams placed at once
constexpr const char *kTarget = "target.object";

struct Spatial;

struct Route {
    Spatial *all = nullptr;
    uint32_t node = 0;
    std::string name;
    pw_stream *in = nullptr, *out = nullptr;
    spa_hook inHook{}, outHook{};
    bool ready = false, sent = false, leaving = false;
    int ticks = 0;  // while leaving
    // From the main thread to the sound's.
    std::atomic<float> left{-1}, right{1}, top{1}, bottom{-1}, away{0};
    std::atomic<bool> plain{false}, minimized{false}, onPhones{false};
    std::atomic<int> slot{-1};  // of the core's page
    std::atomic<bool> fades{true};
    std::atomic<spatial::Engine *> offered{nullptr};  // the next one, for the sound to take
    std::atomic<spatial::Engine *> given{nullptr};    // and from it: one it is done with, or that failed
    // The sound's: where it is on the way there.
    spatial::Engine *engine = nullptr;
    float nowLeft = -1, nowRight = 1, nowQuieter = 0;
    spatial::Gains gains;
    bool going = false;  // the engine is given the sound
    std::optional<swr_spatial_place> engineAt;  // where it was told last
    float mix = 0;       // 0: the plain way, 1: the engine's
    uint32_t warm = 0;   // samples until the engine has something to say
    int rate = 0;        // the main thread's
    void at(const spatial::Place &p) { left = p.left, right = p.right, top = p.top, bottom = p.bottom, away = p.away, plain = p.plain, minimized = p.minimized; }
    ~Route() { delete engine, delete offered.load(), delete given.load(); }  // (once its streams are gone)
};

struct Spatial {
    pw_main_loop *loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_registry *registry = nullptr;
    pw_metadata *metadata = nullptr;  // WirePlumber's; none while it is away
    uint32_t metadataId = SPA_ID_INVALID;
    spa_hook coreHook{}, registryHook{}, metadataHook{};
    spa_source *timer = nullptr, *socket = nullptr, *bell = nullptr;
    int fd = 0, gotFd = -1;
    // For the sound too. The page stays as long as the program.
    std::atomic<const ms_place *> page{nullptr};
    std::atomic<float> screen[6]{};  // spatial::Screen: x, y, w, h, width, height
    bool viaStdin = false, ending = false;
    std::string held;  // of a line not whole yet
    unsigned made = 0;
    std::map<uint32_t, std::unique_ptr<Route>> routes;
    bool onPhones = false;
    std::unique_ptr<spatial::Engines> engines;
    std::string inUse;  // as last said
    std::set<uint32_t> streams;             // apps' streams there are
    std::map<uint32_t, std::string> sentTo;  // where streams were sent, by whomever

    void say(uint32_t node, const char *what) {
        tell("SPATIAL_STATE " + std::to_string(node) + " " + what);
    }
    void tell(std::string l) {
        l += '\n';
        if (viaStdin) std::fputs(l.c_str(), stdout), std::fflush(stdout);
        else if (fd > 0 && send(fd, l.data(), l.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && errno != EAGAIN) end();
    }
    void line(const std::string &l);
    void mode(bool phones);
    void fit(Route &r);
    void rung();  // an engine is there, or one is done with
    void place(uint32_t node, const spatial::Place &p);
    void release(uint32_t node);
    void sendThere(Route &r);
    void metadataGone();
    void drop(uint32_t node, const char *why);
    void end();
    void tick();
    void ticking(bool on) {
        timespec first{0, on ? 20'000'000 : 0}, each = first;
        pw_loop_update_timer(pw_main_loop_get_loop(loop), timer, on ? &first : nullptr, on ? &each : nullptr, false);
    }
};

// ---------- the sound ----------

// The stream's block is in: ours plays at once, in the same cycle.
void onInput(void *d) {
    Route &r = *static_cast<Route *>(d);
    if (pw_stream_trigger_process(r.out) < 0)
        while (pw_buffer *b = pw_stream_dequeue_buffer(r.in)) pw_stream_queue_buffer(r.in, b);
}

struct Aim {
    spatial::Place place;
    bool live = false;
};

// Where it is to be heard at the end of this block: as told, or, with a slot of the core's page, where the window will be drawn
// when the block is heard, `late` samples after it is given out.
Aim aimed(Route &r, uint64_t samples, uint32_t late) {
    auto get = [](const auto &v) { return v.load(std::memory_order_relaxed); };
    Aim a{{get(r.left), get(r.right), get(r.top), get(r.bottom), get(r.away), get(r.plain), get(r.minimized)}};
    const Spatial &s = *r.all;
    const int slot = get(r.slot);
    const ms_place *page = s.page.load(std::memory_order_acquire);
    ms_place at;
    if (slot < 0 || !page || a.place.plain || a.place.minimized || !spatial::read(page[slot], at)) return a;
    if (spatial::moves(at)) {
        pw_time t{};
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const int64_t now = int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
        if (pw_stream_get_time_n(r.out, &t, sizeof t) == 0 && t.rate.denom) {
            const int64_t later = std::max<int64_t>(t.delay, 0) + int64_t(samples) + late;
            spatial::goOn(at, now, now + later * 1'000'000'000 * t.rate.num / t.rate.denom);
        }
    }
    const spatial::Screen on{get(s.screen[0]), get(s.screen[1]), get(s.screen[2]), get(s.screen[3]), get(s.screen[4]), get(s.screen[5])};
    a.place = spatial::where(at.rect[0], at.rect[1], at.rect[2], at.rect[3], on, get(r.fades));
    a.live = true;
    return a;
}

void ring(Route &r) { pw_loop_signal_event(pw_main_loop_get_loop(r.all->loop), r.all->bell); }

// The engine's part of the sound, over the plain way's that is in ol, orr. From one to the other in 40 ms.
void engine(Route &r, const spatial::Place &p, bool phones, const float *l, const float *rt, float *ol, float *orr, uint32_t n) {
    const bool next = r.offered.load(std::memory_order_acquire) != nullptr;
    if (next && r.mix <= 0 && !r.given.load(std::memory_order_acquire)) {
        spatial::Engine *had = r.engine;
        r.engine = r.offered.exchange(nullptr, std::memory_order_acq_rel), r.going = false;
        if (had) r.given.store(had, std::memory_order_release), ring(r);
    }
    spatial::Engine *e = r.engine;
    if (!e) return;
    const bool wanted = e->phones == phones && !p.plain && !r.offered.load(std::memory_order_acquire);
    if (!wanted && r.mix <= 0) return void(r.going = false);
    bool good = true;
    if (!r.going) r.going = true, r.engineAt.reset(), r.warm = e->late ? e->late + 128 : 0, good = e->reset();
    const swr_spatial_place to{p.left, p.right, p.top, p.bottom, p.away, r.all->screen[5].load(std::memory_order_relaxed) / std::max(1.f, r.all->screen[4].load(std::memory_order_relaxed)), p.minimized};
    if (!r.engineAt || r.engineAt->minimized != to.minimized) r.engineAt = to;
    const swr_spatial_place was = *std::exchange(r.engineAt, to);
    const float step = (wanted ? 1.f : -1.f) / (0.04f * float(e->rate));
    for (uint32_t from = 0; good && from < n; from += spatial::kMostAtOnce) {
        const uint32_t some = std::min(n - from, spatial::kMostAtOnce);
        // `to` is where it is as this block ends: a piece of it is that part of the way.
        const float part = float(from + some) / float(n);
        auto on = [part](float a, float b) { return part >= 1 ? b : a + (b - a) * part; };
        const swr_spatial_place at{on(was.left, to.left), on(was.right, to.right), on(was.top, to.top), on(was.bottom, to.bottom), on(was.away, to.away), to.aspect, to.minimized};
        float el[spatial::kMostAtOnce], er[spatial::kMostAtOnce];
        if (!(good = e->process(at, l + from, rt + from, el, er, some))) break;
        if (wanted && r.mix >= 1) {  // all of it, to the bit
            std::memcpy(ol + from, el, some * sizeof(float)), std::memcpy(orr + from, er, some * sizeof(float));
            continue;
        }
        for (uint32_t k = 0; k < some; ++k) {
            if (r.warm > 0) --r.warm;
            else r.mix = std::clamp(r.mix + step, 0.f, 1.f);
            ol[from + k] += (el[k] - ol[from + k]) * r.mix, orr[from + k] += (er[k] - orr[from + k]) * r.mix;
        }
    }
    if (good) return;
    // It failed: the plain way from here on, and the main thread sees what to do.
    r.mix = 0, r.going = false;
    if (r.given.load(std::memory_order_acquire)) return;  // (at the next block)
    r.engine = nullptr;
    r.given.store(e, std::memory_order_release), ring(r);
}

void onOutput(void *d) {
    Route &r = *static_cast<Route *>(d);
    pw_buffer *in = nullptr;
    while (pw_buffer *b = pw_stream_dequeue_buffer(r.in)) {  // the newest
        if (in) pw_stream_queue_buffer(r.in, in);
        in = b;
    }
    pw_buffer *out = pw_stream_dequeue_buffer(r.out);
    if (!in || !out) {
        if (in) pw_stream_queue_buffer(r.in, in);
        if (out) {
            for (uint32_t c = 0; c < out->buffer->n_datas; ++c) out->buffer->datas[c].chunk->size = 0;
            pw_stream_queue_buffer(r.out, out);
        }
        return;
    }
    const bool phones = r.onPhones.load(std::memory_order_relaxed);
    const Aim aim = aimed(r, out->requested, r.engine && r.engine->phones == phones ? r.engine->late : 0);
    const spa_data *si = in->buffer->datas, *so = out->buffer->datas;
    if (in->buffer->n_datas >= 2 && out->buffer->n_datas >= 2 && si[0].data && si[1].data && so[0].data && so[1].data) {
        uint32_t bytes = std::min({si[0].chunk->size, si[1].chunk->size, so[0].maxsize, so[1].maxsize});
        const uint32_t from0 = std::min(si[0].chunk->offset, si[0].maxsize), from1 = std::min(si[1].chunk->offset, si[1].maxsize);
        bytes = std::min({bytes, si[0].maxsize - from0, si[1].maxsize - from1});
        const uint32_t n = bytes / sizeof(float);
        const float *l = reinterpret_cast<const float *>(static_cast<const char *>(si[0].data) + from0);
        const float *rt = reinterpret_cast<const float *>(static_cast<const char *>(si[1].data) + from1);
        float *ol = static_cast<float *>(so[0].data), *orr = static_cast<float *>(so[1].data);
        spatial::Sides to = spatial::sidesOf(aim.place);
        if (phones) to.left = -1, to.right = 1;  // (never panned)
        // It glides (40 ms) where it is told now and then, or jumps; as the core draws it, it is where it is.
        const bool close = aim.live && std::fabs(to.left - r.nowLeft) < 0.4f && std::fabs(to.right - r.nowRight) < 0.4f;
        const float ease = 1 - std::exp(-float(n) / ((close ? 0.006f : 0.04f) * 48000));
        auto go = [ease](float &now, float to) { now += (to - now) * ease; if (std::fabs(to - now) < 1e-4f) now = to; };
        go(r.nowLeft, to.left), go(r.nowRight, to.right), go(r.nowQuieter, to.quieter);
        const spatial::Gains a = r.gains, b = spatial::gainsFor(r.nowLeft, r.nowRight, r.nowQuieter);
        r.gains = b;
        const float step = n ? 1.f / float(n) : 0;
        for (uint32_t i = 0; i < n; ++i) {
            const float t = float(i + 1) * step, x = l[i], y = rt[i];
            ol[i] = x * (a.ll + (b.ll - a.ll) * t) + y * (a.rl + (b.rl - a.rl) * t);
            orr[i] = x * (a.lr + (b.lr - a.lr) * t) + y * (a.rr + (b.rr - a.rr) * t);
        }
        engine(r, aim.place, phones, l, rt, ol, orr, n);
        for (int c = 0; c < 2; ++c) so[c].chunk->offset = 0, so[c].chunk->stride = sizeof(float), so[c].chunk->size = n * sizeof(float);
    }
    pw_stream_queue_buffer(r.in, in);
    pw_stream_queue_buffer(r.out, out);
}

void onState(void *d, pw_stream_state, pw_stream_state state, const char *error) {
    Route &r = *static_cast<Route *>(d);
    if (state == PW_STREAM_STATE_ERROR) {
        std::fprintf(stderr, "spatial: stream %u: %s\n", r.node, error ? error : "failed");
        r.leaving = true, r.ticks = 1000;  // not from in here: at the next tick
        r.all->ticking(true);
    } else if (state >= PW_STREAM_STATE_PAUSED && !r.ready) {
        r.ready = pw_stream_get_state(r.in, nullptr) >= PW_STREAM_STATE_PAUSED;
        if (r.ready && !r.leaving) r.all->sendThere(r);
    }
}

// The rate it runs at: the graph's.
void onFormat(void *d, uint32_t id, const spa_pod *param) {
    Route &r = *static_cast<Route *>(d);
    spa_audio_info_raw info{};
    if (id != SPA_PARAM_Format || !param || spa_format_audio_raw_parse(param, &info) < 0) return;
    r.rate = int(info.rate);
    r.all->fit(r);
}

const pw_stream_events kIn = [] {
    pw_stream_events e{};
    e.version = PW_VERSION_STREAM_EVENTS, e.state_changed = onState, e.process = onInput;
    return e;
}();
const pw_stream_events kOut = [] {
    pw_stream_events e{};
    e.version = PW_VERSION_STREAM_EVENTS, e.state_changed = onState, e.param_changed = onFormat, e.process = onOutput;
    return e;
}();

// ---------- placing ----------

void Spatial::sendThere(Route &r) {
    if (r.sent || !metadata) return;
    r.sent = true;
    pw_metadata_set_property(metadata, r.node, kTarget, "Spa:String", r.name.c_str());
    say(r.node, "placed");
}

void Spatial::metadataGone() {
    if (!metadata) return;
    spa_hook_remove(&metadataHook);
    pw_proxy_destroy(reinterpret_cast<pw_proxy *>(metadata));
    metadata = nullptr, metadataId = SPA_ID_INVALID;
    sentTo.clear();
    for (auto &[node, r] : routes) r->sent = false;
}

void Spatial::fit(Route &r) {
    r.onPhones = onPhones;
    if (r.rate) engines->ask(r.node, r.rate, onPhones);
}

void Spatial::mode(bool phones) {
    if (phones == onPhones) return;
    onPhones = phones;
    if (phones) engines->ask(0, 48000, true);
    for (auto &[node, route] : routes) fit(*route);
}

void Spatial::rung() {
    for (auto &[node, r] : routes) {
        std::unique_ptr<spatial::Engine> e(r->given.exchange(nullptr, std::memory_order_acq_rel));
        if (e && !e->why().empty()) engines->failed(*e), fit(*r);
    }
    for (auto &a : engines->take()) {
        if (a.renew) {
            if (onPhones) engines->ask(0, 48000, true);
            for (auto &[node, r] : routes) fit(*r);
            continue;
        }
        if (a.phones != onPhones) continue;
        if (!a.node && a.phones) tell("SPATIAL_PHONES " + (a.engine ? std::string("ok") : a.why));
        std::string use = (a.use.empty() ? "-" : a.use) + (a.note.empty() ? "" : " " + a.note);
        if (use != inUse) tell("SPATIAL_ENGINE " + (inUse = use));
        const auto it = routes.find(a.node);
        if (it == routes.end() || it->second->rate != a.rate || !a.engine) continue;
        delete it->second->offered.exchange(a.engine.release(), std::memory_order_acq_rel);
    }
}

void Spatial::place(uint32_t node, const spatial::Place &p) {
    for (float v : {p.left, p.right, p.top, p.bottom, p.away})
        if (!std::isfinite(v)) return;
    if (ending) return;
    if (auto it = routes.find(node); it != routes.end()) {
        Route &r = *it->second;
        r.at(p);
        if (r.leaving && r.ticks < 1000 && !r.sent) r.leaving = false, r.ticks = 0, sendThere(r);  // wanted back
        else if (r.leaving && r.ticks < 1000) r.leaving = false, r.ticks = 0;
        return;
    }
    if (!streams.count(node)) return say(node, "gone");
    if (sentTo.count(node)) return say(node, "taken");
    if (routes.size() >= kMost) return say(node, "failed");  // (no WirePlumber: sent there once there is)
    auto r = std::make_unique<Route>();
    r->all = this, r->node = node, r->onPhones = onPhones, r->at(p);
    // A name never used before: an old one's could still be some stream's target.
    r->name = "stillwater-spatial." + std::to_string(getpid()) + "." + std::to_string(++made);
    const std::string group = r->name + ".group";
    pw_properties *in = pw_properties_new(PW_KEY_MEDIA_CLASS, "Audio/Sink", PW_KEY_NODE_NAME, r->name.c_str(), PW_KEY_NODE_DESCRIPTION, "Follows its window", PW_KEY_NODE_VIRTUAL, "true",
                                          PW_KEY_NODE_GROUP, group.c_str(), PW_KEY_NODE_LINK_GROUP, group.c_str(), "priority.session", "0", "state.restore-props", "false",
                                          "stillwater.spatial", "true", nullptr);
    pw_properties *out = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_NODE_NAME, (r->name + ".out").c_str(), PW_KEY_NODE_DESCRIPTION, "Follows its window",
                                           PW_KEY_NODE_GROUP, group.c_str(), PW_KEY_NODE_LINK_GROUP, group.c_str(), PW_KEY_NODE_PASSIVE, "true", "state.restore-props", "false", "state.restore-target", "false",
                                           "stillwater.spatial", "true", nullptr);
    r->in = pw_stream_new(core, "stillwater-spatial in", in);
    r->out = pw_stream_new(core, "stillwater-spatial", out);
    uint8_t room[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32P, info.channels = 2, info.position[0] = SPA_AUDIO_CHANNEL_FL, info.position[1] = SPA_AUDIO_CHANNEL_FR;
    const spa_pod *format = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    if (!r->in || !r->out) {
        if (r->in) pw_stream_destroy(r->in);
        if (r->out) pw_stream_destroy(r->out);
        return say(node, "failed");
    }
    pw_stream_add_listener(r->in, &r->inHook, &kIn, r.get());
    pw_stream_add_listener(r->out, &r->outHook, &kOut, r.get());
    const int flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
    Route &kept = *(routes[node] = std::move(r));
    if (pw_stream_connect(kept.in, PW_DIRECTION_INPUT, PW_ID_ANY, pw_stream_flags(flags | PW_STREAM_FLAG_ASYNC), &format, 1) < 0 ||
        pw_stream_connect(kept.out, PW_DIRECTION_OUTPUT, PW_ID_ANY, pw_stream_flags(flags | PW_STREAM_FLAG_TRIGGER), &format, 1) < 0)
        drop(node, "failed");
}

// First back to how the app made it, then off our sink, and only then the sink goes.
void Spatial::release(uint32_t node) {
    auto it = routes.find(node);
    if (it == routes.end() || it->second->leaving) return;
    Route &r = *it->second;
    r.at({.plain = true}), r.leaving = true, r.ticks = 0;
    ticking(true);
}

void Spatial::tick() {
    std::vector<std::pair<uint32_t, const char *>> gone;
    bool more = false;
    for (auto &[node, r] : routes) {
        if (!r->leaving) continue;
        more = true;
        ++r->ticks;
        if (r->ticks > 1000) gone.push_back({node, "failed"});
        else if (r->ticks == (ending ? 1 : 15) && r->sent) r->sent = false, pw_metadata_set_property(metadata, node, kTarget, nullptr, nullptr);  // 0.3 s
        else if (r->ticks > (ending ? 10 : 35)) gone.push_back({node, "free"});
    }
    for (auto &[node, why] : gone) drop(node, why);
    if (ending && routes.empty()) pw_main_loop_quit(loop);
    else if (!more) ticking(false);
}

void Spatial::drop(uint32_t node, const char *why) {
    auto it = routes.find(node);
    if (it == routes.end()) return;
    auto r = std::move(it->second);
    routes.erase(it);
    if (r->sent && metadata && streams.count(node)) pw_metadata_set_property(metadata, node, kTarget, nullptr, nullptr);
    spa_hook_remove(&r->inHook), spa_hook_remove(&r->outHook);
    pw_stream_destroy(r->in), pw_stream_destroy(r->out);
    say(node, why);
}

void Spatial::end() {
    if (ending) return;
    ending = true;
    for (auto &[node, r] : routes) release(node);
    ticking(true);  // ends at once if there is nothing
}

// ---------- what PipeWire tells ----------

int onMetadata(void *d, uint32_t subject, const char *key, const char *, const char *value) {
    Spatial &s = *static_cast<Spatial *>(d);
    if (key && std::strcmp(key, kTarget) && std::strcmp(key, "target.node")) return 0;
    const auto it = s.routes.find(subject);
    // One of our names that isn't in use is what a program of ours that was killed left behind.
    const bool ours = value && !std::strncmp(value, "stillwater-spatial.", 19);
    if (value && std::strcmp(value, "-1") && !ours) {
        s.sentTo[subject] = value;
        // Sent elsewhere by someone: theirs. (Not from in here, as the streams go with it.)
        if (it != s.routes.end()) {
            it->second->sent = false, it->second->leaving = true;
            it->second->ticks = std::max(it->second->ticks, 16);
            s.ticking(true);
            s.say(subject, "taken");
        }
    } else if (!value || !std::strcmp(value, "-1")) {
        s.sentTo.erase(subject);
    }
    return 0;
}
const pw_metadata_events kMetadata = {PW_VERSION_METADATA_EVENTS, onMetadata};

void onGlobal(void *d, uint32_t id, uint32_t, const char *type, uint32_t, const spa_dict *props) {
    Spatial &s = *static_cast<Spatial *>(d);
    auto prop = [&](const char *k) { const char *v = props ? spa_dict_lookup(props, k) : nullptr; return v ? v : ""; };
    if (!std::strcmp(type, PW_TYPE_INTERFACE_Node)) {
        if (!std::strcmp(prop(PW_KEY_MEDIA_CLASS), "Stream/Output/Audio") && std::strncmp(prop(PW_KEY_NODE_NAME), "stillwater-spatial.", 19)) s.streams.insert(id);
    } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Metadata) && !std::strcmp(prop("metadata.name"), "default") && !s.metadata) {
        s.metadata = static_cast<pw_metadata *>(pw_registry_bind(s.registry, id, type, PW_VERSION_METADATA, 0));
        if (!s.metadata) return;
        s.metadataId = id;
        pw_metadata_add_listener(s.metadata, &s.metadataHook, &kMetadata, &s);
        for (auto &[node, r] : s.routes)
            if (r->ready && !r->leaving) s.sendThere(*r);
    }
}
void onGlobalGone(void *d, uint32_t id) {
    Spatial &s = *static_cast<Spatial *>(d);
    if (id == s.metadataId) return s.metadataGone();
    s.sentTo.erase(id);
    if (s.streams.erase(id)) s.drop(id, "gone");
}
const pw_registry_events kRegistry = {PW_VERSION_REGISTRY_EVENTS, onGlobal, onGlobalGone};

void onCoreError(void *d, uint32_t id, int, int res, const char *message) {
    if (id != PW_ID_CORE || res != -EPIPE) return;
    std::fprintf(stderr, "spatial: PipeWire went: %s\n", message);
    pw_main_loop_quit(static_cast<Spatial *>(d)->loop);
}
const pw_core_events kCore = [] {
    pw_core_events e{};
    e.version = PW_VERSION_CORE_EVENTS, e.error = onCoreError;
    return e;
}();

// ---------- what the interface tells ----------

void Spatial::line(const std::string &l) {
    unsigned node = 0;
    int slot = -1, fades = 0;
    spatial::Place p;
    float on[6];
    char word[200];
    if (std::sscanf(l.c_str(), "EVENT:SPATIAL %u %f %f %f %f %f", &node, &p.left, &p.right, &p.top, &p.bottom, &p.away) == 6) place(node, p);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_PLAIN %u %f", &node, &p.away) == 2) p.plain = true, place(node, p);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_MINIMIZED %u", &node) == 1) p.minimized = true, place(node, p);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_MODE %15s", word) == 1) mode(!std::strcmp(word, "headphones"));
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_ENGINE %199s", word) == 1) engines->choose(word);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_FREE %u", &node) == 1) release(node);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_LIVE %u %d %d", &node, &slot, &fades) == 3) {
        if (auto it = routes.find(node); it != routes.end()) it->second->fades = fades != 0, it->second->slot = slot >= 0 && slot < int(MS_PLACES) ? slot : -1;
    } else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_SCREEN %f %f %f %f %f %f", on, on + 1, on + 2, on + 3, on + 4, on + 5) == 6) {
        for (int i = 0; i < 6; ++i) screen[i] = on[i];
    } else if (l == "EVENT:PLACES") {
        struct stat st{};
        void *p = gotFd >= 0 && !page && fstat(gotFd, &st) == 0 && st.st_size >= off_t(sizeof(ms_place) * MS_PLACES) ? mmap(nullptr, sizeof(ms_place) * MS_PLACES, PROT_READ, MAP_SHARED, gotFd, 0) : MAP_FAILED;
        if (p != MAP_FAILED) page.store(static_cast<const ms_place *>(p), std::memory_order_release);
        if (gotFd >= 0) close(gotFd);
        gotFd = -1;
    } else if (l == "EVENT:SPATIAL_END") end();
}

// What there is to read, and the descriptor that came along (the page).
ssize_t receive(int fd, char *to, size_t most, int &got) {
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))];
    iovec v{to, most};
    msghdr m{};
    m.msg_iov = &v, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
    const ssize_t n = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
    for (cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : nullptr; h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS || h->cmsg_len != CMSG_LEN(sizeof(int))) continue;
        if (got >= 0) close(got);
        std::memcpy(&got, CMSG_DATA(h), sizeof got);
    }
    return n;
}

void onSocket(void *d, int fd, uint32_t mask) {
    Spatial &s = *static_cast<Spatial *>(d);
    char part[8192];
    const ssize_t n = !(mask & (SPA_IO_IN | SPA_IO_HUP)) ? 0 : s.viaStdin ? read(fd, part, sizeof part) : receive(fd, part, sizeof part, s.gotFd);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        pw_loop_update_io(pw_main_loop_get_loop(s.loop), s.socket, 0);
        return s.end();
    }
    s.held.append(part, size_t(n));
    size_t from = 0;
    for (size_t at; (at = s.held.find('\n', from)) != std::string::npos; from = at + 1) s.line(s.held.substr(from, at - from));
    s.held.erase(0, from);
    if (s.held.size() > 1 << 20) s.held.clear();  // no line of ours
}

int connectInterface() {
    const char *dir = std::getenv("XDG_RUNTIME_DIR");
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const std::string path = std::string(dir ? dir : "") + "/myshell-wm.sock";
    if (!dir || path.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const std::string hello = "HELLO spatial " + std::to_string(getpid()) + "\n";
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 && send(fd, hello.data(), hello.size(), MSG_NOSIGNAL) == ssize_t(hello.size())) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

}  // namespace

int main(int argc, char **argv) {
    prctl(PR_SET_NAME, "stw-spatial");
    if (argc == 3 && !std::strcmp(argv[1], "--check")) return spatial::check(argv[2]);
    if (argc > 2 && !std::strcmp(argv[1], "--render")) return spatial::render(argc - 2, argv + 2);
    Spatial s;
    s.viaStdin = argc > 1 && !std::strcmp(argv[1], "--stdin");
    // Before there is another thread: PipeWire's would be ended by them.
    sigset_t ends;
    sigemptyset(&ends), sigaddset(&ends, SIGTERM), sigaddset(&ends, SIGINT);
    pthread_sigmask(SIG_BLOCK, &ends, nullptr);
    pw_init(&argc, &argv);
    s.loop = pw_main_loop_new(nullptr);
    pw_loop *loop = pw_main_loop_get_loop(s.loop);
    s.context = pw_context_new(loop, nullptr, 0);
    s.core = s.context ? pw_context_connect(s.context, nullptr, 0) : nullptr;
    if (!s.core) return std::fprintf(stderr, "spatial: no PipeWire: %s\n", std::strerror(errno)), 1;
    pw_core_add_listener(s.core, &s.coreHook, &kCore, &s);
    s.registry = pw_core_get_registry(s.core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(s.registry, &s.registryHook, &kRegistry, &s);
    // What there is, and where it was sent, before the first line is read.
    for (int round = 0; round < 2; ++round) {
        struct Wait {
            pw_main_loop *loop;
            int seq;
        } wait{s.loop, 0};
        spa_hook hook{};
        pw_core_events e{};
        e.version = PW_VERSION_CORE_EVENTS;
        e.done = [](void *d, uint32_t id, int seq) {
            auto *w = static_cast<Wait *>(d);
            if (id == PW_ID_CORE && seq == w->seq) pw_main_loop_quit(w->loop);
        };
        pw_core_add_listener(s.core, &hook, &e, &wait);
        wait.seq = pw_core_sync(s.core, PW_ID_CORE, 0);
        pw_main_loop_run(s.loop);
        spa_hook_remove(&hook);
    }
    s.bell = pw_loop_add_event(loop, [](void *d, uint64_t) { static_cast<Spatial *>(d)->rung(); }, &s);
    s.engines = std::make_unique<spatial::Engines>([&s, loop] { pw_loop_signal_event(loop, s.bell); });
    s.fd = s.viaStdin ? 0 : connectInterface();
    if (s.fd < 0) return std::fprintf(stderr, "spatial: no interface to follow\n"), s.engines.reset(), 1;
    s.timer = pw_loop_add_timer(loop, [](void *d, uint64_t) { static_cast<Spatial *>(d)->tick(); }, &s);
    s.socket = pw_loop_add_io(loop, s.fd, SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR, false, onSocket, &s);
    for (int sig : {SIGTERM, SIGINT}) pw_loop_add_signal(loop, sig, [](void *d, int) { static_cast<Spatial *>(d)->end(); }, &s);
    pw_main_loop_run(s.loop);
    while (!s.routes.empty()) s.drop(s.routes.begin()->first, "free");
    s.engines.reset();
    s.metadataGone();
    pw_proxy_destroy(reinterpret_cast<pw_proxy *>(s.registry));
    pw_core_disconnect(s.core);
    pw_context_destroy(s.context);
    pw_main_loop_destroy(s.loop);
    pw_deinit();
    return 0;
}
