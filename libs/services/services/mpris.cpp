// MPRIS on the session bus: every org.mpris.MediaPlayer2.* player, for the
// media cards (PlayerCard.qml, Playback.qml): what plays, its metadata,
// what it can do, and its position at a time (carried forward by whoever
// draws it; players don't signal the position while it runs, only Seeked).
// Signals come from the player's unique connection, so each player keeps
// its owner. The active player is the last one to start playing.
#include "services/backends.hpp"
#include "services/sdbus.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cstring>

namespace stillwater::svc {

namespace {

constexpr const char *kPrefix = "org.mpris.MediaPlayer2.";
constexpr const char *kPath = "/org/mpris/MediaPlayer2";
constexpr const char *kPlayer = "org.mpris.MediaPlayer2.Player";
constexpr const char *kTrackList = "org.mpris.MediaPlayer2.TrackList";
constexpr size_t kUpNext = 6;

bool audioFocusEnabled() {
    std::string path = stillwater::qs::shellConfPath();
    const size_t slash = path.rfind('/');
    if (slash == std::string::npos) return true;
    path.replace(slash + 1, std::string::npos, "PlayerManager.conf");
    const auto v = stillwater::qs::rawValue(path, "General", "audioFocusEnabled");
    if (!v) return true;
    return *v != "false" && *v != "0";
}

void markSender(BusState &st, const char *sender) {
    if (!sender) return;
    for (auto &[name, p] : st.players)
        if (p.unique == sender) st.playersDirty.insert(name);
    st.dirty |= Players;
}

int onChanged(sd_bus_message *msg, void *ud, sd_bus_error *) {
    markSender(*static_cast<BusState *>(ud), sd_bus_message_get_sender(msg));
    return 0;
}

std::string ownerOf(sd_bus *bus, const std::string &name) {
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    std::string out;
    if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", &err, &reply, "s",
                           name.c_str()) >= 0) {
        const char *u = nullptr;
        if (sd_bus_message_read_basic(reply, 's', &u) >= 0 && u) out = u;
        sd_bus_message_unref(reply);
    }
    sd_bus_error_free(&err);
    return out;
}

void addPlayer(BusState &st, const std::string &name, const std::string &unique) {
    MprisPlayer &p = st.players[name];
    p.unique = unique.empty() ? ownerOf(st.user, name) : unique;
    p.p.bus = name;
    p.p.instance = name.substr(std::strlen(kPrefix));
    p.p.name = p.p.instance.substr(0, p.p.instance.find(".instance"));
    st.playersDirty.insert(name);
    st.dirty |= Players;
}

int onOwner(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *name = nullptr, *from = nullptr, *to = nullptr;
    if (sd_bus_message_read(msg, "sss", &name, &from, &to) < 0 || !name || std::strncmp(name, kPrefix, std::strlen(kPrefix))) return 0;
    if (to && *to) addPlayer(*st, name, to);
    else st->players.erase(name);
    st->dirty |= Players;
    return 0;
}

