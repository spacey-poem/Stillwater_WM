// stillwater-spatial: what a window plays, heard from its side of the screen (docs/spatial-audio-plan.md).
//
// The interface says which stream is whose and where that window is; this program does the sound, so that a reload, a
// hang or a crash over there is never heard. For each stream it is told of it makes a sink of its own, has PipeWire send
// the stream there, and plays what comes in to whatever output is in use.
//
//     app's stream -> [our sink -> two gains a side (pan.hpp), or the ears' filters (phones.hpp) -> our stream] -> the output
//
// The stream is sent by our sink's *name*. WirePlumber remembers a stream's target only by its serial, so nothing is
// remembered of us: if this program dies, the sink goes, and the stream is on the usual output again.
// A stream someone has sent somewhere (a mixer's "play on") is left alone, also when they do it later.
//
// It hears from the interface on myshell-wm.sock (HELLO spatial), a line each; --stdin: there instead, for tests.
//     EVENT:SPATIAL <node> <left> <right> <dB quieter>     from here on (see pan.hpp); again: moved
//     EVENT:SPATIAL_PLAIN <node> <dB quieter>              as the app made it, but still through here: no gap
//     EVENT:SPATIAL_MODE speakers | headphones <room 0..100>  what they are heard on, for all; speakers until told
//     EVENT:SPATIAL_FREE <node>                            its own again
//     EVENT:SPATIAL_END                                    all of them, and that was it
// and says
//     SPATIAL_STATE <node> placed | free | taken | gone | failed
//     SPATIAL_PHONES ok | <why not>                        the answer to headphones; "why not": sounds stay as they are on them
// The socket closed: everything is let go, and it ends.
#include "pan.hpp"
#include "spatial/phones.hpp"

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
#include <set>
#include <string>
#include <sys/prctl.h>
#include <sys/socket.h>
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
    std::atomic<float> left{-1}, right{1}, quieter{0}, room{0.6f};
    std::atomic<bool> plain{false}, onPhones{false};
    std::atomic<const spatial::Tables *> tables{nullptr};  // for the rate it runs at; they stay as long as the program
    // The sound's: where it is on the way there.
    float nowLeft = -1, nowRight = 1, nowQuieter = 0;
    spatial::Gains gains;
    spatial::Phones phones;
    float mix = 0;  // 0: two gains, 1: the ears
    int warm = 0;   // samples until the ears' way has something to say
    int rate = 0;   // the main thread's
};

