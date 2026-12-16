#include "mpris_service.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

namespace files {

namespace {

constexpr const char *kBusName = "org.mpris.MediaPlayer2.myshell_files";
constexpr const char *kObjPath = "/org/mpris/MediaPlayer2";
constexpr const char *kIfaceRoot = "org.mpris.MediaPlayer2";
constexpr const char *kIfacePlayer = "org.mpris.MediaPlayer2.Player";
constexpr const char *kIfaceTrackList = "org.mpris.MediaPlayer2.TrackList";

std::string makeTrackPath(int index) {
    if (index < 0) return "/org/mpris/MediaPlayer2/TrackList/NoTrack";
    return "/org/mpris/MediaPlayer2/track/" + std::to_string(index);
}

} // namespace

struct MprisRequest {
    enum class Kind {
        Play, Pause, TogglePlay, Stop, Next, Previous,
        Seek, SetPosition, SetVolume, GoTo, Raise
    } kind = Kind::Play;
    double number = 0.0;
    int index = -1;
};

struct MprisService::Impl {
    MprisCallbacks callbacks;
    std::thread thread;
    std::atomic<bool> quit{false};

    std::mutex mu;
    std::condition_variable cv;

    // Playback state
    std::string currentPath;
    std::string title;
    std::string artist;
    std::string album;
    std::string artUrl;
    double duration = 0.0;
    bool isPlayable = false;
    bool isVideo = false;

    bool isPlaying = false;
    double position = 0.0;
    double volume = 1.0;

    std::vector<std::string> queue;
    int currentIndex = -1;

    // Dirty flags for property emissions
    bool dirtyPlayer = false;
    bool dirtyTrackList = false;
    bool dirtySeeked = false;
    double seekedPosition = 0.0;

    // Requests queue for main thread
    std::mutex reqMu;
    std::deque<MprisRequest> requests;

    // Power management state
    uint32_t screenSaverCookie = 0;
    std::string screenSaverPath;
    bool screenSaverInhibited = false;
    bool suspendInhibited = false;
    bool targetScreenSaverInhibit = false;
    bool targetSuspendInhibit = false;
    bool dirtyInhibit = false;

    sd_bus *bus = nullptr;
    sd_bus_slot *slotRoot = nullptr;
    sd_bus_slot *slotPlayer = nullptr;
    sd_bus_slot *slotTrackList = nullptr;

    void pushRequest(MprisRequest req) {
        std::lock_guard lock(reqMu);
        requests.push_back(std::move(req));
    }

    void run();

    void syncScreenSaver(bool inhibit);
    void syncSuspend(bool inhibit);

    static int methodRaise(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        self->pushRequest({MprisRequest::Kind::Raise});
        return sd_bus_reply_method_return(m, "");
    }

    static int methodQuit(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        self->pushRequest({MprisRequest::Kind::Stop});
        return sd_bus_reply_method_return(m, "");
    }

    static int methodNext(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        self->pushRequest({MprisRequest::Kind::Next});
        return sd_bus_reply_method_return(m, "");
    }

    static int methodPrevious(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        self->pushRequest({MprisRequest::Kind::Previous});
        return sd_bus_reply_method_return(m, "");
    }

