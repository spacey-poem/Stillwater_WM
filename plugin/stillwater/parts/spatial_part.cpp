#include "spatial_part.hpp"

#include "services/launcher.hpp"
#include "services/ui_service.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint32_t kSettleMs = 800;  // Chrome's player names a page that starts only a moment after its stream is there
constexpr uint32_t kEveryMs = 33;  // places are told this often at most; the program glides between them
constexpr uint32_t kSeldomMs = 300;  // of what the core tells it of by itself: only what to fall back on

uint32_t parentOf(uint32_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    std::getline(f, s);
    const size_t close = s.rfind(')');  // the name may hold spaces and parentheses
    return close == std::string::npos || close + 4 >= s.size() ? 0 : uint32_t(std::strtoul(s.c_str() + close + 4, nullptr, 10));
}
}  // namespace

const std::string &SpatialPart::scopeOf(uint32_t pid) {
    auto it = scopes_.find(pid);
    if (it == scopes_.end()) it = scopes_.emplace(pid, svc::launcher::appScopeOf(pid)).first;
    return it->second;
}

void SpatialPart::setPrefs(const Prefs &p) {
    if (p == prefs_) return;
    const bool other = p.engine != prefs_.engine;
    const bool turned = p.speakers != prefs_.speakers || p.headphones != prefs_.headphones;
    prefs_ = p;
    if (other) {
        engine_.clear(), engineNote_.clear(), fault_.clear();
        if (conn_) sayEngine();
    }
    if (turned) {
        failed_ = 0, retryMs_ = 0, fault_.clear();
        if (on()) rematch();
    }
    tell();
}

std::vector<SpatialPart::App> SpatialPart::apps() const {
    std::vector<App> out;
    for (const auto &[index, p] : playing_) {
        App a{p.id, p.app, {}};
        const sound::Match &m = p.item.match;
        if (p.left) a.note = p.state == "failed" ? "It couldn't be placed" : "You sent it to an output of its own";
        else if (m.window) a.note = "";
        else if (!m.among.empty()) a.note = std::to_string(m.among.size()) + " windows are open, and it doesn't say which one plays";
        else if (m.why == "a game") a.note = "A game places its own sounds";
        else if (m.why == "more than two channels") a.note = "Surround sound stays as it is";
        else a.note = p.item.stream.corked ? "It has no window open" : "Plays in the background: it has no window open";
        if (std::none_of(out.begin(), out.end(), [&](const App &o) { return o.id == a.id && (!a.id.empty() || (o.name == a.name && o.note == a.note)); })) out.push_back(std::move(a));
    }
    return out;
}

void SpatialPart::status(const svc::Audio &a, const svc::Media &m) {
    present_ = a.present;
    if (!present_) return;  // not known yet (just after a reload), or PipeWire went, and the program with it
    outKind_ = a.outKind;
    speakers_ = a.outKind != "headphones";
    std::map<uint32_t, Playing> now;
    bool changed = false;
    for (const svc::AudioStream &s : a.streams) {
        if (!s.node) continue;
        Playing p;
        if (auto it = playing_.find(s.index); it != playing_.end() && it->second.node == s.node && it->second.item.stream.pid == s.pid) {
            p = std::move(it->second);
            changed |= p.item.stream.channels != s.channels || p.item.stream.title != s.title || p.item.stream.corked != s.corked;
        } else {
            changed = true;
            p.node = s.node;
            sound::Stream &to = p.item.stream;
            to.pid = s.pid, to.scope = s.scope;
            // Only within its scope: above that is what started the app, not the app.
            for (uint32_t up = parentOf(s.pid); up > 1 && to.above.size() < 8 && svc::launcher::appScopeOf(up) == s.scope; up = parentOf(up)) to.above.push_back(up);
            if (auto h = had_.find(s.node); h != had_.end()) {
                p.item.match.window = h->second.first, to.own = h->second.second;
                p.told.emplace();  // the program has it: told again, or to let go
                p.told->away = -1;
                had_.erase(h);
            }
        }
        p.app = s.app;
        p.item.stream.channels = s.channels, p.item.stream.title = s.title, p.item.stream.corked = s.corked;
        now[s.index] = std::move(p);
    }
    playing_ = std::move(now);
    had_.clear();
    std::vector<sound::Player> players;
    for (const svc::Player &p : m.players) players.push_back({p.pid, p.title, p.artist, p.playing()});
    if (players != players_) players_ = std::move(players), changed = true;
    if (changed) settleAt_ = host_.timeMs() + kSettleMs;
    if (changed && on()) rematch();
    tell();
}