struct Spatial {
    pw_main_loop *loop = nullptr;
    pw_context *context = nullptr;
    pw_core *core = nullptr;
    pw_registry *registry = nullptr;
    pw_metadata *metadata = nullptr;
    spa_hook coreHook{}, registryHook{}, metadataHook{};
    spa_source *timer = nullptr, *socket = nullptr;
    int fd = 0;
    bool viaStdin = false, ending = false;
    std::string held;  // of a line not whole yet
    unsigned made = 0;
    std::map<uint32_t, std::unique_ptr<Route>> routes;
    bool onPhones = false;
    float room = 0.6f;
    std::map<int, std::unique_ptr<spatial::Tables>> tables;  // by rate; none: it can't be done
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
    void mode(bool phones, float room);
    void fit(Route &r);
    const spatial::Tables *tablesFor(int rate, std::string &error);
    void place(uint32_t node, float left, float right, float quieter, bool plain);
    void release(uint32_t node);
    void sendThere(Route &r);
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
    const spa_data *si = in->buffer->datas, *so = out->buffer->datas;
    if (in->buffer->n_datas >= 2 && out->buffer->n_datas >= 2 && si[0].data && si[1].data && so[0].data && so[1].data) {
        uint32_t bytes = std::min({si[0].chunk->size, si[1].chunk->size, so[0].maxsize, so[1].maxsize});
        const uint32_t from0 = std::min(si[0].chunk->offset, si[0].maxsize), from1 = std::min(si[1].chunk->offset, si[1].maxsize);
        bytes = std::min({bytes, si[0].maxsize - from0, si[1].maxsize - from1});
        const uint32_t n = bytes / sizeof(float);
        const float *l = reinterpret_cast<const float *>(static_cast<const char *>(si[0].data) + from0);
        const float *rt = reinterpret_cast<const float *>(static_cast<const char *>(si[1].data) + from1);
        float *ol = static_cast<float *>(so[0].data), *orr = static_cast<float *>(so[1].data);
        // It glides (40 ms): the window's steps are frames, or a jump to another tile.
        const float placeL = r.left.load(std::memory_order_relaxed), placeR = r.right.load(std::memory_order_relaxed), toQ = r.quieter.load(std::memory_order_relaxed);
        const spatial::Tables *tables = r.tables.load(std::memory_order_acquire);
        const bool on = r.onPhones.load(std::memory_order_relaxed), plain = on || r.plain.load(std::memory_order_relaxed);  // (headphones are never panned)
        const bool ears = on && tables && !r.plain.load(std::memory_order_relaxed);
        const float toL = plain ? -1 : placeL, toR = plain ? 1 : placeR;
        const float ease = 1 - std::exp(-float(n) / (0.04f * 48000));
        auto go = [ease](float &now, float to) { now += (to - now) * ease; if (std::fabs(to - now) < 1e-4f) now = to; };
        go(r.nowLeft, toL), go(r.nowRight, toR), go(r.nowQuieter, toQ);
        const spatial::Gains a = r.gains, b = spatial::gainsFor(r.nowLeft, r.nowRight, r.nowQuieter);
        r.gains = b;
        const float step = n ? 1.f / float(n) : 0;
        if (ears && r.mix <= 0 && !r.warm) r.phones.reset(), r.warm = spatial::Phones::kLate + spatial::kHop;
        for (uint32_t from = 0; from < n; from += 256) {
            const uint32_t some = std::min(n - from, 256u);
            float el[256], er[256];
            const bool both = tables && (ears || r.mix > 0);
            if (both) r.phones.process(*tables, {placeL, placeR, toQ, r.room.load(std::memory_order_relaxed)}, l + from, rt + from, el, er, int(some));
            else r.mix = 0, r.warm = 0;
            for (uint32_t k = 0; k < some; ++k) {
                const uint32_t i = from + k;
                const float t = float(i + 1) * step, x = l[i], y = rt[i];
                float vl = x * (a.ll + (b.ll - a.ll) * t) + y * (a.rl + (b.rl - a.rl) * t);
                float vr = x * (a.lr + (b.lr - a.lr) * t) + y * (a.rr + (b.rr - a.rr) * t);
                if (both) {  // from one to the other in 40 ms
                    if (r.warm > 0) --r.warm;
                    else r.mix = std::clamp(r.mix + (ears ? 1.f : -1.f) / (0.04f * float(tables->rate)), 0.f, 1.f);
                    vl += (el[k] - vl) * r.mix, vr += (er[k] - vr) * r.mix;
                }
                ol[i] = vl, orr[i] = vr;
            }
        }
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

const spatial::Tables *Spatial::tablesFor(int rate, std::string &error) {
    auto it = tables.find(rate);
    if (it == tables.end()) {
        auto made = [&] {
            const char *own = std::getenv("STILLWATER_EARS");  // other ears: a .sofa file
            return own && *own ? spatial::Tables::make(rate, error, own) : spatial::Tables::make(rate, error);
        }();
        if (!made) return nullptr;  // (asked again the next time: it may have been installed)
        it = tables.emplace(rate, std::move(made)).first;
    }
    return it->second.get();
}

void Spatial::fit(Route &r) {
    std::string error;
    if (onPhones && r.rate) r.tables.store(tablesFor(r.rate, error), std::memory_order_release);
    if (!error.empty()) std::fprintf(stderr, "spatial: %s\n", error.c_str());
    r.room = room, r.onPhones = onPhones;
}

void Spatial::mode(bool phones, float r) {
    const bool turned = phones && !onPhones;
    onPhones = phones, room = r;
    if (turned) {
        std::string error;
        const bool ok = tablesFor(48000, error);
        tell("SPATIAL_PHONES " + (ok ? std::string("ok") : error));
    }
    for (auto &[node, route] : routes) fit(*route);
}

void Spatial::place(uint32_t node, float left, float right, float quieter, bool plain) {
    if (!std::isfinite(left) || !std::isfinite(right) || !std::isfinite(quieter) || ending) return;
    if (auto it = routes.find(node); it != routes.end()) {
        Route &r = *it->second;
        r.left = left, r.right = right, r.quieter = quieter, r.plain = plain;
        if (r.leaving && r.ticks < 1000 && !r.sent) r.leaving = false, r.ticks = 0, sendThere(r);  // wanted back
        else if (r.leaving && r.ticks < 1000) r.leaving = false, r.ticks = 0;
        return;
    }
    if (!streams.count(node)) return say(node, "gone");
    if (sentTo.count(node)) return say(node, "taken");
    if (routes.size() >= kMost || !metadata) return say(node, "failed");
    auto r = std::make_unique<Route>();
    r->all = this, r->node = node, r->left = left, r->right = right, r->quieter = quieter, r->plain = plain, r->room = room, r->onPhones = onPhones;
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
    r.left = -1, r.right = 1, r.quieter = 0, r.plain = true, r.leaving = true, r.ticks = 0;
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
        if (s.metadata) pw_metadata_add_listener(s.metadata, &s.metadataHook, &kMetadata, &s);
    }
}
void onGlobalGone(void *d, uint32_t id) {
    Spatial &s = *static_cast<Spatial *>(d);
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
    float left = 0, right = 0, quieter = 0;
    char on[16];
    if (std::sscanf(l.c_str(), "EVENT:SPATIAL %u %f %f %f", &node, &left, &right, &quieter) == 4) place(node, left, right, quieter, false);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_PLAIN %u %f", &node, &quieter) == 2) place(node, -1, 1, quieter, true);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_MODE %15s %f", on, &left) == 2) mode(!std::strcmp(on, "headphones"), std::isfinite(left) ? std::clamp(left / 100, 0.f, 1.f) : 0.6f);
    else if (std::sscanf(l.c_str(), "EVENT:SPATIAL_FREE %u", &node) == 1) release(node);
    else if (l == "EVENT:SPATIAL_END") end();
}