// The tracks after the current one, from the player's TrackList: its Tracks (object paths), then
// GetTracksMetadata for the few that follow the current track.
void readUpNext(BusState &st, MprisPlayer &mp) {
    Player &p = mp.p;
    p.upNext.clear();
    std::vector<std::string> ids;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    if (sd_bus_get_property(st.user, p.bus.c_str(), kPath, kTrackList, "Tracks", &err, &reply, "ao") >= 0) {
        if (sd_bus_message_enter_container(reply, 'a', "o") >= 0) {
            const char *o = nullptr;
            bool after = p.trackId.empty();
            while (sd_bus_message_read_basic(reply, 'o', &o) > 0 && ids.size() < kUpNext) {
                if (!o) continue;
                if (after) ids.emplace_back(o);
                else if (p.trackId == o) after = true;
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_unref(reply);
        reply = nullptr;
    }
    sd_bus_error_free(&err);
    if (ids.empty()) return;
    sd_bus_message *call = nullptr;
    if (sd_bus_message_new_method_call(st.user, &call, p.bus.c_str(), kPath, kTrackList, "GetTracksMetadata") < 0) return;
    int r = sd_bus_message_open_container(call, 'a', "o");
    for (const auto &id : ids)
        if (r >= 0) r = sd_bus_message_append_basic(call, 'o', id.c_str());
    if (r >= 0) r = sd_bus_message_close_container(call);
    if (r >= 0) r = sd_bus_call(st.user, call, 500000, &err, &reply);  // 0.5 s: a stuck player can't stall the bus thread long
    sd_bus_message_unref(call);
    if (r >= 0 && sd_bus_message_enter_container(reply, 'a', "a{sv}") >= 0) {
        while (sd_bus_message_at_end(reply, false) == 0 && p.upNext.size() < kUpNext) {
            Player::Next n;
            // Each element is a bare a{sv} (not in a variant, as the Metadata property is).
            if (!sdbus::readDict(reply, [&](const char *key, const sdbus::Var &v) {
                    if (!std::strcmp(key, "mpris:trackid")) n.id = v.s;
                    else if (!std::strcmp(key, "xesam:title")) n.title = v.s;
                    else if (!std::strcmp(key, "mpris:artUrl")) n.artUrl = st.art ? st.art->resolve(v.s) : v.s;
                    else if (!std::strcmp(key, "xesam:artist")) {
                        n.artist = v.s;
                        for (size_t i = 0; i < v.strs.size(); ++i) n.artist += (i ? ", " : "") + v.strs[i];
                    }
                }))
                break;
            if (!n.id.empty()) p.upNext.push_back(std::move(n));
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);
}

void readPlayer(BusState &st, MprisPlayer &mp) {
    Player &p = mp.p;
    if (mp.fresh) {
        sdbus::Var identity;
        if (sdbus::get(st.user, p.bus.c_str(), kPath, "org.mpris.MediaPlayer2", "Identity", identity)) p.identity = identity.s;
        sdbus::Var hasTracks;
        mp.tracks = sdbus::get(st.user, p.bus.c_str(), kPath, "org.mpris.MediaPlayer2", "HasTrackList", hasTracks) && hasTracks.b();
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_message *reply = nullptr;
        if (sd_bus_call_method(st.user, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                               "GetConnectionUnixProcessID", &err, &reply, "s", p.bus.c_str()) >= 0) {
            sd_bus_message_read_basic(reply, 'u', &p.pid);
            sd_bus_message_unref(reply);
        }
        sd_bus_error_free(&err);
        mp.fresh = false;
    }
    const std::string before = p.status;
    p.title.clear(), p.artist.clear(), p.album.clear(), p.artUrl.clear(), p.trackId.clear();
    p.lengthUs = 0;
    sdbus::getAllRaw(st.user, p.bus.c_str(), kPath, kPlayer, [&](const char *name, sd_bus_message *m) {
        if (!std::strcmp(name, "Metadata")) {
            sdbus::readVarDict(m, [&](const char *key, const sdbus::Var &v) {
                if (!std::strcmp(key, "xesam:title")) p.title = v.s;
                else if (!std::strcmp(key, "xesam:album")) p.album = v.s;
                else if (!std::strcmp(key, "mpris:artUrl")) p.artUrl = st.art ? st.art->resolve(v.s) : v.s;
                else if (!std::strcmp(key, "mpris:trackid")) p.trackId = v.s;
                else if (!std::strcmp(key, "mpris:length")) p.lengthUs = v.i;
                else if (!std::strcmp(key, "xesam:artist")) {
                    p.artist = v.s;  // a string from some players, an array by the spec
                    for (size_t i = 0; i < v.strs.size(); ++i) p.artist += (i ? ", " : "") + v.strs[i];
                }
            });
            return;
        }
        sdbus::Var v;
        sdbus::readVar(m, v);
        if (!std::strcmp(name, "PlaybackStatus")) p.status = v.s;
        else if (!std::strcmp(name, "Position")) p.positionUs = v.i;
        else if (!std::strcmp(name, "Rate")) p.rate = v.d > 0 ? v.d : 1;
        else if (!std::strcmp(name, "CanPlay")) p.canPlay = v.b();
        else if (!std::strcmp(name, "CanPause")) p.canPause = v.b();
        else if (!std::strcmp(name, "CanGoNext")) p.canNext = v.b();
        else if (!std::strcmp(name, "CanGoPrevious")) p.canPrevious = v.b();
        else if (!std::strcmp(name, "CanSeek")) p.canSeek = v.b();
    });
    p.positionStamp = monoMs();
    if (mp.tracks) readUpNext(st, mp);
    else p.upNext.clear();
    if (p.playing() && before != "Playing") st.lastActive = p.bus;
}

}  // namespace

int64_t Player::positionAt(uint64_t nowMs) const {
    int64_t at = positionUs;
    if (playing() && nowMs > positionStamp) at += int64_t(double(nowMs - positionStamp) * 1000.0 * rate);
    return lengthUs > 0 ? std::min(at, lengthUs) : at;
}

void mprisMatches(BusState &st) {
    sd_bus_add_match(st.user, nullptr,
                     "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',"
                     "arg0namespace='org.mpris.MediaPlayer2'",
                     onOwner, &st);
    sd_bus_add_match(st.user, nullptr,
                     "type='signal',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path='/org/mpris/MediaPlayer2',"
                     "arg0='org.mpris.MediaPlayer2.Player'",
                     onChanged, &st);
    sd_bus_add_match(st.user, nullptr, "type='signal',interface='org.mpris.MediaPlayer2.Player',member='Seeked',path='/org/mpris/MediaPlayer2'",
                     onChanged, &st);
    sd_bus_add_match(st.user, nullptr,
                     "type='signal',interface='org.mpris.MediaPlayer2.TrackList',member='TrackListReplaced',path='/org/mpris/MediaPlayer2'",
                     onChanged, &st);
}

void mprisDiscover(BusState &st) {
    st.players.clear();
    st.mprisDiscovering = true;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    if (sd_bus_call_method(st.user, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames", &err, &reply, "") <
        0) {
        sd_bus_error_free(&err);
        return;
    }
    std::vector<std::string> found;
    if (sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
        const char *n = nullptr;
        while (sd_bus_message_read_basic(reply, 's', &n) > 0)
            if (n && !std::strncmp(n, kPrefix, std::strlen(kPrefix))) found.emplace_back(n);
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    for (const std::string &n : found) addPlayer(st, n, "");
}

void readMedia(BusState &st) {
    std::vector<std::string> started;
    for (const std::string &name : st.playersDirty) {
        if (auto it = st.players.find(name); it != st.players.end()) {
            const std::string before = it->second.p.status;
            readPlayer(st, it->second);
            if (!st.mprisDiscovering && it->second.p.playing() && before != "Playing")
                started.push_back(it->second.p.bus);
        }
    }
    st.playersDirty.clear();
    st.mprisDiscovering = false;
    if (st.audioFocus && !started.empty() && st.user && audioFocusEnabled()) {
        const std::string &winner = started.back();
        for (const auto &[name, other] : st.players) {
            if (other.p.bus == winner || other.p.instance == "playerctld") continue;
            if (other.p.playing() && other.p.canPause)
                sdbus::callAsync(st.user, other.p.bus.c_str(), kPath, kPlayer, "Pause", nullptr, nullptr);
        }
    }
    Media m;
    for (auto &[name, mp] : st.players) m.players.push_back(mp.p);
    // The last to start playing, while it's here; else one playing; else
    // the first.
    if (!st.players.count(st.lastActive)) {
        st.lastActive.clear();
        for (const Player &p : m.players)
            if (p.playing()) st.lastActive = p.bus;
        if (st.lastActive.empty() && !m.players.empty()) st.lastActive = m.players.front().bus;
    }
    m.active = st.lastActive;
    st.status.media = m;
}

void mprisCommand(BusState &st, const Command &c) {
    auto it = st.players.find(c.target);
    if (it == st.players.end() || !st.user) return;
    const Player &p = it->second.p;
    const char *bus = p.bus.c_str();
    switch (c.kind) {
    case Command::MediaPlayPause: sdbus::callAsync(st.user, bus, kPath, kPlayer, "PlayPause", nullptr, nullptr); break;
    case Command::MediaNext: sdbus::callAsync(st.user, bus, kPath, kPlayer, "Next", nullptr, nullptr); break;
    case Command::MediaPrevious: sdbus::callAsync(st.user, bus, kPath, kPlayer, "Previous", nullptr, nullptr); break;
    case Command::MediaSeek: {
        const int64_t to = int64_t(c.value * 1e6);
        if (!p.trackId.empty() && p.trackId != "/org/mpris/MediaPlayer2/TrackList/NoTrack") {
            const std::string track = p.trackId;
            sdbus::callAsync(st.user, bus, kPath, kPlayer, "SetPosition",
                             [&](sd_bus_message *m) { return sd_bus_message_append(m, "ox", track.c_str(), to); }, nullptr);
        } else {
            const int64_t by = to - p.positionAt(monoMs());
            sdbus::callAsync(st.user, bus, kPath, kPlayer, "Seek", [&](sd_bus_message *m) { return sd_bus_message_append(m, "x", by); },
                             nullptr);
        }
        break;
    }
    case Command::MediaGoTo: {
        const std::string track = c.text;
        if (track.empty() || track[0] != '/') break;
        sdbus::callAsync(st.user, bus, kPath, kTrackList, "GoTo", [&](sd_bus_message *m) { return sd_bus_message_append(m, "o", track.c_str()); },
                         nullptr);
        break;
    }
    default:
        break;
    }
}

}  // namespace stillwater::svc