    static int methodPause(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        if (self->isPlayable) {
            self->pushRequest({MprisRequest::Kind::Pause});
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodPlayPause(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        if (self->isPlayable) {
            self->pushRequest({MprisRequest::Kind::TogglePlay});
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodStop(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        self->pushRequest({MprisRequest::Kind::Stop});
        return sd_bus_reply_method_return(m, "");
    }

    static int methodPlay(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        if (self->isPlayable) {
            self->pushRequest({MprisRequest::Kind::Play});
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodSeek(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        int64_t offsetUsec = 0;
        if (sd_bus_message_read(m, "x", &offsetUsec) < 0) return -EINVAL;
        if (self->isPlayable) {
            MprisRequest req;
            req.kind = MprisRequest::Kind::Seek;
            req.number = double(offsetUsec) / 1000000.0;
            self->pushRequest(req);
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodSetPosition(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        const char *trackId = nullptr;
        int64_t posUsec = 0;
        if (sd_bus_message_read(m, "ox", &trackId, &posUsec) < 0) return -EINVAL;
        if (self->isPlayable) {
            MprisRequest req;
            req.kind = MprisRequest::Kind::SetPosition;
            req.number = double(posUsec) / 1000000.0;
            self->pushRequest(req);
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodOpenUri(sd_bus_message *m, void *ud, sd_bus_error *err) {
        return sd_bus_reply_method_return(m, "");
    }

    static int methodGoTo(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        const char *trackId = nullptr;
        if (sd_bus_message_read(m, "o", &trackId) < 0 || !trackId) return -EINVAL;
        std::string s = trackId;
        const std::string prefix = "/org/mpris/MediaPlayer2/track/";
        if (s.rfind(prefix, 0) == 0) {
            try {
                int idx = std::stoi(s.substr(prefix.size()));
                MprisRequest req;
                req.kind = MprisRequest::Kind::GoTo;
                req.index = idx;
                self->pushRequest(req);
            } catch (...) {}
        }
        return sd_bus_reply_method_return(m, "");
    }

    static int methodGetTracksMetadata(sd_bus_message *m, void *ud, sd_bus_error *err) {
        auto *self = static_cast<Impl *>(ud);
        sd_bus_message *reply = nullptr;
        if (sd_bus_message_new_method_return(m, &reply) < 0) return -ENOMEM;

        sd_bus_message_enter_container(m, 'a', "o");
        sd_bus_message_open_container(reply, 'a', "a{sv}");

        std::lock_guard lock(self->mu);
        const char *id = nullptr;
        while (sd_bus_message_read_basic(m, 'o', &id) > 0 && id) {
            std::string s = id;
            const std::string prefix = "/org/mpris/MediaPlayer2/track/";
            int idx = -1;
            if (s.rfind(prefix, 0) == 0) {
                try { idx = std::stoi(s.substr(prefix.size())); } catch (...) {}
            }

            sd_bus_message_open_container(reply, 'a', "{sv}");
            if (idx >= 0 && idx < int(self->queue.size())) {
                const std::string &path = self->queue[size_t(idx)];
                std::string tTitle = (idx == self->currentIndex && !self->title.empty())
                                     ? self->title
                                     : std::filesystem::path(path).filename().string();
                std::string tArt = (idx == self->currentIndex) ? self->artUrl : "";
                double tSec = (idx == self->currentIndex) ? self->duration : 0.0;

                self->appendMetaEntry(reply, "mpris:trackid", "o", id);
                self->appendMetaEntry(reply, "xesam:url", "s", ("file://" + path).c_str());
                self->appendMetaEntry(reply, "xesam:title", "s", tTitle.c_str());
                if (!tArt.empty()) self->appendMetaEntry(reply, "mpris:artUrl", "s", tArt.c_str());
                if (tSec > 0.0) {
                    int64_t len = int64_t(tSec * 1000000.0);
                    self->appendMetaEntry(reply, "mpris:length", "x", &len);
                }
            }
            sd_bus_message_close_container(reply);
        }

        sd_bus_message_exit_container(m);
        sd_bus_message_close_container(reply);
        int r = sd_bus_send(self->bus, reply, nullptr);
        sd_bus_message_unref(reply);
        return r;
    }

    static void appendMetaEntry(sd_bus_message *reply, const char *key, const char *type, const void *val) {
        sd_bus_message_open_container(reply, 'e', "sv");
        sd_bus_message_append_basic(reply, 's', key);
        sd_bus_message_open_container(reply, 'v', type);
        sd_bus_message_append_basic(reply, type[0], val);
        sd_bus_message_close_container(reply);
        sd_bus_message_close_container(reply);
    }

    static int getCanQuit(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 0);
    }
    static int getFullscreen(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 0);
    }
    static int getCanSetFullscreen(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 0);
    }
    static int getCanRaise(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 1);
    }
    static int getHasTrackList(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 1);
    }
    static int getIdentity(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "s", "Files");
    }
    static int getDesktopEntry(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "s", "myshell-files");
    }
    static int getSupportedUriSchemes(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        const char *schemes[] = {"file", nullptr};
        return sd_bus_message_append_strv(reply, const_cast<char **>(schemes));
    }
    static int getSupportedMimeTypes(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        const char *mimes[] = {
            "video/mp4", "video/x-matroska", "video/webm", "video/quicktime",
            "audio/mpeg", "audio/ogg", "audio/flac", "audio/wav", nullptr
        };
        return sd_bus_message_append_strv(reply, const_cast<char **>(mimes));
    }

    static int getPlaybackStatus(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        // Images stay paused at all times. Only playable media (video/audio) can report "Playing".
        const char *st = self->currentPath.empty() ? "Stopped" : (self->isPlayable && self->isPlaying) ? "Playing" : "Paused";
        return sd_bus_message_append(reply, "s", st);
    }
    static int getLoopStatus(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "s", "None");
    }
    static int getRate(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "d", 1.0);
    }
    static int getShuffle(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 0);
    }
    static int getVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        return sd_bus_message_append(reply, "d", self->volume);
    }
    static int setVolume(sd_bus *, const char *, const char *, const char *, sd_bus_message *value, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        double v = 1.0;
        if (sd_bus_message_read(value, "d", &v) < 0) return -EINVAL;
        MprisRequest req;
        req.kind = MprisRequest::Kind::SetVolume;
        req.number = std::clamp(v, 0.0, 1.0);
        self->pushRequest(req);
        return 0;
    }
    static int getPosition(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        int64_t usec = int64_t(self->position * 1000000.0);
        return sd_bus_message_append(reply, "x", usec);
    }
    static int getCanGoNext(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        int can = (self->currentIndex >= 0 && self->currentIndex + 1 < int(self->queue.size())) ? 1 : 0;
        return sd_bus_message_append(reply, "b", can);
    }
    static int getCanGoPrevious(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        int can = (self->currentIndex > 0) ? 1 : 0;
        return sd_bus_message_append(reply, "b", can);
    }
    static int getCanPlay(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        return sd_bus_message_append(reply, "b", (!self->currentPath.empty() && self->isPlayable) ? 1 : 0);
    }
    static int getCanPause(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        return sd_bus_message_append(reply, "b", (!self->currentPath.empty() && self->isPlayable) ? 1 : 0);
    }
    static int getCanSeek(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        return sd_bus_message_append(reply, "b", (!self->currentPath.empty() && self->isPlayable && self->duration > 0.0) ? 1 : 0);
    }
    static int getCanControl(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 1);
    }

    static int getMetadata(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        sd_bus_message_open_container(reply, 'a', "{sv}");
        if (!self->currentPath.empty()) {
            std::string trk = makeTrackPath(self->currentIndex);
            appendMetaEntry(reply, "mpris:trackid", "o", trk.c_str());
            appendMetaEntry(reply, "xesam:url", "s", ("file://" + self->currentPath).c_str());
            std::string tTitle = !self->title.empty() ? self->title : std::filesystem::path(self->currentPath).filename().string();
            appendMetaEntry(reply, "xesam:title", "s", tTitle.c_str());
            if (!self->artist.empty()) {
                sd_bus_message_open_container(reply, 'e', "sv");
                sd_bus_message_append_basic(reply, 's', "xesam:artist");
                sd_bus_message_open_container(reply, 'v', "as");
                const char *arr[] = {self->artist.c_str(), nullptr};
                sd_bus_message_append_strv(reply, const_cast<char **>(arr));
                sd_bus_message_close_container(reply);
                sd_bus_message_close_container(reply);
            }
            if (!self->album.empty()) appendMetaEntry(reply, "xesam:album", "s", self->album.c_str());
            if (!self->artUrl.empty()) appendMetaEntry(reply, "mpris:artUrl", "s", self->artUrl.c_str());
            if (self->duration > 0.0) {
                int64_t len = int64_t(self->duration * 1000000.0);
                appendMetaEntry(reply, "mpris:length", "x", &len);
            }
        }
        return sd_bus_message_close_container(reply);
    }

    static int getTracks(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *ud, sd_bus_error *) {
        auto *self = static_cast<Impl *>(ud);
        std::lock_guard lock(self->mu);
        sd_bus_message_open_container(reply, 'a', "o");
        for (size_t i = 0; i < self->queue.size(); ++i) {
            std::string p = makeTrackPath(int(i));
            sd_bus_message_append_basic(reply, 'o', p.c_str());
        }
        return sd_bus_message_close_container(reply);
    }
    static int getCanEditTracks(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
        return sd_bus_message_append(reply, "b", 0);
    }
};