void onSocket(void *d, int fd, uint32_t mask) {
    Spatial &s = *static_cast<Spatial *>(d);
    char part[8192];
    const ssize_t n = mask & (SPA_IO_IN | SPA_IO_HUP) ? read(fd, part, sizeof part) : 0;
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
    s.fd = s.viaStdin ? 0 : connectInterface();
    if (s.fd < 0) return std::fprintf(stderr, "spatial: no interface to follow\n"), 1;
    s.timer = pw_loop_add_timer(loop, [](void *d, uint64_t) { static_cast<Spatial *>(d)->tick(); }, &s);
    s.socket = pw_loop_add_io(loop, s.fd, SPA_IO_IN | SPA_IO_HUP | SPA_IO_ERR, false, onSocket, &s);
    for (int sig : {SIGTERM, SIGINT}) pw_loop_add_signal(loop, sig, [](void *d, int) { static_cast<Spatial *>(d)->end(); }, &s);
    pw_main_loop_run(s.loop);
    while (!s.routes.empty()) s.drop(s.routes.begin()->first, "free");
    if (s.metadata) spa_hook_remove(&s.metadataHook), pw_proxy_destroy(reinterpret_cast<pw_proxy *>(s.metadata));
    pw_proxy_destroy(reinterpret_cast<pw_proxy *>(s.registry));
    pw_core_disconnect(s.core);
    pw_context_destroy(s.context);
    pw_main_loop_destroy(s.loop);
    pw_deinit();
    return 0;
}
