// Audio through PulseAudio's API (pipewire-pulse on this system): the
// default output and input (volume, mute, name, what kind of device), the
// device lists, and what each app plays (AudioStatus.qml, AudioPanel.qml).
// Its own thread: a pa_mainloop, woken for commands and stop by
// pa_mainloop_wakeup() (safe from other threads). Subscribed to sinks,
// sources, streams and the server; each burst of events is one re-read
// (five async introspection calls), published when all have answered.
#include "services/backends.hpp"
#include "services/launcher.hpp"

#include <pulse/pulseaudio.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <map>

namespace stillwater::svc {

namespace {

struct AudioState {
    UiService *svc = nullptr;
    pa_mainloop *ml = nullptr;
    pa_context *ctx = nullptr;
    bool ready = false, dirty = true;
    int pending = 0;
    uint64_t retryAt = 0;  // reconnect then (the server went away)
    // the re-read in progress
    std::string defSink, defSource;
    std::vector<AudioDevice> sinks, sources;
    std::vector<AudioStream> streams;
    std::map<std::string, uint8_t> sinkChannels, sourceChannels;
    std::map<uint32_t, uint8_t> streamChannels;
    std::map<uint32_t, uint32_t> clientPids;            // by the client's index
    std::vector<uint32_t> streamClients;                // of `streams`, in their order
    // the last complete one's channel counts (commands set every channel)
    std::map<std::string, uint8_t> sinkCh, sourceCh;
    std::map<uint32_t, uint8_t> streamCh;
};

int percent(const pa_cvolume &v) { return int(std::lround(double(pa_cvolume_avg(&v)) * 100.0 / PA_VOLUME_NORM)); }

std::string str(const char *s) { return s ? s : ""; }

std::string lowerStr(const char *s) {
    if (!s) return {};
    std::string out(s);
    for (char &c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool hasAny(const std::string &s, std::initializer_list<const char *> needles) {
    for (const char *n : needles)
        if (s.find(n) != std::string::npos) return true;
    return false;
}

// SMBIOS chassis types for portable/laptop form factors; falls back to battery presence.
bool detectLaptopChassis() {
    std::ifstream in("/sys/class/dmi/id/chassis_type");
    int t = 0;
    if (in >> t && t > 0) {
        return t == 8 || t == 9 || t == 10 || t == 11 || t == 14 || t == 30 || t == 31 || t == 32;
    }
    if (DIR *dp = ::opendir("/sys/class/power_supply")) {
        while (dirent *e = ::readdir(dp)) {
            if (std::strncmp(e->d_name, "BAT", 3) == 0) {
                ::closedir(dp);
                return true;
            }
        }
        ::closedir(dp);
    }
    return false;
}

bool isLaptopChassis() {
    static const bool laptop = detectLaptopChassis();
    return laptop;
}

void classifySink(const pa_proplist *pl, const char *portName, int portType, const std::string &desc,
                  std::string &kind, bool &bluetooth) {
    const std::string bus = lowerStr(pl ? pa_proplist_gets(pl, "device.bus") : nullptr);
    const std::string form = lowerStr(pl ? pa_proplist_gets(pl, "device.form_factor") : nullptr);
    const std::string icon = lowerStr(pl ? pa_proplist_gets(pl, "device.icon_name") : nullptr);
    const std::string bzIcon = lowerStr(pl ? pa_proplist_gets(pl, "api.bluez5.icon") : nullptr);
    const std::string port = lowerStr(portName);
    const std::string d = lowerStr(desc.c_str());

    bluetooth = (bus == "bluetooth") || (pl && pa_proplist_gets(pl, "api.bluez5.address") != nullptr) ||
                icon.find("bluetooth") != std::string::npos;

    auto classifyForm = [&]() -> std::string {
        if (hasAny(form, {"headset", "headphone", "hands-free", "earpiece"})) return "headphones";
        if (form == "tv") return "hdmi";
        if (hasAny(form, {"speaker", "hifi"})) return "speaker";
        if (hasAny(icon, {"headset", "headphone", "earbud"}) || hasAny(bzIcon, {"headset", "headphone", "earbud"}))
            return "headphones";
        if (hasAny(icon, {"speaker", "hifi"}) || hasAny(bzIcon, {"speaker", "hifi"})) return "speaker";
#if PA_CHECK_VERSION(14, 0, 0)
        if (portType == PA_DEVICE_PORT_TYPE_HEADPHONES || portType == PA_DEVICE_PORT_TYPE_HEADSET ||
            portType == PA_DEVICE_PORT_TYPE_HANDSFREE)
            return "headphones";
        if (portType == PA_DEVICE_PORT_TYPE_HDMI) return "hdmi";
        if (portType == PA_DEVICE_PORT_TYPE_SPEAKER) return "speaker";
#endif
        if (hasAny(port, {"headphone", "headset", "handsfree"})) return "headphones";
        if (hasAny(port, {"hdmi", "displayport"})) return "hdmi";
        if (bluetooth) {
            if (hasAny(d, {"headphone", "headset", "earbud", "airpod", "buds", "wh-", "wf-"})) return "headphones";
            if (hasAny(d, {"speaker", "soundbar", "boom", "jbl", "sonos"})) return "speaker";
            return "headphones";  // fallback for unlabeled BT audio
        }
        return "speaker";
    };

    kind = classifyForm();
    if (kind == "speaker" && !bluetooth && isLaptopChassis() && bus != "usb" &&
        (form == "internal" || bus == "pci" || bus == "platform" || bus.empty() || port.find("speaker") != std::string::npos)) {
        kind = "laptop";
    }
}

// stillwater-spatial's own (tools/spatial): the app's stream is the one to show.
bool followsWindow(const pa_proplist *pl) { return pa_proplist_contains(pl, "stillwater.spatial") == 1; }

void finish(AudioState &a) {
    if (--a.pending > 0) return;
    for (size_t i = 0; i < a.streams.size(); ++i) {
        AudioStream &s = a.streams[i];
        if (!s.pid)
            if (const auto c = a.clientPids.find(a.streamClients[i]); c != a.clientPids.end()) s.pid = c->second;
        s.scope = launcher::appScopeOf(s.pid);
    }
    Audio out;
    out.present = true;
    for (AudioDevice &d : a.sinks) {
        d.isDefault = d.name == a.defSink;
        if (d.isDefault)
            out.outVolume = d.volume, out.outMuted = d.muted, out.outName = d.description, out.outKind = d.kind,
            out.outBluetooth = d.bluetooth;
    }
    for (AudioDevice &d : a.sources) {
        d.isDefault = d.name == a.defSource;
        if (d.isDefault) out.hasInput = true, out.inVolume = d.volume, out.inMuted = d.muted, out.inName = d.description;
    }
    out.sinks = a.sinks;
    out.sources = a.sources;
    out.streams = a.streams;
    a.sinkCh = a.sinkChannels, a.sourceCh = a.sourceChannels, a.streamCh = a.streamChannels;
    a.svc->publish(&Status::audio, out);
}

void onServer(pa_context *, const pa_server_info *i, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    if (i) a.defSink = str(i->default_sink_name), a.defSource = str(i->default_source_name);
    finish(a);
}

void onSink(pa_context *, const pa_sink_info *i, int eol, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    if (eol) return finish(a);
    if (!i || followsWindow(i->proplist)) return;
    AudioDevice d;
    d.name = str(i->name);
    d.description = str(i->description);
    d.volume = percent(i->volume);
    d.muted = i->mute;
    int type = 0;
#if PA_CHECK_VERSION(14, 0, 0)
    if (i->active_port) type = int(i->active_port->type);
#endif
    classifySink(i->proplist, i->active_port ? i->active_port->name : nullptr, type, d.description, d.kind, d.bluetooth);
    a.sinkChannels[d.name] = i->volume.channels;
    a.sinks.push_back(d);
}

void onSource(pa_context *, const pa_source_info *i, int eol, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    if (eol) return finish(a);
    if (!i || i->monitor_of_sink != PA_INVALID_INDEX) return;  // a sink's monitor isn't a microphone
    AudioDevice d;
    d.name = str(i->name);
    d.description = str(i->description);
    d.volume = percent(i->volume);
    d.muted = i->mute;
    d.kind = "mic";
    a.sourceChannels[d.name] = i->volume.channels;
    a.sources.push_back(d);
}

// Whose a stream is when it doesn't say: mpv's own PipeWire output (Files, Music, the video player) names no process, but its connection has one.
void onClient(pa_context *, const pa_client_info *i, int eol, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    if (eol) return finish(a);
    if (!i) return;
    auto number = [&](const char *key) { return uint32_t(std::atoi(str(pa_proplist_gets(i->proplist, key)).c_str())); };
    // The kernel's word for who connected; over the PulseAudio API that is pipewire-pulse itself, so there the app's claim.
    uint32_t pid = str(pa_proplist_gets(i->proplist, "client.api")) == "pipewire-pulse" ? 0 : number("pipewire.sec.pid");
    if (!pid) pid = number(PA_PROP_APPLICATION_PROCESS_ID);
    if (pid) a.clientPids[i->index] = pid;
}

void onStream(pa_context *, const pa_sink_input_info *i, int eol, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    if (eol) return finish(a);
    if (!i || followsWindow(i->proplist)) return;
    AudioStream s;
    s.index = i->index;
    s.app = str(pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_NAME));
    s.title = str(pa_proplist_gets(i->proplist, PA_PROP_MEDIA_NAME));
    s.icon = str(pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_ICON_NAME));
    // The app's own claim, else its connection's (finish(), as is its scope).
    s.pid = uint32_t(std::atoi(str(pa_proplist_gets(i->proplist, PA_PROP_APPLICATION_PROCESS_ID)).c_str()));
    s.node = uint32_t(std::strtoul(str(pa_proplist_gets(i->proplist, "object.id")).c_str(), nullptr, 10));
    s.channels = i->volume.channels;
    s.volume = percent(i->volume);
    s.muted = i->mute;
    s.corked = i->corked;
    if (s.app.empty()) s.app = str(i->name);
    a.streamChannels[s.index] = i->volume.channels;
    a.streams.push_back(s);
    a.streamClients.push_back(i->client);
}

void reread(AudioState &a) {
    a.dirty = false;
    a.sinks.clear(), a.sources.clear(), a.streams.clear();
    a.sinkChannels.clear(), a.sourceChannels.clear(), a.streamChannels.clear();
    a.clientPids.clear(), a.streamClients.clear();
    a.pending = 5;
    for (pa_operation *op : {pa_context_get_server_info(a.ctx, onServer, &a), pa_context_get_sink_info_list(a.ctx, onSink, &a),
                             pa_context_get_source_info_list(a.ctx, onSource, &a), pa_context_get_sink_input_info_list(a.ctx, onStream, &a),
                             pa_context_get_client_info_list(a.ctx, onClient, &a)}) {
        if (op) pa_operation_unref(op);
        else --a.pending;  // the context broke: its state callback follows
    }
}

void onEvent(pa_context *, pa_subscription_event_type_t, uint32_t, void *ud) { static_cast<AudioState *>(ud)->dirty = true; }

void onState(pa_context *c, void *ud) {
    auto &a = *static_cast<AudioState *>(ud);
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY: {
        a.ready = true;
        a.dirty = true;
        pa_context_set_subscribe_callback(c, onEvent, &a);
        const auto mask = pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE |
                                                 PA_SUBSCRIPTION_MASK_SINK_INPUT | PA_SUBSCRIPTION_MASK_SERVER);
        if (pa_operation *op = pa_context_subscribe(c, mask, nullptr, nullptr)) pa_operation_unref(op);
        break;
    }
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        a.ready = false;
        a.pending = 0;
        a.retryAt = monoMs() + 2000;
        a.svc->publish(&Status::audio, Audio{});
        break;
    default:
        break;
    }
}