void SpatialPart::windowsChanged() {
    if (!on() || playing_.empty()) return;
    rematch();
    tell();
}

void SpatialPart::viewMoved() {
    if (on() && conn_) tell();
}

void SpatialPart::rematch() {
    std::vector<sound::Win> wins = needs_.windows();
    std::set<uint32_t> pids;
    for (sound::Win &w : wins) w.scope = scopeOf(w.pid), pids.insert(w.pid);
    std::erase_if(scopes_, [&](const auto &s) { return !pids.count(s.first); });
    if (settleAt_ && host_.timeMs() >= settleAt_) settleAt_ = 0;
    std::vector<sound::Item *> items;
    bool open = false;
    for (auto &[index, p] : playing_) {
        sound::Item &i = p.item;
        const bool pip = std::any_of(wins.begin(), wins.end(), [&](const sound::Win &w) { return w.pip && w.id == i.match.window; });
        i.hadPip = pip ? i.match.window : 0, i.had = pip || i.match.page ? i.match.page : i.match.window;
        items.push_back(&i);
    }
    sound::matchAll(items, wins, players_, !settleAt_);
    for (sound::Item *i : items) i->stream.own |= i->match.window && std::any_of(wins.begin(), wins.end(), [&](const sound::Win &w) { return w.id == i->match.window && w.pid == i->stream.pid; });
    for (auto &[index, p] : playing_) {
        auto w = std::find_if(wins.begin(), wins.end(), [&](const sound::Win &x) { return x.id == p.item.match.window; });
        if (w != wins.end() && w->pip)  // its page's app: Chrome's has no id at all
            w = std::find_if(wins.begin(), wins.end(), [&](const sound::Win &x) { return p.item.match.page ? x.id == p.item.match.page : x.pid == w->pid && !x.pip && !x.dialog; });
        p.id = w == wins.end() ? std::string() : w->app;
    }
    for (const sound::Item *i : items) open |= !i->match.among.empty();
    if (settleAt_ && open) later(uint32_t(settleAt_ - host_.timeMs()));  // (else nobody asks the players)
}

void SpatialPart::later(uint32_t ms) {
    if (!timer_) timer_ = host_.timerStart(ms, false);
}

void SpatialPart::sayEngine() { host_.sendLine(conn_, "EVENT:SPATIAL_ENGINE " + (prefs_.engine.empty() ? std::string("dev.stillwater.spatial") : prefs_.engine)); }

void SpatialPart::end() {
    if (!conn_ || ending_) return;
    host_.sendLine(conn_, "EVENT:SPATIAL_END");
    ending_ = true;
    for (auto &[index, p] : playing_) p.told.reset(), p.state.clear();
    live();
}

void SpatialPart::live() {
    if (!conn_ || !host_.canPlaceShare()) return;
    const spatial::Screen s = needs_.screen();
    uint32_t used = 0;
    for (auto &[index, p] : playing_) {
        const std::optional<Live> to = !ending_ && p.told && !p.told->plain && !p.told->minimized && !p.item.stream.corked && placed(p) ? needs_.live(p.item.match.window) : std::nullopt;
        if (!to) {
            if (p.slot >= 0) host_.sendLine(conn_, "EVENT:SPATIAL_LIVE " + std::to_string(p.node) + " -1 0"), p.slot = -1;
            continue;
        }
        const bool fresh = p.slot < 0;
        for (int i = 0; p.slot < 0 && i < int(MS_PLACES); ++i)
            if (!(slots_ >> i & 1)) p.slot = i, slots_ |= 1u << i;
        if (p.slot < 0) continue;
        used |= 1u << p.slot;
        if (!(s == screen_)) {
            screen_ = s;
            char line[128];
            std::snprintf(line, sizeof line, "EVENT:SPATIAL_SCREEN %.1f %.1f %.1f %.1f %.1f %.1f", double(s.x), double(s.y), double(s.w), double(s.h), double(s.width), double(s.height));
            host_.sendLine(conn_, line);
        }
        const auto same = [](const std::optional<ms_frect> &a, const std::optional<ms_frect> &b) {
            return a.has_value() == b.has_value() && (!a || (a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h));
        };
        if (fresh || to->item != p.live.item || !same(to->part, p.live.part)) host_.placeShare(conn_, uint32_t(p.slot), to->item, to->part ? &*to->part : nullptr);
        if (fresh || to->fades != p.live.fades) host_.sendLine(conn_, "EVENT:SPATIAL_LIVE " + std::to_string(p.node) + ' ' + std::to_string(p.slot) + (to->fades ? " 1" : " 0"));
        p.live = *to;
    }
    for (uint32_t i = 0; i < MS_PLACES; ++i)
        if ((slots_ & ~used) >> i & 1) host_.placeShare(conn_, i, 0);
    slots_ = used;
}

