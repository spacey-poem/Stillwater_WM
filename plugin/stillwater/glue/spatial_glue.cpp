// Where windows are, for the part that has their sound follow them (parts/spatial_part.*).
// What the person chose is [Spatial] in TelemetryService.conf: speakers (on as shipped), headphones (off), strength, away, room, leftOut (app ids). It is written here
// only: by Settings > Sound (GET_SPATIAL, SET_SPATIAL, SPATIAL_APP), the media card's toggle and `msg plugin spatial [[speakers|headphones] on|off]`.
#include "interface.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/popouts/media_popout.hpp"
#endif
#include "util/json.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace stillwater::iface {

std::string besideCore(const std::string &name);     // cast_pick_glue.cpp
std::string canonicalPath(const std::string &p);

SpatialPart::Needs Interface::spatialNeeds() {
    SpatialPart::Needs n;
    n.program = [this] {
        if (!host.testInput()) return besideCore("stillwater-spatial");
        const char *e = std::getenv("STILLWATER_SPATIAL");  // a test's sessions have it only on a PipeWire of their own, never on this machine's
        return e && *e ? canonicalPath(e) : std::string();
    };
    n.windows = [this] {
        std::vector<sound::Win> out;
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && pidUsable(w.pid)) out.push_back({id, w.pid, {}, w.parent != 0 || ridesOwner(id), !gamePlaceReason(w).empty(), w.title, w.appId});
        return out;
    };
    n.place = [this](uint64_t id) -> std::optional<sound::Place> {
        const auto it = world.windows.find(id);
        if (it == world.windows.end() || !it->second.mapped() || it->second.minimized()) return std::nullopt;
        const Window &w = it->second;
        const int W = world.output.rect.w, H = world.output.rect.h;
        const ms_rect area = tileArea();
        if (const OutputInfo *o = w.output ? world.extraOutput(w.output) : nullptr)
            return sound::place({o->rect.x + w.rect.x, o->rect.y + w.rect.y, w.rect.w, w.rect.h}, area, W, H, false);
        if (pips_.count(id)) return sound::place(pipRectNow(w), area, W, H, true);  // on the screen itself: the video player, floating windows
        return sound::place(onScreen(w.workspace, w.rect), area, W, H, true);
    };
    return n;
}

// A player's window: its process's, among several (a browser's web apps) the one whose title has what it plays, by the same rule as
// the sound's. `sure`: 0 rather than the first of several.
uint64_t Interface::playerWindow(uint32_t pid, const std::string &title, const std::string &artist, bool sure) const {
    if (!pid) return 0;
    std::vector<sound::Win> wins;
    std::vector<uint64_t> among;
    for (const auto &[id, w] : world.windows)
        if (w.mapped() && w.pid == pid && !w.parent && !ridesOwner(id)) wins.push_back({id, pid, {}, false, false, w.title}), among.push_back(id);
    if (among.size() == 1) return among[0];
    const uint64_t one = sound::titled(wins, among, title, artist);
    return one || sure || among.empty() ? one : among[0];
}

void Interface::spatialPrefsLoad() {
    const std::string conf = qs::shellConfPath();
    auto get = [&](const char *key) { return qs::rawValue(conf, "Spatial", key).value_or(""); };
    auto num = [&](const char *key, int none, int most) {
        const std::string v = get(key);
        return v.empty() ? none : std::clamp(std::atoi(v.c_str()), 0, most);
    };
    SpatialPart::Prefs p;
    p.speakers = get("speakers") != "false", p.headphones = get("headphones") == "true", p.room = num("room", p.room, 100);
    p.strength = num("strength", p.strength, 100), p.away = num("away", p.away, 20);
    for (const std::string &app : qs::parseList(get("leftOut")))
        if (!app.empty()) p.out.insert(app);
    if (p == spatial_.prefs()) return;
    spatial_.setPrefs(p);
    skiaBarSync();  // the media card's toggle
}

bool Interface::spatialSave(const std::string &key, const std::string &raw) {
    const bool ok = qs::setRaw(qs::shellConfPath(), "Spatial", key, raw);
    spatialPrefsLoad();
    return ok;
}

bool Interface::spatialApp(const std::string &app, bool follows) {
    std::set<std::string> out = spatial_.prefs().out;
    if (app.empty() || app.size() > 256 || (!follows && out.size() >= 200)) return false;
    if (!(follows ? out.erase(app) != 0 : out.insert(app).second)) return true;
    return spatialSave("leftOut", qs::escapeList({out.begin(), out.end()}));
}