void connect(AudioState &a) {
    a.ctx = pa_context_new(pa_mainloop_get_api(a.ml), "myshell-core");
    if (!a.ctx) return;
    pa_context_set_state_callback(a.ctx, onState, &a);
    // NOFAIL: no server yet is no failure; it connects when one comes.
    if (pa_context_connect(a.ctx, nullptr, PA_CONTEXT_NOFAIL, nullptr) < 0) a.retryAt = monoMs() + 2000;
}

void disconnect(AudioState &a) {
    if (!a.ctx) return;
    pa_context_set_state_callback(a.ctx, nullptr, nullptr);
    pa_context_set_subscribe_callback(a.ctx, nullptr, nullptr);
    pa_context_disconnect(a.ctx);
    pa_context_unref(a.ctx);
    a.ctx = nullptr;
    a.ready = false;
}

pa_cvolume level(double pct, uint8_t channels) {
    pa_cvolume v;
    pa_cvolume_set(&v, channels ? channels : 2, pa_volume_t(std::clamp(pct, 0.0, 150.0) * PA_VOLUME_NORM / 100.0));
    return v;
}

void command(AudioState &a, const Command &c) {
    if (!a.ready) return;
    pa_operation *op = nullptr;
    const uint32_t index = uint32_t(std::strtoul(c.target.c_str(), nullptr, 10));
    switch (c.kind) {
    case Command::OutVolume: {
        const pa_cvolume v = level(c.value, a.sinkCh[a.defSink]);
        op = pa_context_set_sink_volume_by_name(a.ctx, a.defSink.c_str(), &v, nullptr, nullptr);
        break;
    }
    case Command::OutMute: op = pa_context_set_sink_mute_by_name(a.ctx, a.defSink.c_str(), c.on, nullptr, nullptr); break;
    case Command::InVolume: {
        const pa_cvolume v = level(c.value, a.sourceCh[a.defSource]);
        op = pa_context_set_source_volume_by_name(a.ctx, a.defSource.c_str(), &v, nullptr, nullptr);
        break;
    }
    case Command::InMute: op = pa_context_set_source_mute_by_name(a.ctx, a.defSource.c_str(), c.on, nullptr, nullptr); break;
    case Command::StreamVolume: {
        const pa_cvolume v = level(c.value, a.streamCh[index]);
        op = pa_context_set_sink_input_volume(a.ctx, index, &v, nullptr, nullptr);
        break;
    }
    case Command::StreamMute: op = pa_context_set_sink_input_mute(a.ctx, index, c.on, nullptr, nullptr); break;
    case Command::DefaultSink: op = pa_context_set_default_sink(a.ctx, c.target.c_str(), nullptr, nullptr); break;
    case Command::DefaultSource: op = pa_context_set_default_source(a.ctx, c.target.c_str(), nullptr, nullptr); break;
    default: break;
    }
    if (op) pa_operation_unref(op);
}

}  // namespace

void *audioLoopNew() { return pa_mainloop_new(); }
void audioLoopWake(void *ml) {
    if (ml) pa_mainloop_wakeup(static_cast<pa_mainloop *>(ml));
}
void audioLoopFree(void *ml) {
    if (ml) pa_mainloop_free(static_cast<pa_mainloop *>(ml));
}

void runAudio(UiService &svc, void *ml) {
    AudioState a;
    a.svc = &svc;
    a.ml = static_cast<pa_mainloop *>(ml);
    connect(a);
    while (!svc.quitting()) {
        int timeout = -1;  // µs
        if (a.retryAt) timeout = int(std::max<int64_t>(0, int64_t(a.retryAt) - int64_t(monoMs()))) * 1000;
        if (pa_mainloop_prepare(a.ml, timeout) < 0 || pa_mainloop_poll(a.ml) < 0 || pa_mainloop_dispatch(a.ml) < 0) break;
        for (const Command &c : svc.takeCommands(true)) command(a, c);
        if (a.retryAt && monoMs() >= a.retryAt) {
            a.retryAt = 0;
            disconnect(a);
            connect(a);
        }
        if (a.ready && a.dirty && a.pending == 0) reread(a);
    }
    disconnect(a);
}

}  // namespace stillwater::svc
