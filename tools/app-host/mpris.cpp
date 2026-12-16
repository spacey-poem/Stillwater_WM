// MPRIS for an app's queue (mpris.hpp).
#include "mpris.hpp"
#include "media.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <unistd.h>

namespace swapp {

namespace {

constexpr const char *kPath = "/org/mpris/MediaPlayer2";
constexpr const char *kRoot = "org.mpris.MediaPlayer2";
constexpr const char *kPlayer = "org.mpris.MediaPlayer2.Player";
constexpr const char *kTracks = "org.mpris.MediaPlayer2.TrackList";
constexpr const char *kNoTrack = "/org/mpris/MediaPlayer2/TrackList/NoTrack";
constexpr const char *kTrackPrefix = "/org/mpris/MediaPlayer2/Track/";
constexpr size_t kWindow = 30;

Mpris &M(void *ud) { return *static_cast<Mpris *>(ud); }

uint64_t uidOf(const char *path) {
    if (!path || std::strncmp(path, kTrackPrefix, std::strlen(kTrackPrefix)) != 0) return 0;
    return std::strtoull(path + std::strlen(kTrackPrefix), nullptr, 10);
}

int replyOk(sd_bus_message *m) { return sd_bus_reply_method_return(m, ""); }

// ---- MediaPlayer2 ----

int mRaise(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().raise();
    return replyOk(m);
}
int mQuit(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().quit();
    return replyOk(m);
}
int pTrue(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
    return sd_bus_message_append(r, "b", 1);
}
int pFalse(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
    return sd_bus_message_append(r, "b", 0);
}
int pIdentity(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "s", M(ud).media().identity().c_str());
}
int pDesktop(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "s", M(ud).media().desktopEntry().c_str());
}
int pEmptyList(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
    return sd_bus_message_append(r, "as", 0);
}

const sd_bus_vtable kRootTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Raise", "", "", mRaise, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Quit", "", "", mQuit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("CanQuit", "b", pTrue, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanRaise", "b", pTrue, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("HasTrackList", "b", pTrue, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Identity", "s", pIdentity, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("DesktopEntry", "s", pDesktop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedUriSchemes", "as", pEmptyList, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedMimeTypes", "as", pEmptyList, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// ---- Player ----

int mNext(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().next();
    return replyOk(m);
}
int mPrevious(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().previous();
    return replyOk(m);
}
int mPause(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().pause();
    return replyOk(m);
}
int mPlayPause(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().toggle();
    return replyOk(m);
}
int mStop(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().stop();
    return replyOk(m);
}
int mPlay(sd_bus_message *m, void *ud, sd_bus_error *) {
    M(ud).media().play();
    return replyOk(m);
}
int mSeek(sd_bus_message *m, void *ud, sd_bus_error *) {
    int64_t off = 0;
    if (const int r = sd_bus_message_read(m, "x", &off); r < 0) return r;
    Media &media = M(ud).media();
    if (media.active()) media.seekMs((media.positionUs() + off) / 1000);
    return replyOk(m);
}
int mSetPosition(sd_bus_message *m, void *ud, sd_bus_error *) {
    const char *track = nullptr;
    int64_t pos = 0;
    if (const int r = sd_bus_message_read(m, "ox", &track, &pos); r < 0) return r;
    Media &media = M(ud).media();
    const int cur = media.currentIndex();
    if (cur >= 0 && uidOf(track) == media.items()[size_t(cur)].uid && pos >= 0) media.seekMs(pos / 1000);
    return replyOk(m);
}
int mOpenUri(sd_bus_message *m, void *, sd_bus_error *e) {
    return sd_bus_error_set(e, "org.mpris.MediaPlayer2.Error.NotSupported", "opening URIs isn't supported");
}

int pStatus(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    Media &media = M(ud).media();
    return sd_bus_message_append(r, "s", media.playing() ? "Playing" : media.active() ? "Paused" : "Stopped");
}
int pLoop(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    static const char *const kLoop[] = {"None", "Playlist", "Track"};
    return sd_bus_message_append(r, "s", kLoop[std::clamp(M(ud).media().repeat(), 0, 2)]);
}
int sLoop(sd_bus *, const char *, const char *, const char *, sd_bus_message *v, void *ud, sd_bus_error *) {
    const char *s = nullptr;
    if (const int r = sd_bus_message_read(v, "s", &s); r < 0) return r;
    const std::string l = s ? s : "";
    M(ud).media().setRepeat(l == "Track" ? 2 : l == "Playlist" ? 1 : 0);
    return 1;
}
int pShuffle(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "b", M(ud).media().shuffle() ? 1 : 0);
}
int sShuffle(sd_bus *, const char *, const char *, const char *, sd_bus_message *v, void *ud, sd_bus_error *) {
    int b = 0;
    if (const int r = sd_bus_message_read(v, "b", &b); r < 0) return r;
    M(ud).media().setShuffle(b != 0);
    return 1;
}
int pRate(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
    return sd_bus_message_append(r, "d", 1.0);
}
int sRate(sd_bus *, const char *, const char *, const char *, sd_bus_message *v, void *, sd_bus_error *) {
    double d = 1;
    return sd_bus_message_read(v, "d", &d) < 0 ? -EINVAL : 1;  // one speed only
}
int pVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "d", M(ud).media().volume());
}
int sVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *v, void *ud, sd_bus_error *) {
    double d = 1;
    if (const int r = sd_bus_message_read(v, "d", &d); r < 0) return r;
    M(ud).media().setVolume(d);
    M(ud).volumeChanged();
    return 1;
}
int pPosition(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "x", M(ud).media().positionUs());
}
int pMetadata(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return M(ud).appendMetadata(r, M(ud).media().currentIndex());
}
int pCanNext(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "b", M(ud).media().upcoming(1).empty() ? 0 : 1);
}
int pCanPrevious(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "b", M(ud).media().active() ? 1 : 0);
}
int pCanPlay(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "b", M(ud).media().items().empty() ? 0 : 1);
}
int pActive(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    return sd_bus_message_append(r, "b", M(ud).media().active() ? 1 : 0);
}
int pOne(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *, sd_bus_error *) {
    return sd_bus_message_append(r, "d", 1.0);
}