#ifdef MYSHELL_HAVE_SKIA
// Whether what a player plays follows its window, for its card. The app it is, "": not known.
std::string Interface::spatialPlayer(const svc::Player &p, ui::PopoutPlayer &card) const {
    using F = ui::PopoutPlayer::Follow;
    card.follow = F::None;
    if (!spatial_.follows() || !spatial_.installed()) return {};
    const auto w = world.windows.find(playerWindow(p.pid, p.title, p.artist, true));
    if (w == world.windows.end() || w->second.appId.empty()) return card.follow = F::Cant, card.followNote = spatial_.background(p.pid) ? "Plays in the background" : "Can't tell which window plays this", std::string();
    if (spatial_.prefs().out.count(w->second.appId)) card.follow = F::Off, card.followNote = "Doesn't follow its window";
    else card.follow = F::On, card.followNote = "Follows its window";
    return w->second.appId;
}

void Interface::spatialPlayerToggle(const std::string &bus) {
    for (const svc::Player &p : uiStatus_.media.players) {
        if (p.bus != bus) continue;
        ui::PopoutPlayer card;
        const std::string app = spatialPlayer(p, card);
        if (card.follow != ui::PopoutPlayer::Follow::Cant) spatialApp(app, card.follow == ui::PopoutPlayer::Follow::Off);
        return;
    }
}

#endif

// GET_SPATIAL | SET_SPATIAL speakers|headphones|strength|away|room <number> | SPATIAL_APP 0|1 <app id>: each answered with
// EVENT:SPATIAL_INFO {speakers, headphones, strength, away, room, installed, onHeadphones, follows, fault, apps: [{id, name, note, out, playing}]}
// (onHeadphones: they are in use; follows: on what is in use; fault: why not on headphones)
bool Interface::spatialSettings(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd == "SET_SPATIAL") {
        std::string key;
        int v = 0;
        if (!(args >> key >> v)) return true;
        if (key == "speakers" || key == "headphones") spatialSave(key, v ? "true" : "false");
        else if (key == "strength" || key == "room") spatialSave(key, std::to_string(std::clamp(v, 0, 100)));
        else if (key == "away") spatialSave(key, std::to_string(std::clamp(v, 0, 20)));
    } else if (cmd == "SPATIAL_APP") {
        int follows = 0;
        std::string app;
        if (args >> follows && std::getline(args >> std::ws, app)) spatialApp(app, follows != 0);
    } else if (cmd != "GET_SPATIAL") {
        return false;
    }
    const SpatialPart::Prefs &p = spatial_.prefs();
    std::ostringstream o;
    o << "EVENT:SPATIAL_INFO {\"speakers\":" << (p.speakers ? "true" : "false") << ",\"headphones\":" << (p.headphones ? "true" : "false") << ",\"room\":" << p.room << ",\"follows\":" << (spatial_.follows() ? "true" : "false")
      << ",\"fault\":" << json::quote(spatial_.fault()) << ",\"strength\":" << p.strength << ",\"away\":" << p.away << ",\"installed\":" << (spatial_.installed() ? "true" : "false")
      << ",\"onHeadphones\":" << (spatial_.headphones() ? "true" : "false") << ",\"apps\":[";
    std::set<std::string> out = p.out;
    bool first = true;
    auto app = [&](const SpatialPart::App &a, bool taken, bool playing) {
        o << (first ? "" : ",") << "{\"id\":" << json::quote(a.id) << ",\"name\":" << json::quote(a.name) << ",\"note\":" << json::quote(a.note) << ",\"out\":" << (taken ? "true" : "false")
          << ",\"playing\":" << (playing ? "true" : "false") << '}';
        first = false;
    };
    if (spatial_.follows())
        for (const SpatialPart::App &a : spatial_.apps()) app(a, out.erase(a.id) != 0, true);
    for (const std::string &id : out) app({id, id, {}}, true, false);
    o << "]}";
    reply(conn, o.str());
    return true;
}

std::string Interface::spatialCommand(std::string_view arg) {
    const size_t space = arg.find(' ');
    const std::string_view which = space == arg.npos ? std::string_view() : arg.substr(0, space), to = space == arg.npos ? arg : arg.substr(space + 1);
    if ((to == "on" || to == "off") && (which.empty() || which == "speakers" || which == "headphones")) {
        for (const char *key : {"speakers", "headphones"})
            if ((which.empty() || which == key) && !spatialSave(key, to == "on" ? "true" : "false")) return "can't write the setting";
    } else if (!arg.empty()) {
        return "spatial [[speakers|headphones] on|off]";
    }
    return spatial_.status();
}

}  // namespace stillwater::iface
