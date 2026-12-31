#include "services/player_bus.hpp"

#include "services/sdbus.hpp"
#include "video/player_prefs.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <chrono>
#include <cstring>
#include <memory>
#include <poll.h>
#include <set>
#include <sys/eventfd.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kName = "org.myshell.Player";
constexpr const char *kPath = "/org/myshell/Player";
constexpr const char *kMpris = "org.mpris.MediaPlayer2.";
constexpr const char *kOwnMpris = "org.mpris.MediaPlayer2.stillwater_video";  // the stream's own player
constexpr const char *kMprisPath = "/org/mpris/MediaPlayer2";
constexpr const char *kMprisRoot = "org.mpris.MediaPlayer2";
constexpr const char *kMprisPlayer = "org.mpris.MediaPlayer2.Player";
constexpr const char *kTrackPrefix = "/org/stillwater/Video/Track/";

uint64_t steadyMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

double number(const sdbus::Var &v) { return v.type == 'd' ? v.d : double(v.i); }

}  // namespace

// The bus thread's state, the vtable's userdata.
struct PlayerBusImpl {
    PlayerBus *p = nullptr;
    sd_bus *bus = nullptr;
    sd_bus_slot *slot = nullptr, *watch = nullptr, *mprisRoot = nullptr, *mprisPlayer = nullptr;
    bool mprisNamed = false;

    // What a method asked for, queued for the compositor thread; every method answers at once.
    static int push(sd_bus_message *m, void *ud, PlayerRequest r) {
        auto *self = static_cast<PlayerBusImpl *>(ud);
        const char *sender = sd_bus_message_get_sender(m);
        r.sender = sender ? sender : "";
        {
            std::lock_guard lock(self->p->mu_);
            self->p->in_.push_back(std::move(r));
        }
        self->p->poke();
        return sd_bus_reply_method_return(m, "");
    }

    static bool readOptions(sd_bus_message *m, PlayerOptions &o) {
        return sdbus::readDict(m, [&](const char *name, const sdbus::Var &v) {
            const std::string k = name;
            if (k == "videoUrl") o.videoUrl = v.s;
            else if (k == "audioUrl") o.audioUrl = v.s;
            else if (k == "userAgent") o.userAgent = v.s;
            else if (k == "title") o.title = v.s;
            else if (k == "subtitle") o.subtitle = v.s;
            else if (k == "thumb" || k == "art" || k == "thumbnail" || k == "thumbSmall") o.thumb = v.s;
            else if (k == "appId") o.appId = v.s;
            else if (k == "identity") o.identity = v.s;
            else if (k == "qml") o.qml = v.s;
            else if (k == "mprisName") o.mprisName = v.s;
            else if (k == "start") o.start = number(v);
            else if (k == "volume") o.volume = number(v);
            else if (k == "paused") o.paused = v.b();
            else if (k == "fullscreen") o.fullscreen = v.b();
            else if (k == "detached") o.detached = v.b();
            else if (k == "mpvOptions") o.mpvOptions = v.strs;
        });
    }