const sd_bus_vtable kPlayerTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Next", "", "", mNext, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous", "", "", mPrevious, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause", "", "", mPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayPause", "", "", mPlayPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop", "", "", mStop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Play", "", "", mPlay, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek", "x", "", mSeek, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", mSetPosition, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUri", "s", "", mOpenUri, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Seeked", "x", 0),
    SD_BUS_PROPERTY("PlaybackStatus", "s", pStatus, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("LoopStatus", "s", pLoop, sLoop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_WRITABLE_PROPERTY("Rate", "d", pRate, sRate, 0, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_WRITABLE_PROPERTY("Shuffle", "b", pShuffle, sShuffle, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Metadata", "a{sv}", pMetadata, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Volume", "d", pVolume, sVolume, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE | SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("Position", "x", pPosition, 0, 0),  // not signalled (Seeked is)
    SD_BUS_PROPERTY("MinimumRate", "d", pOne, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MaximumRate", "d", pOne, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext", "b", pCanNext, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanGoPrevious", "b", pCanPrevious, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPlay", "b", pCanPlay, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPause", "b", pActive, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanSeek", "b", pActive, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanControl", "b", pTrue, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

// ---- TrackList ----

int mGetTracksMetadata(sd_bus_message *m, void *ud, sd_bus_error *) {
    Mpris &mp = M(ud);
    std::vector<int> want;
    if (int r = sd_bus_message_enter_container(m, 'a', "o"); r < 0) return r;
    const char *p = nullptr;
    while (sd_bus_message_read(m, "o", &p) > 0)
        if (const int i = mp.media().indexOf(uidOf(p)); i >= 0 && want.size() < 1000) want.push_back(i);
    sd_bus_message_exit_container(m);
    sd_bus_message *reply = nullptr;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "a{sv}");
    for (int i : want)
        if (r >= 0) r = mp.appendMetadata(reply, i);
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_send(nullptr, reply, nullptr);
    sd_bus_message_unref(reply);
    return r;
}
int mGoTo(sd_bus_message *m, void *ud, sd_bus_error *) {
    const char *p = nullptr;
    if (const int r = sd_bus_message_read(m, "o", &p); r < 0) return r;
    Media &media = M(ud).media();
    if (const int i = media.indexOf(uidOf(p)); i >= 0) media.jump(i);
    return replyOk(m);
}
int mNotEditable(sd_bus_message *, void *, sd_bus_error *e) {
    return sd_bus_error_set(e, "org.mpris.MediaPlayer2.TrackList.Error.NotEditable", "the app keeps its own queue");
}
int pTracks(sd_bus *, const char *, const char *, const char *, sd_bus_message *r, void *ud, sd_bus_error *) {
    int rc = sd_bus_message_open_container(r, 'a', "o");
    for (uint64_t uid : M(ud).window())
        if (rc >= 0) rc = sd_bus_message_append(r, "o", Mpris::trackPath(uid).c_str());
    return rc < 0 ? rc : sd_bus_message_close_container(r);
}

const sd_bus_vtable kTrackTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetTracksMetadata", "ao", "aa{sv}", mGetTracksMetadata, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AddTrack", "sob", "", mNotEditable, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RemoveTrack", "o", "", mNotEditable, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GoTo", "o", "", mGoTo, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("TrackListReplaced", "ao", 0),
    SD_BUS_SIGNAL("TrackAdded", "a{sv}o", 0),
    SD_BUS_SIGNAL("TrackRemoved", "o", 0),
    SD_BUS_SIGNAL("TrackMetadataChanged", "oa{sv}", 0),
    SD_BUS_PROPERTY("Tracks", "ao", pTracks, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("CanEditTracks", "b", pFalse, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END,
};

}  // namespace

// ---- Mpris ----

Mpris::Mpris(Media &media, const std::string &busName) : media_(media) {
    if (sd_bus_open_user(&bus_) < 0) {
        bus_ = nullptr;
        return;
    }
    sd_bus_add_object_vtable(bus_, &slots_[0], kPath, kRoot, kRootTable, this);
    sd_bus_add_object_vtable(bus_, &slots_[1], kPath, kPlayer, kPlayerTable, this);
    sd_bus_add_object_vtable(bus_, &slots_[2], kPath, kTracks, kTrackTable, this);
    base_ = busName;  // taken at the first flush with something queued
}

Mpris::~Mpris() {
    for (auto *&s : slots_) s = sd_bus_slot_unref(s);
    if (bus_) {
        if (!name_.empty()) sd_bus_release_name(bus_, name_.c_str());
        sd_bus_flush(bus_);
        bus_ = sd_bus_flush_close_unref(bus_);
    }
}

int Mpris::fd() const { return bus_ ? sd_bus_get_fd(bus_) : -1; }

int Mpris::timeoutMs() const {
    uint64_t usec = 0;
    if (!bus_ || sd_bus_get_timeout(bus_, &usec) < 0 || usec == UINT64_MAX) return -1;
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    const uint64_t now = uint64_t(t.tv_sec) * 1000000 + uint64_t(t.tv_nsec) / 1000;
    return usec <= now ? 0 : int(std::min<uint64_t>((usec - now) / 1000 + 1, 60000));
}

void Mpris::process() {
    if (!bus_) return;
    for (int i = 0; i < 64 && sd_bus_process(bus_, nullptr) > 0; ++i) {
    }
}

std::string Mpris::trackPath(uint64_t uid) { return uid ? kTrackPrefix + std::to_string(uid) : kNoTrack; }

std::vector<uint64_t> Mpris::window() const {
    std::vector<uint64_t> out;
    const int cur = media_.currentIndex();
    if (cur < 0) return out;
    out.push_back(media_.items()[size_t(cur)].uid);
    for (int i : media_.upcoming(kWindow - 1)) out.push_back(media_.items()[size_t(i)].uid);
    return out;
}

int Mpris::appendMetadata(sd_bus_message *m, int index) {
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r < 0) return r;
    auto entry = [&](const char *key, const char *sig, auto... v) {
        if (r < 0) return;
        r = sd_bus_message_open_container(m, 'e', "sv");
        if (r >= 0) r = sd_bus_message_append(m, "s", key);
        if (r >= 0) r = sd_bus_message_open_container(m, 'v', sig);
        if (r >= 0) r = sd_bus_message_append(m, sig, v...);
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
    };
    if (index < 0 || index >= int(media_.items().size())) {
        entry("mpris:trackid", "o", kNoTrack);
    } else {
        const Media::Item &it = media_.items()[size_t(index)];
        const std::string path = trackPath(it.uid);
        entry("mpris:trackid", "o", path.c_str());
        int64_t lenUs = int64_t(it.durationMs) * 1000;
        entry("mpris:length", "x", lenUs);
        const std::string title = it.title.empty()
                                      ? (it.isStream ? std::string("Stream") : it.path.substr(it.path.rfind('/') + 1))
                                      : it.title;
        entry("xesam:title", "s", title.c_str());
        if (!it.artist.empty()) entry("xesam:artist", "as", 1, it.artist.c_str());
        if (!it.album.empty()) entry("xesam:album", "s", it.album.c_str());
        if (const std::string art = media_.artUrl(it.uid); !art.empty()) entry("mpris:artUrl", "s", art.c_str());
    }
    return r < 0 ? r : sd_bus_message_close_container(m);
}

void Mpris::flush() {
    if (!bus_) return;
    if (const bool want = !media_.items().empty(); want && name_.empty() && !nameRefused_) {
        name_ = base_;
        if (sd_bus_request_name(bus_, name_.c_str(), 0) < 0) {  // taken (another session's copy): an instance name
            name_ = base_ + ".instance" + std::to_string(::getpid());
            if (sd_bus_request_name(bus_, name_.c_str(), 0) < 0) name_.clear(), nameRefused_ = true;
        }
    } else if (!want && !name_.empty()) {
        sd_bus_release_name(bus_, name_.c_str());
        name_.clear();
    }
    if (seekedUs_ >= 0) {
        sd_bus_emit_signal(bus_, kPath, kPlayer, "Seeked", "x", seekedUs_);
        seekedUs_ = -1;
    }
    if (dirtyStatus_ || dirtyMetadata_ || dirtyVolume_) {
        std::vector<const char *> names;
        if (dirtyStatus_)
            for (const char *n : {"PlaybackStatus", "LoopStatus", "Shuffle", "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek"})
                names.push_back(n);
        if (dirtyMetadata_) names.push_back("Metadata");
        if (dirtyVolume_) names.push_back("Volume");
        names.push_back(nullptr);
        sd_bus_emit_properties_changed_strv(bus_, kPath, kPlayer, const_cast<char **>(names.data()));
    }
    if (dirtyTracks_) {
        // Replaced only when the window (or a picture in it) is different from what was said.
        const std::vector<uint64_t> w = window();
        std::string sig;
        for (uint64_t uid : w) sig += std::to_string(uid) + (media_.artUrl(uid).empty() ? "," : "*,");
        if (sig != lastTracks_) {
            lastTracks_ = sig;
            sd_bus_message *msg = nullptr;
            if (sd_bus_message_new_signal(bus_, &msg, kPath, kTracks, "TrackListReplaced") >= 0) {
                int r = sd_bus_message_open_container(msg, 'a', "o");
                for (uint64_t uid : w)
                    if (r >= 0) r = sd_bus_message_append(msg, "o", trackPath(uid).c_str());
                if (r >= 0) r = sd_bus_message_close_container(msg);
                const std::string cur = trackPath(w.empty() ? 0 : w.front());
                if (r >= 0) r = sd_bus_message_append(msg, "o", cur.c_str());
                if (r >= 0) sd_bus_send(bus_, msg, nullptr);
                sd_bus_message_unref(msg);
            }
            const char *inv[] = {"Tracks", nullptr};
            sd_bus_emit_properties_changed_strv(bus_, kPath, kTracks, const_cast<char **>(inv));
        }
    }
    dirtyStatus_ = dirtyMetadata_ = dirtyVolume_ = dirtyTracks_ = false;
    sd_bus_flush(bus_);
}

}  // namespace swapp