void SpatialPart::tell() {
    if (on() && !present_) return;
    if (!wanted()) return end();
    if (ending_) return;  // once it has ended: another
    const std::string mode = speakers_ ? "speakers" : "headphones";
    if (conn_ && mode != mode_) host_.sendLine(conn_, "EVENT:SPATIAL_MODE " + (mode_ = mode));  // before any place
    live();
    const uint64_t now = host_.timeMs();
    if (conn_ && now - toldMs_ < kEveryMs) return later(uint32_t(kEveryMs - (now - toldMs_)));
    uint32_t wait = 0;
    for (auto &[index, p] : playing_) {
        if (p.left) continue;
        // Its window went and it plays on (Music, closed): as the app made it, and still the program's, as letting go would be heard.
        const sound::Match &m = p.item.match;
        const bool windowless = p.told && !m.window && (m.why == sound::kNoWindow || !m.among.empty());
        if (!placed(p) && !windowless) {
            if (p.told && conn_) host_.sendLine(conn_, "EVENT:SPATIAL_FREE " + std::to_string(p.node)), p.told.reset(), toldMs_ = now;
            continue;
        }
        const std::optional<sound::Place> seen = windowless ? std::nullopt : needs_.place(m.window);
        if (!seen && !p.told) continue;  // not worth taking it over
        if (!conn_) {
            if (process_) return;  // on its way: hello()
            if (now < retryMs_) return later(uint32_t(retryMs_ - now));
            const std::string exe = needs_.program();
            if (exe.empty()) return;
            startedMs_ = now;
            process_ = host_.processSpawn("exec '" + exe + "'", "spatial");
            return;
        }
        const sound::Place to = seen ? *seen : sound::Place{.plain = true};
        if (p.told == to) continue;
        if (p.slot >= 0 && !to.plain && !to.minimized && now - p.toldMs < kSeldomMs) {
            wait = std::max(wait, uint32_t(kSeldomMs - (now - p.toldMs)));
            continue;
        }
        char line[128];
        if (to.minimized) std::snprintf(line, sizeof line, "EVENT:SPATIAL_MINIMIZED %u", p.node);
        else if (to.plain) std::snprintf(line, sizeof line, "EVENT:SPATIAL_PLAIN %u %.2f", p.node, double(to.away));
        else std::snprintf(line, sizeof line, "EVENT:SPATIAL %u %.4f %.4f %.4f %.4f %.3f", p.node, double(to.left), double(to.right), double(to.top), double(to.bottom), double(to.away));
        host_.sendLine(conn_, line);
        p.told = to, toldMs_ = p.toldMs = now;
    }
    live();
    if (wait) later(wait);
}

bool SpatialPart::background(uint32_t pid) const {
    return std::any_of(playing_.begin(), playing_.end(), [&](const auto &p) { return pid && p.second.item.stream.pid == pid && p.second.item.match.why == sound::kNoWindow; });
}

bool SpatialPart::hello(ms_handle conn, const std::string &exe, bool verified) {
    if (!verified || exe.empty() || exe != needs_.program() || (conn_ && conn_ != conn)) return false;
    conn_ = conn;
    ending_ = false;
    toldMs_ = 0, mode_.clear();
    sayEngine();
    tell();
    return true;
}

void SpatialPart::closed(ms_handle conn) {
    if (conn != conn_) return;
    conn_ = 0, slots_ = 0, screen_ = {};
    for (auto &[index, p] : playing_) p.told.reset(), p.state.clear(), p.slot = -1;
}