    static int open(sd_bus_message *m, void *ud, sd_bus_error *) {
        PlayerRequest r;
        r.kind = PlayerRequest::Open;
        if (!readOptions(m, r.opts)) return -EINVAL;
        return push(m, ud, std::move(r));
    }
    static int load(sd_bus_message *m, void *ud, sd_bus_error *) {
        PlayerRequest r;
        r.kind = PlayerRequest::Load;
        if (!readOptions(m, r.opts)) return -EINVAL;
        return push(m, ud, std::move(r));
    }
    static int setPaused(sd_bus_message *m, void *ud, sd_bus_error *) {
        int b = 0;
        if (sd_bus_message_read(m, "b", &b) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetPaused, r.flag = b != 0;
        return push(m, ud, std::move(r));
    }
    static int seek(sd_bus_message *m, void *ud, sd_bus_error *) {
        double s = 0;
        if (sd_bus_message_read(m, "d", &s) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::Seek, r.number = s;
        return push(m, ud, std::move(r));
    }
    static int setVolume(sd_bus_message *m, void *ud, sd_bus_error *) {
        double v = 0;
        if (sd_bus_message_read(m, "d", &v) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetVolume, r.number = v;
        return push(m, ud, std::move(r));
    }
    static int setFullscreen(sd_bus_message *m, void *ud, sd_bus_error *) {
        int b = 0;
        if (sd_bus_message_read(m, "b", &b) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetFullscreen, r.flag = b != 0;
        return push(m, ud, std::move(r));
    }
    static int setNeighbours(sd_bus_message *m, void *ud, sd_bus_error *) {
        const char *a = nullptr, *b = nullptr, *c = nullptr;
        if (sd_bus_message_read(m, "sss", &a, &b, &c) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetNeighbours, r.a = a ? a : "", r.b = b ? b : "", r.c = c ? c : "";
        return push(m, ud, std::move(r));
    }
    static int setInfo(sd_bus_message *m, void *ud, sd_bus_error *) {
        const char *a = nullptr;
        if (sd_bus_message_read(m, "s", &a) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetInfo, r.a = a ? a : "";
        return push(m, ud, std::move(r));
    }
    static int close(sd_bus_message *m, void *ud, sd_bus_error *) {
        PlayerRequest r;
        r.kind = PlayerRequest::Close;
        return push(m, ud, std::move(r));
    }
    static int applySettings(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<PlayerBusImpl *>(ud);
        const video::PlayerConfig cfg = video::readPlayerPrefs();
        std::vector<std::string> later;
        bool queue = false;
        {
            std::lock_guard lock(self->p->mu_);
            if (self->p->streaming_) {
                queue = true;
                for (const video::PlayerOption &o : video::playerOptions()) {
                    const auto itNew = cfg.active.find(o.key);
                    const auto itOld = self->p->activePrefs_.find(o.key);
                    const std::string vNew = itNew != cfg.active.end() ? itNew->second : "";
                    const std::string vOld = itOld != self->p->activePrefs_.end() ? itOld->second : "";
                    if (vNew == vOld) continue;
                    if (!o.live) later.push_back(o.label);
                    else self->p->activePrefs_[o.key] = vNew;
                }
                PlayerRequest r;
                r.kind = PlayerRequest::ApplySettings;
                const char *sender = sd_bus_message_get_sender(m);
                r.sender = sender ? sender : "";
                self->p->in_.push_back(std::move(r));
            }
        }
        if (queue) self->p->poke();
        sd_bus_message *reply = nullptr;
        if (sd_bus_message_new_method_return(m, &reply) < 0) return -ENOMEM;
        if (sd_bus_message_open_container(reply, 'a', "s") < 0) { sd_bus_message_unref(reply); return -ENOMEM; }
        for (const std::string &l : later) sd_bus_message_append_basic(reply, 's', l.c_str());
        sd_bus_message_close_container(reply);
        const int rc = sd_bus_send(sd_bus_message_get_bus(m), reply, nullptr);
        sd_bus_message_unref(reply);
        return rc < 0 ? rc : 1;
    }
    static int setHidden(sd_bus_message *m, void *ud, sd_bus_error *) {
        const char *a = nullptr;
        int b = 0;
        if (sd_bus_message_read(m, "sb", &a, &b) < 0) return -EINVAL;
        PlayerRequest r;
        r.kind = PlayerRequest::SetHidden, r.a = a ? a : "", r.flag = b != 0;
        return push(m, ud, std::move(r));
    }

    // The owner's name left the bus: its stream goes.
    static int nameChanged(sd_bus_message *m, void *ud, sd_bus_error *) {
        auto *self = static_cast<PlayerBusImpl *>(ud);
        const char *name = nullptr, *oldOwner = nullptr, *newOwner = nullptr;
        if (sd_bus_message_read(m, "sss", &name, &oldOwner, &newOwner) < 0 || !name) return 0;
        if (newOwner && *newOwner) return 0;
        {
            std::lock_guard lock(self->p->mu_);
            if (self->p->owner_.empty() || self->p->owner_ != name) return 0;
            PlayerRequest r;
            r.kind = PlayerRequest::OwnerGone, r.sender = name;
            self->p->in_.push_back(std::move(r));
        }
        self->p->poke();
        return 0;
    }

    // ---- MPRIS: the stream as the system's media player ----
    static PlayerBusImpl &I(void *ud) { return *static_cast<PlayerBusImpl *>(ud); }
    template <class F> static auto snap(void *ud, F f) {
        std::lock_guard lock(I(ud).p->mu_);
        return f(I(ud).p->mpris_);
    }
    static std::string trackPath(uint64_t track) { return kTrackPrefix + std::to_string(track); }
    // A control: queued like the owner's own calls, marked as the media controls'.
    static int control(sd_bus_message *m, void *ud, PlayerRequest r) {
        r.mpris = true;
        {
            std::lock_guard lock(I(ud).p->mu_);
            if (!I(ud).p->mpris_.active) return sd_bus_reply_method_return(m, "");
            I(ud).p->in_.push_back(std::move(r));
        }
        I(ud).p->poke();
        return sd_bus_reply_method_return(m, "");
    }
    static PlayerRequest req(PlayerRequest::Kind k, bool flag = false, double n = 0) {
        PlayerRequest r;
        r.kind = k, r.flag = flag, r.number = n;
        return r;
    }
    static int mPlay(sd_bus_message *m, void *ud, sd_bus_error *) { return control(m, ud, req(PlayerRequest::SetPaused, false)); }
    static int mPause(sd_bus_message *m, void *ud, sd_bus_error *) { return control(m, ud, req(PlayerRequest::SetPaused, true)); }
    static int mPlayPause(sd_bus_message *m, void *ud, sd_bus_error *) {
        const bool paused = snap(ud, [](const PlayerMpris &s) { return s.paused || s.stopped; });
        return control(m, ud, req(PlayerRequest::SetPaused, !paused));
    }
    static int mStop(sd_bus_message *m, void *ud, sd_bus_error *) { return control(m, ud, req(PlayerRequest::Close)); }
    static int mNext(sd_bus_message *m, void *ud, sd_bus_error *) { return control(m, ud, req(PlayerRequest::Next)); }
    static int mPrevious(sd_bus_message *m, void *ud, sd_bus_error *) { return control(m, ud, req(PlayerRequest::Previous)); }
    static int mSeek(sd_bus_message *m, void *ud, sd_bus_error *) {
        int64_t off = 0;
        if (const int r = sd_bus_message_read(m, "x", &off); r < 0) return r;
        double to = 0;
        {
            std::lock_guard lock(I(ud).p->mu_);
            to = I(ud).p->mprisPositionNow() + double(off) / 1e6;
        }
        return control(m, ud, req(PlayerRequest::Seek, false, std::max(0.0, to)));
    }
    static int mSetPosition(sd_bus_message *m, void *ud, sd_bus_error *) {
        const char *track = nullptr;
        int64_t pos = 0;
        if (const int r = sd_bus_message_read(m, "ox", &track, &pos); r < 0) return r;
        const std::string cur = snap(ud, [](const PlayerMpris &s) { return trackPath(s.track); });
        if (!track || cur != track || pos < 0) return sd_bus_reply_method_return(m, "");  // a stale track: ignored, as the spec says
        return control(m, ud, req(PlayerRequest::Seek, false, double(pos) / 1e6));
    }
    static int mOpenUri(sd_bus_message *, void *, sd_bus_error *e) {
        return sd_bus_error_set(e, "org.mpris.MediaPlayer2.Error.NotSupported", "opening URIs isn't supported");
    }
    static int mNothing(sd_bus_message *m, void *, sd_bus_error *) { return sd_bus_reply_method_return(m, ""); }

    using Getter = int (*)(sd_bus *, const char *, const char *, const char *, sd_bus_message *, void *, sd_bus_error *);
    static int gTrue(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
        return sd_bus_message_append(r, "b", 1);
    }
    static int gFalse(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
        return sd_bus_message_append(r, "b", 0);
    }
    static int gOne(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
        return sd_bus_message_append(r, "d", 1.0);
    }
    static int gNone(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
        return sd_bus_message_append(r, "as", 0);
    }
    static int gIdentity(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        const std::string id = snap(ud, [](const PlayerMpris &s) { return s.identity.empty() ? std::string("Video") : s.identity; });
        return sd_bus_message_append(r, "s", id.c_str());
    }
    static int gDesktop(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        const std::string d = snap(ud, [](const PlayerMpris &s) { return s.desktop; });
        return sd_bus_message_append(r, "s", d.c_str());
    }
    static int gStatus(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        const char *st = snap(ud, [](const PlayerMpris &s) { return !s.active || s.stopped ? "Stopped" : s.paused ? "Paused" : "Playing"; });
        return sd_bus_message_append(r, "s", st);
    }
    static int gLoop(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
        return sd_bus_message_append(r, "s", "None");
    }
    static int gVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        return sd_bus_message_append(r, "d", snap(ud, [](const PlayerMpris &s) { return std::clamp(s.volume / 100.0, 0.0, 1.0); }));
    }
    static int sVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *v, void *ud, sd_bus_error *) {
        double d = 1;
        if (const int r = sd_bus_message_read(v, "d", &d); r < 0) return r;
        PlayerRequest q = req(PlayerRequest::SetVolume, false, std::clamp(d, 0.0, 1.0) * 100.0);
        q.mpris = true;
        {
            std::lock_guard lock(I(ud).p->mu_);
            if (!I(ud).p->mpris_.active) return 1;
            I(ud).p->in_.push_back(std::move(q));
        }
        I(ud).p->poke();
        return 1;
    }
    static int gPosition(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        double pos = 0;
        {
            std::lock_guard lock(I(ud).p->mu_);
            pos = I(ud).p->mprisPositionNow();
        }
        return sd_bus_message_append(r, "x", int64_t(pos * 1e6));
    }
    static int gMetadata(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        const PlayerMpris s = snap(ud, [](const PlayerMpris &x) { return x; });
        int rc = sd_bus_message_open_container(r, 'a', "{sv}");
        auto entry = [&](const char *key, const char *sig, auto... v) {
            if (rc < 0) return;
            rc = sd_bus_message_open_container(r, 'e', "sv");
            if (rc >= 0) rc = sd_bus_message_append(r, "s", key);
            if (rc >= 0) rc = sd_bus_message_open_container(r, 'v', sig);
            if (rc >= 0) rc = sd_bus_message_append(r, sig, v...);
            if (rc >= 0) rc = sd_bus_message_close_container(r);
            if (rc >= 0) rc = sd_bus_message_close_container(r);
        };
        if (!s.active) {
            entry("mpris:trackid", "o", "/org/mpris/MediaPlayer2/TrackList/NoTrack");
        } else {
            const std::string path = trackPath(s.track);
            entry("mpris:trackid", "o", path.c_str());
            if (s.duration > 0) entry("mpris:length", "x", int64_t(s.duration * 1e6));
            entry("xesam:title", "s", s.title.c_str());
            if (!s.subtitle.empty()) entry("xesam:artist", "as", 1, s.subtitle.c_str());
            if (!s.art.empty()) entry("mpris:artUrl", "s", s.art.c_str());
        }
        return rc < 0 ? rc : sd_bus_message_close_container(r);
    }
    static int gCanNext(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        return sd_bus_message_append(r, "b", snap(ud, [](const PlayerMpris &s) { return int(s.active && s.canNext); }));
    }
    static int gCanPrevious(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        return sd_bus_message_append(r, "b", snap(ud, [](const PlayerMpris &s) { return int(s.active && s.canPrevious); }));
    }
    static int gActive(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        return sd_bus_message_append(r, "b", snap(ud, [](const PlayerMpris &s) { return int(s.active); }));
    }
    static int gCanSeek(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
        return sd_bus_message_append(r, "b", snap(ud, [](const PlayerMpris &s) { return int(s.active && s.duration > 0); }));
    }

    // What setMpris changed: the name taken or let go, PropertiesChanged, Seeked. On the bus thread.
    void mprisFlush() {
        bool activeDirty = false, props = false, root = false, active = false;
        double seeked = -1;
        {
            std::lock_guard lock(p->mu_);
            activeDirty = p->mprisActiveDirty_, props = p->mprisPropsDirty_, root = p->mprisRootDirty_;
            seeked = p->mprisSeeked_;
            active = p->mpris_.active;
            p->mprisActiveDirty_ = p->mprisPropsDirty_ = p->mprisRootDirty_ = false;
            p->mprisSeeked_ = -1;
        }
        if (activeDirty || active != mprisNamed) {
            if (active && !mprisNamed) mprisNamed = sd_bus_request_name(bus, kOwnMpris, 0) >= 0;
            else if (!active && mprisNamed) sd_bus_release_name(bus, kOwnMpris), mprisNamed = false;
        }
        if (!mprisNamed) return;
        if (root) sd_bus_emit_properties_changed(bus, kMprisPath, kMprisRoot, "Identity", "DesktopEntry", nullptr);
        if (props || activeDirty) {
            const char *names[] = {"PlaybackStatus", "Metadata", "Volume", "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek", nullptr};
            sd_bus_emit_properties_changed_strv(bus, kMprisPath, kMprisPlayer, const_cast<char **>(names));
        }
        if (seeked >= 0) sd_bus_emit_signal(bus, kMprisPath, kMprisPlayer, "Seeked", "x", int64_t(seeked * 1e6));
    }

    // pauseOthers: Get PlaybackStatus, and Pause what says "Playing". Asynchronous both ways.
    struct PauseCtx {
        PlayerBusImpl *self;
        std::string name;
    };
    static int gotStatus(sd_bus_message *m, void *ud, sd_bus_error *) {
        std::unique_ptr<PauseCtx> c(static_cast<PauseCtx *>(ud));
        if (sd_bus_message_is_method_error(m, nullptr)) return 0;
        const char *status = nullptr;
        if (sd_bus_message_enter_container(m, 'v', "s") < 0 || sd_bus_message_read_basic(m, 's', &status) < 0 || !status) return 0;
        if (std::strcmp(status, "Playing") != 0) return 0;
        sd_bus_call_method_async(c->self->bus, nullptr, c->name.c_str(), "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
                                 "Pause", nullptr, nullptr, "");
        return 0;
    }
    void pauseOthers(const std::string &mprisName, const std::string &callerBus) {
        char **names = nullptr;
        if (sd_bus_list_names(bus, &names, nullptr) < 0 || !names) return;
        for (char **n = names; *n; ++n) {
            const std::string name = *n;
            if (name.rfind(kMpris, 0) == 0 && name != mprisName && name != kOwnMpris && !(callerBus.size() && ownerOf(name) == callerBus)) {
                auto *c = new PauseCtx{this, name};
                if (sd_bus_call_method_async(bus, nullptr, name.c_str(), "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
                                             "Get", gotStatus, c, "ss", "org.mpris.MediaPlayer2.Player", "PlaybackStatus") < 0)
                    delete c;
            }
            free(*n);
        }
        free(names);
    }
    std::string ownerOf(const std::string &name) {
        sd_bus_creds *creds = nullptr;
        std::string out;
        if (sd_bus_get_name_creds(bus, name.c_str(), SD_BUS_CREDS_UNIQUE_NAME, &creds) >= 0 && creds) {
            const char *u = nullptr;
            if (sd_bus_creds_get_unique_name(creds, &u) >= 0 && u) out = u;
            sd_bus_creds_unref(creds);
        }
        return out;
    }
};

namespace {
const sd_bus_vtable kVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD_WITH_ARGS("Open", SD_BUS_ARGS("a{sv}", options), SD_BUS_NO_RESULT, PlayerBusImpl::open, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Load", SD_BUS_ARGS("a{sv}", options), SD_BUS_NO_RESULT, PlayerBusImpl::load, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetPaused", SD_BUS_ARGS("b", paused), SD_BUS_NO_RESULT, PlayerBusImpl::setPaused, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Seek", SD_BUS_ARGS("d", seconds), SD_BUS_NO_RESULT, PlayerBusImpl::seek, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetVolume", SD_BUS_ARGS("d", volume), SD_BUS_NO_RESULT, PlayerBusImpl::setVolume, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetFullscreen", SD_BUS_ARGS("b", fullscreen), SD_BUS_NO_RESULT, PlayerBusImpl::setFullscreen,
                            SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetNeighbours", SD_BUS_ARGS("s", previous, "s", next, "s", current), SD_BUS_NO_RESULT,
                            PlayerBusImpl::setNeighbours, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetInfo", SD_BUS_ARGS("s", info), SD_BUS_NO_RESULT, PlayerBusImpl::setInfo, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Close", SD_BUS_NO_ARGS, SD_BUS_NO_RESULT, PlayerBusImpl::close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("Quit", SD_BUS_NO_ARGS, SD_BUS_NO_RESULT, PlayerBusImpl::close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("ApplySettings", SD_BUS_NO_ARGS, SD_BUS_RESULT("as", labels), PlayerBusImpl::applySettings,
                            SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD_WITH_ARGS("SetHidden", SD_BUS_ARGS("s", appId, "b", hidden), SD_BUS_NO_RESULT, PlayerBusImpl::setHidden,
                            SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL_WITH_NAMES("PositionChanged", "sd", SD_BUS_PARAM(owner) SD_BUS_PARAM(seconds), 0),
    SD_BUS_SIGNAL_WITH_NAMES("DurationChanged", "sd", SD_BUS_PARAM(owner) SD_BUS_PARAM(seconds), 0),
    SD_BUS_SIGNAL_WITH_NAMES("PausedChanged", "sb", SD_BUS_PARAM(owner) SD_BUS_PARAM(paused), 0),
    SD_BUS_SIGNAL_WITH_NAMES("FullscreenChanged", "sb", SD_BUS_PARAM(owner) SD_BUS_PARAM(fullscreen), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Loaded", "s", SD_BUS_PARAM(owner), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Ended", "s", SD_BUS_PARAM(owner), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Failed", "s", SD_BUS_PARAM(owner), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Closed", "ss", SD_BUS_PARAM(owner) SD_BUS_PARAM(reason), 0),
    SD_BUS_SIGNAL_WITH_NAMES("NextRequested", "s", SD_BUS_PARAM(owner), 0),
    SD_BUS_SIGNAL_WITH_NAMES("PreviousRequested", "s", SD_BUS_PARAM(owner), 0),
    SD_BUS_SIGNAL_WITH_NAMES("Action", "sss", SD_BUS_PARAM(owner) SD_BUS_PARAM(name) SD_BUS_PARAM(argument), 0),
    SD_BUS_VTABLE_END};

using I = PlayerBusImpl;
const sd_bus_vtable kMprisRootTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Raise", "", "", I::mNothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Quit", "", "", I::mNothing, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("CanQuit", "b", I::gFalse, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanRaise", "b", I::gFalse, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("HasTrackList", "b", I::gFalse, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Identity", "s", I::gIdentity, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("DesktopEntry", "s", I::gDesktop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("SupportedUriSchemes", "as", I::gNone, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedMimeTypes", "as", I::gNone, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END};

const sd_bus_vtable kMprisPlayerTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Next", "", "", I::mNext, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous", "", "", I::mPrevious, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause", "", "", I::mPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayPause", "", "", I::mPlayPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop", "", "", I::mStop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Play", "", "", I::mPlay, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek", "x", "", I::mSeek, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", I::mSetPosition, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUri", "s", "", I::mOpenUri, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Seeked", "x", 0),
    SD_BUS_PROPERTY("PlaybackStatus", "s", I::gStatus, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("LoopStatus", "s", I::gLoop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Rate", "d", I::gOne, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Shuffle", "b", I::gFalse, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Metadata", "a{sv}", I::gMetadata, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Volume", "d", I::gVolume, I::sVolume, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Position", "x", I::gPosition, 0, 0),  // not signalled (Seeked is)
    SD_BUS_PROPERTY("MinimumRate", "d", I::gOne, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MaximumRate", "d", I::gOne, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext", "b", I::gCanNext, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanGoPrevious", "b", I::gCanPrevious, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPlay", "b", I::gActive, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPause", "b", I::gActive, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanSeek", "b", I::gCanSeek, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanControl", "b", I::gTrue, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END};
}  // namespace

bool PlayerBus::start() {
    if (thread_.joinable()) return true;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    wake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || wake_ < 0) {
        stop();
        return false;
    }
    quit_ = false;
    thread_ = std::thread([this] { run(); });
    return true;
}

void PlayerBus::stop() {
    quit_ = true;
    wake();
    if (thread_.joinable()) thread_.join();
    registered_ = false;
    for (int *f : {&notify_, &wake_})
        if (*f >= 0) close(*f), *f = -1;
}

void PlayerBus::wake() {
    if (wake_ < 0) return;
    const uint64_t one = 1;
    (void)!write(wake_, &one, sizeof one);
}

void PlayerBus::poke() {
    if (notify_ < 0) return;
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

std::vector<PlayerRequest> PlayerBus::take() {
    uint64_t n = 0;
    (void)!read(notify_, &n, sizeof n);
    std::lock_guard lock(mu_);
    std::vector<PlayerRequest> out;
    out.swap(in_);
    return out;
}

bool PlayerBus::leave() {
    if (!registered_) return true;
    std::unique_lock lock(mu_);
    leaving_ = 1;
    out_.push_back({Out::Leave, {}, {}, {}, 0, false});
    wake();
    left_.wait_for(lock, std::chrono::seconds(2), [this] { return leaving_ != 1; });
    return leaving_ == 2;
}

void PlayerBus::setOwner(const std::string &owner) {
    std::lock_guard lock(mu_);
    owner_ = owner;
}

void PlayerBus::setStreaming(bool active, const std::map<std::string, std::string> &activePrefs) {
    std::lock_guard lock(mu_);
    streaming_ = active;
    activePrefs_ = active ? activePrefs : std::map<std::string, std::string>{};
}

void PlayerBus::post(Out o) {
    {
        std::lock_guard lock(mu_);
        out_.push_back(std::move(o));
    }
    wake();
}

void PlayerBus::position(const std::string &owner, double s) { post({Out::Position, owner, {}, {}, s, false}); }
void PlayerBus::duration(const std::string &owner, double s) { post({Out::Duration, owner, {}, {}, s, false}); }
void PlayerBus::paused(const std::string &owner, bool b) { post({Out::Paused, owner, {}, {}, 0, b}); }
void PlayerBus::fullscreen(const std::string &owner, bool b) { post({Out::Fullscreen, owner, {}, {}, 0, b}); }
void PlayerBus::loaded(const std::string &owner) { post({Out::Loaded, owner, {}, {}, 0, false}); }
void PlayerBus::ended(const std::string &owner) { post({Out::Ended, owner, {}, {}, 0, false}); }
void PlayerBus::failed(const std::string &owner) { post({Out::Failed, owner, {}, {}, 0, false}); }
void PlayerBus::closed(const std::string &owner, const std::string &reason) { post({Out::Closed, owner, reason, {}, 0, false}); }
void PlayerBus::nextRequested(const std::string &owner) { post({Out::Next, owner, {}, {}, 0, false}); }
void PlayerBus::previousRequested(const std::string &owner) { post({Out::Previous, owner, {}, {}, 0, false}); }
void PlayerBus::action(const std::string &owner, const std::string &name, const std::string &arg) {
    post({Out::Action, owner, name, arg, 0, false});
}
double PlayerBus::mprisPositionNow() const {
    double pos = mpris_.position;
    if (mpris_.active && !mpris_.paused && !mpris_.stopped) pos += double(steadyMs() - mprisAtMs_) / 1000.0;
    return mpris_.duration > 0 ? std::min(pos, mpris_.duration) : pos;
}

void PlayerBus::setMpris(const PlayerMpris &m) {
    bool tell = false;
    {
        std::lock_guard lock(mu_);
        const PlayerMpris &o = mpris_;
        const uint64_t now = steadyMs();
        if (m.active != o.active) mprisActiveDirty_ = true;
        if (m.identity != o.identity || m.desktop != o.desktop) mprisRootDirty_ = true;
        if (m.title != o.title || m.subtitle != o.subtitle || m.art != o.art || m.track != o.track || m.paused != o.paused ||
            m.stopped != o.stopped || m.volume != o.volume || m.canNext != o.canNext || m.canPrevious != o.canPrevious ||
            std::abs(m.duration - o.duration) > 0.5)
            mprisPropsDirty_ = true;
        // A jump (a seek from anywhere): where it was expected to be against where it is.
        if (m.active && o.active && m.track == o.track && std::abs(m.position - mprisPositionNow()) > 1.5) mprisSeeked_ = m.position;
        tell = mprisActiveDirty_ || mprisRootDirty_ || mprisPropsDirty_ || mprisSeeked_ >= 0;
        mpris_ = m;
        mprisAtMs_ = now;
    }
    if (tell) wake();
}

void PlayerBus::pauseOthers(const std::string &mprisName, const std::string &callerBus) {
    post({Out::PauseOthers, callerBus, mprisName, {}, 0, false});
}

void PlayerBus::run() {
    PlayerBusImpl b;
    b.p = this;
    if (sd_bus_open_user(&b.bus) < 0 || !b.bus) return;
    if (sd_bus_add_object_vtable(b.bus, &b.slot, kPath, kName, kVtable, &b) >= 0 && sd_bus_request_name(b.bus, kName, 0) >= 0)
        registered_ = true;
    sd_bus_add_object_vtable(b.bus, &b.mprisRoot, kMprisPath, kMprisRoot, kMprisRootTable, &b);
    sd_bus_add_object_vtable(b.bus, &b.mprisPlayer, kMprisPath, kMprisPlayer, kMprisPlayerTable, &b);
    sd_bus_match_signal(b.bus, &b.watch, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                        PlayerBusImpl::nameChanged, &b);
    auto lastTry = std::chrono::steady_clock::now();
    while (!quit_) {
        // Another process may hold the name: ask again now and then.
        if (!registered_ && std::chrono::steady_clock::now() - lastTry > std::chrono::seconds(5)) {
            lastTry = std::chrono::steady_clock::now();
            if (sd_bus_request_name(b.bus, kName, 0) >= 0) registered_ = true;
        }
        std::vector<Out> out;
        {
            std::lock_guard lock(mu_);
            out.swap(out_);
        }
        for (const Out &o : out) {
            const char *owner = o.owner.c_str();
            switch (o.kind) {
            case Out::Position: sd_bus_emit_signal(b.bus, kPath, kName, "PositionChanged", "sd", owner, o.d); break;
            case Out::Duration: sd_bus_emit_signal(b.bus, kPath, kName, "DurationChanged", "sd", owner, o.d); break;
            case Out::Paused: sd_bus_emit_signal(b.bus, kPath, kName, "PausedChanged", "sb", owner, int(o.b)); break;
            case Out::Fullscreen: sd_bus_emit_signal(b.bus, kPath, kName, "FullscreenChanged", "sb", owner, int(o.b)); break;
            case Out::Loaded: sd_bus_emit_signal(b.bus, kPath, kName, "Loaded", "s", owner); break;
            case Out::Ended: sd_bus_emit_signal(b.bus, kPath, kName, "Ended", "s", owner); break;
            case Out::Failed: sd_bus_emit_signal(b.bus, kPath, kName, "Failed", "s", owner); break;
            case Out::Closed: sd_bus_emit_signal(b.bus, kPath, kName, "Closed", "ss", owner, o.s1.c_str()); break;
            case Out::Next: sd_bus_emit_signal(b.bus, kPath, kName, "NextRequested", "s", owner); break;
            case Out::Previous: sd_bus_emit_signal(b.bus, kPath, kName, "PreviousRequested", "s", owner); break;
            case Out::Action: sd_bus_emit_signal(b.bus, kPath, kName, "Action", "sss", owner, o.s1.c_str(), o.s2.c_str()); break;
            case Out::PauseOthers: b.pauseOthers(o.s1, o.owner); break;
            case Out::Leave: {
                // What was sent to the name before it went is here by the time the bus answers.
                sd_bus_release_name(b.bus, kName);
                while (sd_bus_process(b.bus, nullptr) > 0) {}
                bool asked = false;
                {
                    std::lock_guard lock(mu_);
                    for (const PlayerRequest &r : in_) asked |= r.kind == PlayerRequest::Open;
                }
                if (asked) sd_bus_request_name(b.bus, kName, 0);
                std::lock_guard lock(mu_);
                leaving_ = asked ? 3 : 2;
                left_.notify_all();
                break;
            }
            }
        }
        b.mprisFlush();
        while (sd_bus_process(b.bus, nullptr) > 0) {}
        pollfd fds[2] = {{sd_bus_get_fd(b.bus), short(sd_bus_get_events(b.bus)), 0}, {wake_, POLLIN, 0}};
        poll(fds, 2, 1000);
        if (fds[1].revents & POLLIN) {
            uint64_t v = 0;
            (void)!read(wake_, &v, sizeof v);
        }
    }
    sd_bus_slot_unref(b.watch);
    sd_bus_slot_unref(b.mprisPlayer);
    sd_bus_slot_unref(b.mprisRoot);
    sd_bus_slot_unref(b.slot);
    sd_bus_flush_close_unref(b.bus);
}

}  // namespace stillwater::svc