static const sd_bus_vtable vtableRoot[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Raise", "", "", MprisService::Impl::methodRaise, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Quit", "", "", MprisService::Impl::methodQuit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("CanQuit", "b", MprisService::Impl::getCanQuit, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Fullscreen", "b", MprisService::Impl::getFullscreen, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanSetFullscreen", "b", MprisService::Impl::getCanSetFullscreen, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanRaise", "b", MprisService::Impl::getCanRaise, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("HasTrackList", "b", MprisService::Impl::getHasTrackList, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Identity", "s", MprisService::Impl::getIdentity, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("DesktopEntry", "s", MprisService::Impl::getDesktopEntry, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedUriSchemes", "as", MprisService::Impl::getSupportedUriSchemes, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedMimeTypes", "as", MprisService::Impl::getSupportedMimeTypes, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

static const sd_bus_vtable vtablePlayer[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Next", "", "", MprisService::Impl::methodNext, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous", "", "", MprisService::Impl::methodPrevious, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause", "", "", MprisService::Impl::methodPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayPause", "", "", MprisService::Impl::methodPlayPause, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop", "", "", MprisService::Impl::methodStop, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Play", "", "", MprisService::Impl::methodPlay, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek", "x", "", MprisService::Impl::methodSeek, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", MprisService::Impl::methodSetPosition, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUri", "s", "", MprisService::Impl::methodOpenUri, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Seeked", "x", 0),
    SD_BUS_PROPERTY("PlaybackStatus", "s", MprisService::Impl::getPlaybackStatus, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("LoopStatus", "s", MprisService::Impl::getLoopStatus, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Rate", "d", MprisService::Impl::getRate, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Shuffle", "b", MprisService::Impl::getShuffle, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Metadata", "a{sv}", MprisService::Impl::getMetadata, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Volume", "d", MprisService::Impl::getVolume, MprisService::Impl::setVolume, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Position", "x", MprisService::Impl::getPosition, 0, 0),
    SD_BUS_PROPERTY("MinimumRate", "d", MprisService::Impl::getRate, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MaximumRate", "d", MprisService::Impl::getRate, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext", "b", MprisService::Impl::getCanGoNext, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanGoPrevious", "b", MprisService::Impl::getCanGoPrevious, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPlay", "b", MprisService::Impl::getCanPlay, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanPause", "b", MprisService::Impl::getCanPause, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanSeek", "b", MprisService::Impl::getCanSeek, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanControl", "b", MprisService::Impl::getCanControl, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

static const sd_bus_vtable vtableTrackList[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetTracksMetadata", "ao", "aa{sv}", MprisService::Impl::methodGetTracksMetadata, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GoTo", "o", "", MprisService::Impl::methodGoTo, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("TrackListReplaced", "aoo", 0),
    SD_BUS_PROPERTY("Tracks", "ao", MprisService::Impl::getTracks, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("CanEditTracks", "b", MprisService::Impl::getCanEditTracks, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

void MprisService::Impl::syncScreenSaver(bool inhibit) {
    if (inhibit == screenSaverInhibited) return;
    if (inhibit) {
        if (!bus) return;
        for (const char *path : {"/org/freedesktop/ScreenSaver", "/ScreenSaver"}) {
            sd_bus_message *m = nullptr;
            if (sd_bus_message_new_method_call(bus, &m, "org.freedesktop.ScreenSaver",
                                               path,
                                               "org.freedesktop.ScreenSaver", "Inhibit") >= 0) {
                sd_bus_message_append(m, "ss", "Files", "Playing video");
                sd_bus_message *reply = nullptr;
                if (sd_bus_call(bus, m, 0, nullptr, &reply) >= 0 && reply) {
                    sd_bus_message_read(reply, "u", &screenSaverCookie);
                    screenSaverInhibited = true;
                    screenSaverPath = path;
                    sd_bus_message_unref(reply);
                    sd_bus_message_unref(m);
                    break;
                }
                sd_bus_message_unref(m);
            }
        }
    } else {
        if (screenSaverInhibited && bus && screenSaverCookie != 0) {
            const char *path = screenSaverPath.empty() ? "/org/freedesktop/ScreenSaver" : screenSaverPath.c_str();
            sd_bus_message *m = nullptr;
            if (sd_bus_message_new_method_call(bus, &m, "org.freedesktop.ScreenSaver",
                                               path,
                                               "org.freedesktop.ScreenSaver", "UnInhibit") >= 0) {
                sd_bus_message_append(m, "u", screenSaverCookie);
                sd_bus_call(bus, m, 0, nullptr, nullptr);
                sd_bus_message_unref(m);
            }
            screenSaverCookie = 0;
            screenSaverInhibited = false;
            screenSaverPath.clear();
        }
    }
}

void MprisService::Impl::syncSuspend(bool inhibit) {
    if (inhibit == suspendInhibited) return;
    const char *runtimeDir = std::getenv("XDG_RUNTIME_DIR");
    const std::string dir = (runtimeDir ? std::string(runtimeDir) : "/tmp") + "/myshell";
    const std::string file = dir + "/suspend-hold-files";
    if (inhibit) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::ofstream f(file);
        if (f.is_open()) {
            f << getpid() << "\nFiles\n";
            suspendInhibited = true;
        }
    } else {
        std::error_code ec;
        std::filesystem::remove(file, ec);
        suspendInhibited = false;
    }
}

void MprisService::Impl::run() {
    if (sd_bus_open_user(&bus) < 0 || !bus) return;

    sd_bus_add_object_vtable(bus, &slotRoot, kObjPath, kIfaceRoot, vtableRoot, this);
    sd_bus_add_object_vtable(bus, &slotPlayer, kObjPath, kIfacePlayer, vtablePlayer, this);
    sd_bus_add_object_vtable(bus, &slotTrackList, kObjPath, kIfaceTrackList, vtableTrackList, this);

    sd_bus_request_name(bus, kBusName, SD_BUS_NAME_REPLACE_EXISTING);

    while (!quit.load()) {
        bool doPlayer = false, doTracks = false, doSeeked = false;
        double sPos = 0.0;
        bool doInhibit = false;
        bool reqSS = false, reqSus = false;
        {
            std::lock_guard lock(mu);
            if (dirtyPlayer) { doPlayer = true; dirtyPlayer = false; }
            if (dirtyTrackList) { doTracks = true; dirtyTrackList = false; }
            if (dirtySeeked) { doSeeked = true; sPos = seekedPosition; dirtySeeked = false; }
            if (dirtyInhibit || (targetScreenSaverInhibit != screenSaverInhibited) || (targetSuspendInhibit != suspendInhibited)) {
                doInhibit = true;
                dirtyInhibit = false;
                reqSS = targetScreenSaverInhibit;
                reqSus = targetSuspendInhibit;
            }
        }

        if (doInhibit) {
            syncScreenSaver(reqSS);
            syncSuspend(reqSus);
        }

        if (doPlayer) {
            sd_bus_emit_properties_changed(bus, kObjPath, kIfacePlayer,
                                           "PlaybackStatus", "Metadata", "Volume",
                                           "CanGoNext", "CanGoPrevious", "CanPlay",
                                           "CanPause", "CanSeek", nullptr);
        }
        if (doTracks) {
            sd_bus_emit_properties_changed(bus, kObjPath, kIfaceTrackList, "Tracks", nullptr);
        }
        if (doSeeked) {
            int64_t usec = int64_t(sPos * 1000000.0);
            sd_bus_emit_signal(bus, kObjPath, kIfacePlayer, "Seeked", "x", usec);
        }

        while (sd_bus_process(bus, nullptr) > 0) {}

        int busFd = sd_bus_get_fd(bus);
        if (busFd >= 0) {
            pollfd pfd{busFd, short(sd_bus_get_events(bus)), 0};
            poll(&pfd, 1, 50);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    syncScreenSaver(false);
    syncSuspend(false);

    if (slotRoot) sd_bus_slot_unref(slotRoot);
    if (slotPlayer) sd_bus_slot_unref(slotPlayer);
    if (slotTrackList) sd_bus_slot_unref(slotTrackList);
    sd_bus_release_name(bus, kBusName);
    sd_bus_flush_close_unref(bus);
    bus = nullptr;
}

MprisService::MprisService() : impl_(std::make_unique<Impl>()) {}

MprisService::~MprisService() {
    stop();
}

bool MprisService::start(MprisCallbacks callbacks) {
    impl_->callbacks = std::move(callbacks);
    impl_->quit.store(false);
    impl_->thread = std::thread([this] { impl_->run(); });
    return true;
}

void MprisService::stop() {
    {
        std::lock_guard lock(impl_->mu);
        impl_->targetScreenSaverInhibit = false;
        impl_->targetSuspendInhibit = false;
        impl_->syncSuspend(false);
    }
    if (impl_->thread.joinable()) {
        impl_->quit.store(true);
        impl_->thread.join();
    }
}

void MprisService::updateTrack(const std::string &path, const std::string &title,
                               const std::string &artist, const std::string &album,
                               const std::string &artUrl, double durationSec, bool isPlayable, bool isVideo) {
    std::lock_guard lock(impl_->mu);
    impl_->currentPath = path;
    impl_->title = title;
    impl_->artist = artist;
    impl_->album = album;
    impl_->artUrl = artUrl;
    impl_->duration = durationSec;
    impl_->isPlayable = isPlayable;
    impl_->isVideo = isVideo;
    if (!isPlayable) {
        impl_->isPlaying = false;
        impl_->position = 0.0;
    }
    impl_->dirtyPlayer = true;
}

void MprisService::updateState(bool isPlaying, double positionSec, double volume01) {
    std::lock_guard lock(impl_->mu);
    if (!impl_->isPlayable) {
        isPlaying = false;
        positionSec = 0.0;
    }
    if (std::abs(positionSec - impl_->position) > 2.0 && isPlaying) {
        impl_->dirtySeeked = true;
        impl_->seekedPosition = positionSec;
    }
    impl_->isPlaying = isPlaying;
    impl_->position = positionSec;
    impl_->volume = volume01;
    impl_->dirtyPlayer = true;
}

void MprisService::updatePlaylist(const std::vector<std::string> &queue, int currentIndex) {
    std::lock_guard lock(impl_->mu);
    impl_->queue = queue;
    impl_->currentIndex = currentIndex;
    impl_->dirtyTrackList = true;
}

void MprisService::setScreenSaverInhibit(bool inhibit) {
    std::lock_guard lock(impl_->mu);
    impl_->targetScreenSaverInhibit = inhibit;
    impl_->dirtyInhibit = true;
}

void MprisService::setSuspendInhibit(bool inhibit) {
    std::lock_guard lock(impl_->mu);
    impl_->targetSuspendInhibit = inhibit;
    impl_->dirtyInhibit = true;
    impl_->syncSuspend(inhibit);
}

void MprisService::processRequests() {
    std::deque<MprisRequest> reqs;
    {
        std::lock_guard lock(impl_->reqMu);
        reqs.swap(impl_->requests);
    }
    for (const auto &r : reqs) {
        switch (r.kind) {
        case MprisRequest::Kind::Play:
            if (impl_->callbacks.play) impl_->callbacks.play();
            break;
        case MprisRequest::Kind::Pause:
            if (impl_->callbacks.pause) impl_->callbacks.pause();
            break;
        case MprisRequest::Kind::TogglePlay:
            if (impl_->callbacks.togglePlay) impl_->callbacks.togglePlay();
            break;
        case MprisRequest::Kind::Stop:
            if (impl_->callbacks.stop) impl_->callbacks.stop();
            break;
        case MprisRequest::Kind::Next:
            if (impl_->callbacks.next) impl_->callbacks.next();
            break;
        case MprisRequest::Kind::Previous:
            if (impl_->callbacks.previous) impl_->callbacks.previous();
            break;
        case MprisRequest::Kind::Seek:
            if (impl_->callbacks.seek) impl_->callbacks.seek(r.number);
            break;
        case MprisRequest::Kind::SetPosition:
            if (impl_->callbacks.setPosition) impl_->callbacks.setPosition(r.number);
            break;
        case MprisRequest::Kind::SetVolume:
            if (impl_->callbacks.setVolume) impl_->callbacks.setVolume(r.number);
            break;
        case MprisRequest::Kind::GoTo:
            if (impl_->callbacks.goTo) impl_->callbacks.goTo(r.index);
            break;
        case MprisRequest::Kind::Raise:
            if (impl_->callbacks.raise) impl_->callbacks.raise();
            break;
        }
    }
}

} // namespace files