bool SpatialPart::said(ms_handle conn, const std::string &cmd, std::istream &args) {
    if (cmd == "SPATIAL_PHONES") {
        std::string why;
        std::getline(args >> std::ws, why);
        if (conn == conn_ && why == "ok" && !fault_.empty()) fault_.clear(), tell();  // (another engine, or an update of it)
        else if (conn == conn_ && why != "ok") {
            fault_ = why.empty() ? "it can't be done" : why.substr(0, 200);
            host_.warn("spatial: not on headphones: " + fault_);
            tell();
        }
        return true;
    }
    if (cmd == "SPATIAL_ENGINE") {
        std::string id, why;
        args >> id, std::getline(args >> std::ws, why);
        if (conn == conn_) engine_ = id.substr(0, 200), engineNote_ = why.substr(0, 300);
        if (conn == conn_ && !why.empty()) host_.warn("spatial: the engine chosen isn't used: " + engineNote_);
        return true;
    }
    if (cmd != "SPATIAL_STATE") return false;
    uint32_t node = 0;
    std::string what;
    if (conn != conn_ || !(args >> node >> what)) return true;
    for (auto &[index, p] : playing_) {
        if (p.node != node) continue;
        p.state = what == "placed" || what == "free" || what == "taken" || what == "gone" ? what : "failed";
        // "free" also follows "taken", once its sink is gone.
        if (what == "taken" || what == "failed") p.left = true, p.told.reset();
        else if (p.left) p.state = "taken";
    }
    return true;
}

bool SpatialPart::processExit(ms_handle process) {
    if (!process || process != process_) return false;
    process_ = 0;
    closed(conn_);
    const uint64_t now = host_.timeMs();
    if (ending_) failed_ = 0, retryMs_ = 0;
    else {
        if (now - startedMs_ > 60'000) failed_ = 0;
        retryMs_ = now + (1000u << std::min(failed_++, 6));  // 1 s .. a minute
        host_.warn("spatial: stillwater-spatial ended by itself; again in " + std::to_string((retryMs_ - now) / 1000) + " s");
    }
    ending_ = false;
    tell();
    return true;
}

bool SpatialPart::timer(ms_handle t) {
    if (!t || t != timer_) return false;
    timer_ = 0;
    if (on() && settleAt_) rematch();
    tell();
    return true;
}

void SpatialPart::stash(std::ostream &o) const {
    if (process_) o << "spatial\tprocess " << process_ << ' ' << ending_ << '\n';
    for (const auto &[index, p] : playing_)
        if (p.told) o << "spatial\ton " << p.node << ' ' << p.item.match.window << ' ' << p.item.stream.own << '\n';
}

void SpatialPart::restore(std::istream &in) {
    std::string what;
    in >> what;
    if (what == "process") in >> process_ >> ending_;
    uint32_t node = 0;
    uint64_t win = 0;
    if (what != "on" || !(in >> node >> win)) return;
    bool own = false;
    in >> own;  // (an older version's stash has none)
    had_[node] = {win, own};
}

std::string SpatialPart::status() const {
    std::ostringstream o;
    o << (wanted() ? "on" : "off") << " output=" << (present_ ? outKind_ : "none") << " speakers=" << (prefs_.speakers ? "on" : "off") << " headphones=" << (prefs_.headphones ? "on" : "off") << (fault_.empty() ? "" : " (" + fault_ + ")") << " engine=" << (engine_.empty() ? "?" : engine_) << (engineNote_.empty() ? "" : " (" + engineNote_ + ")") << " program="
      << (conn_ ? ending_ ? "ending" : "running" : process_ ? "starting" : "no") << '\n';
    for (const auto &[index, p] : playing_) {
        o << p.app << " node=" << p.node << " pid=" << p.item.stream.pid << " window=" << p.item.match.window << " (" << p.item.match.why << ')';
        if (p.told) o << " at " << p.told->left << ' ' << p.told->right << " up " << p.told->bottom << ' ' << p.told->top << " away " << p.told->away << (p.told->plain ? " as it is" : p.told->minimized ? " minimized" : "");
        if (p.slot >= 0) o << " live";
        if (!p.state.empty()) o << ' ' << p.state;
        if (prefs_.out.count(p.id)) o << " taken out";
        o << '\n';
    }
    return o.str();
}

}  // namespace stillwater::iface
