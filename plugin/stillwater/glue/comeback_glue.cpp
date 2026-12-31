// The windows' places over a new core (docs/split-plan.md, section 18; parts/comeback.hpp has the model):
//  - every stash says which window is whose and where (comebackSave);
//  - a stash that begins with "again" is from an interface on a core that is gone: the relay says so. Of it only what is no
//    window's, no handle's and no permission is taken (comebackLine, called for each line by restore());
//  - a window that opens then and is one of those goes where it was, into its very tile (comebackPlace, from placeNewWindow);
//  - programs that ended with the old core are named on a card, with Open again. Not by themselves: one of them may be what
//    brought the core down.

#include "interface.hpp"
#include "services/launcher.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace launcher = svc::launcher;

namespace {
constexpr uint32_t kCardMs = 5000;  // for programs that connect again by themselves

// It goes on where it was only if told to; others (VS Code) do anyway.
std::string restoring(const svc::AppEntry &app) {
    if (app.exec.find("--app-id") != std::string::npos || app.exec.find("--app=") != std::string::npos) return {};
    std::string id = app.key();
    for (char &c : id) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char *k : {"chrome", "chromium", "brave", "vivaldi", "microsoft-edge"})
        if (id.find(k) != std::string::npos) return " --restore-last-session";
    return {};
}

uint32_t parentOf(uint32_t pid) {
    std::ifstream in("/proc/" + std::to_string(pid) + "/status");
    for (std::string l; std::getline(in, l);)
        if (l.rfind("PPid:", 0) == 0) return uint32_t(std::strtoul(l.c_str() + 5, nullptr, 10));
    return 0;
}

// The scope of a window's process and of those that started it: a Chromium moves itself out of its launch's.
std::vector<std::string> scopesOf(uint32_t pid) {
    std::vector<std::string> out;
    for (int up = 0; pid > 1 && up < 8; ++up, pid = parentOf(pid)) {
        const std::string s = launcher::appScopeOf(pid);
        if (s.empty()) break;
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    }
    return out;
}

// How many processes of each app scope there are.
std::map<std::string, int> scopesNow() {
    std::map<std::string, int> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec))
        if (const uint32_t pid = uint32_t(std::strtoul(it->path().filename().c_str(), nullptr, 10)))
            if (const std::string s = launcher::appScopeOf(pid); !s.empty()) ++out[s];
    return out;
}
}  // namespace

void Interface::comebackSave(std::ostream &o) const {
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped()) continue;
        ProcOf &p = procStarts_[id];
        if (p.pid != w.pid || !p.start) p = {w.pid, Comeback::procStart(w.pid), scopesOf(w.pid)};
        Comeback::Was s;
        s.id = id, s.pid = w.pid, s.start = p.start, s.scopes = p.scopes, s.minimized = w.minimized(), s.floating = w.floating(), s.app = w.appId, s.title = w.title;
        if (const auto r = restorePoints_.find(id); w.minimized() && r != restorePoints_.end()) s.ws = r->second.ws, s.fixed = r->second.fixed;
        else if (const auto m = maximizeOrigins_.find(id); m != maximizeOrigins_.end() && (m->second.fixed || !m->second.gone))
            s.ws = m->second.ws ? m->second.ws : w.workspace, s.fixed = m->second.fixed;  // where it goes back to: maximized again, it moves by itself
        else s.ws = w.workspace, s.fixed = fixedOf(w.workspace);
        if (s.fixed == kAgentFixed) {  // no agent there after that: where it was, else a place of its own
            const auto p = agentFrom_.find(id);
            s.fixed = p != agentFrom_.end() ? p->second.fixed : 0;
            if (p != agentFrom_.end() && !p->second.gone) s.ws = p->second.ws;
        }
        if (const OutputInfo *out = w.output ? world.extraOutput(w.output) : nullptr) s.output = out->name;
        Comeback::save(o, s);
    }
    std::erase_if(procStarts_, [&](const auto &p) { return !world.windows.count(p.first); });
    const Window *f = world.focused();
    o << "was-active\t" << world.workspaces.active << ' ' << fixedOf(world.workspaces.active) << ' ' << (f ? f->id : 0) << '\n';
}

// True: restore() is to leave it alone.
bool Interface::comebackLine(const std::string &kind, std::istream &in) {
    if (kind == "again") return comebackOn_ = true;
    if (kind == "crash") return std::getline(in, crash_), true;
    if (!comebackOn_) return kind == "was" || kind == "was-active" || kind == "was-scope";  // (the core has the windows still)
    if (comeback_.line(kind, in)) return true;
    // Settings and looks, what the person picked for this session, and the components, whose processes went on.
    static constexpr std::string_view keep[] = {"ui-dark", "status", "splash", "hitbox-off", "glass", "look", "rules-applied", "rule",
                                                "lens", "capture-apps", "capture-app", "component", "osk"};
    return std::find(std::begin(keep), std::end(keep), kind) == std::end(keep);
}

void Interface::comebackStart() {
    if (!comebackOn_ && !crash_.empty()) comebackTimer_ = host.timerStart(kCardMs, false);  // (no window was kept)
    if (!comebackOn_) return;
    host.info("comeback: a new core; " + std::to_string(comeback_.all().size()) + " windows were open");
    for (auto &[name, c] : components_) c.givenUp = false;
    if (comeback_.on() || !crash_.empty()) comebackTimer_ = host.timerStart(kCardMs, false);
}

// Before anything else is made of a window.
void Interface::comebackWindow(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) comebackTile_.erase(w.id), comebackDue_.erase(w.id);
    if (!comeback_.on() || what == MS_REMOVED) return;
    comebackMoving(w);
    const Comeback::Was *was = comeback_.of(w.id);
    if (!was && !w.mapped()) {
        was = comeback_.claim(w.id, w.pid, Comeback::procStart(w.pid), w.appId, w.title);
        if (!was) return;
        host.info("comeback: window " + std::to_string(w.id) + " (" + w.appId + ") is " + std::to_string(was->id) + " of before");
        if (const auto f = comeback_.floats.find(was->id); f != comeback_.floats.end()) {
            floatUser_.insert(w.id);
            if (f->second.w > 0 && f->second.h > 0) pipRects_[w.id] = f->second;
        }
        if (const auto t = comeback_.onTop.find(was->id); t != comeback_.onTop.end()) onTopSeen_[w.id] = t->second;
        if (const auto r = comeback_.frees.find(was->id); r != comeback_.frees.end()) freeRects_[w.id] = r->second;
        comebackDue_.insert(w.id);
        // Its name came only after the window: it was given a place like any other's.
        if (const uint32_t ws = tiledWorkspaceOf(w.id); what != MS_ADDED && ws != kNoWorkspace && tiles(w)) {
            tiles_[ws].remove(w.id);
            layoutWorkspace(ws);
            if (!comebackPlace(w)) tiles_[ws].addWindow(w.id), layoutWorkspace(ws);
        }
    }
    if (was && w.mapped() && comebackDue_.erase(w.id)) {
        if (was->minimized) host.setMinimized(w.id, true);
        else if (was->id == comeback_.focused) host.activate(w.id);
    }
}

// A new window that is one of those: where it was. False: as any other.
bool Interface::comebackPlace(const Window &w) {
    const Comeback::Was *was = comeback_.of(w.id);
    if (!was || was->floating || gameTakes(w)) return false;
    wsAssignedChecked_.insert(w.id);
    if (!was->output.empty()) {
        const auto o = std::find_if(world.outputs.begin(), world.outputs.end(), [&](const OutputInfo &i) { return !i.primary && i.name == was->output; });
        if (o == world.outputs.end()) return false;
        const tiling::Lanes as = comeback_.lanes(*was, [&](uint64_t id) { return outputOf(id) == o->id; });
        if (!moveToOutput(w.id, o->id, &as)) return false;
        takeLaunch(w);  // (its launch's placement is used up)
        return true;
    }
    if (!was->ws) return false;
    uint32_t at = kNoWorkspace;
    if (was->fixed) {
        at = ensureFixed(was->fixed);
    } else {
        // The strip's workspaces in their old order, each made as its first window comes.
        syncWorkspaceUids();
        const auto index = [&](uint64_t uid) {
            const auto it = std::find(wsUids_.begin(), wsUids_.end(), uid);
            return it == wsUids_.end() ? kNoWorkspace : uint32_t(it - wsUids_.begin());
        };
        uint32_t after = 0;
        for (const auto &[old, uid] : comebackWs_) {
            const uint32_t i = index(uid);
            if (i == kNoWorkspace) continue;
            if (old == was->ws) at = i;
            else if (old < was->ws) after = std::max(after, i);
        }
        if (at == kNoWorkspace) {
            at = after + 1;
            if (!insertWorkspace(at)) return false;
            tiles_[at].setFloats(freeMode() && comeback_.floating.count(was->ws));
            comebackWs_[was->ws] = workspaceUid(at);
        }
    }
    if (at == kNoWorkspace) return false;
    takeLaunch(w);
    TileTree &t = tileTree(at);
    const tiling::Lanes as = comeback_.lanes(*was, [&](uint64_t id) { return t.contains(id); });
    const bool took = t.take(w.id, as);
    if (!took) t.addWindow(w.id);
    host.info("comeback: window " + std::to_string(w.id) + " to workspace " + std::to_string(at) + (took ? ", in its tile: " : ", as there is room: ") + t.text());
    host.moveToWorkspace(w.id, at);
    comebackTile_[w.id] = {workspaceUid(at), std::chrono::steady_clock::now() + std::chrono::seconds(3)};
    comebackMoving(w);
    const bool here = was->fixed ? was->fixed == comeback_.activeFixed : !comeback_.activeFixed && was->ws == comeback_.active;
    if (here && !std::exchange(comebackShown_, true)) host.activateWorkspace(at);
    layoutWorkspace(at, w.id);
    return true;
}

// What was on its way when it was placed still names the workspace it opened on: the tiling would take it out of its tree,
// and the cleanup take away the workspace it is going to, which looks empty. So until the core says it is there, that is
// what the world here says (not for long: it may be moved on).
void Interface::comebackMoving(const Window &w) {
    const auto due = comebackTile_.find(w.id);
    if (due == comebackTile_.end()) return;
    const auto [uid, until] = due->second;
    syncWorkspaceUids();
    const auto at = std::find(wsUids_.begin(), wsUids_.end(), uid);
    if (w.minimized() || w.output || at == wsUids_.end() || (wsSpliced_.empty() && workspaceUid(w.workspace) == uid) || std::chrono::steady_clock::now() > until) {
        comebackTile_.erase(due);
        return;
    }
    if (const auto it = world.windows.find(w.id); it != world.windows.end()) it->second.workspace = uint32_t(at - wsUids_.begin());
}

bool Interface::comebackTimer(ms_handle t) {
    if (!t || t != comebackTimer_) return false;
    comebackTimer_ = 0;
    const std::vector<std::string> gone = comeback_.ended();
    if (gone.empty() && crash_.empty()) return true;
    const auto cat = apps_ ? apps_->get() : nullptr;
    if (!notifyStore_ || !cat) {  // (not read yet)
        if (++comebackTries_ < 15) comebackTimer_ = host.timerStart(2000, false);
        else host.info(std::string("comeback: no card: ") + (cat ? "no notifications" : "no app list"));
        return true;
    }
    crashTell();
    if (gone.empty()) return true;
    std::vector<std::string> names;
    bool any = false;
    for (const std::string &app : gone) {
        const svc::AppEntry *e = cat->findLoose(app);
        any = any || (e && !e->exec.empty());
        const std::string name = e ? e->name : app;
        if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
    }
    std::string list;
    const size_t shown = names.size() > 5 ? 4 : names.size();
    for (size_t i = 0; i < shown; ++i) list += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    if (shown < names.size()) list += " and " + std::to_string(names.size() - shown) + " more";
    std::vector<svc::NoteAction> actions;
    if (any) actions.push_back({"open-again", "Open again"});
    comebackNote_ = notifyLocal("Stillwater", names.size() == 1 ? "An app closed" : "Some apps closed", "The display stopped and started again. " + list + " closed with it.",
                                "dialog-information", std::move(actions));
    host.info("comeback: ended: " + list);
    return true;
}

// What the last core wrote down as it went (crates/compositor/src/crash.rs). Who it was serving is a hint and is told as one.
void Interface::crashTell() {
    if (crash_.empty()) return;
    std::vector<std::string> f;
    std::istringstream in(std::exchange(crash_, {}));
    for (std::string w; std::getline(in, w, '\t');) f.push_back(w);
    f.resize(6);
    const std::string &reason = f[0], &name = f[3], &request = f[4], &at = f[5];
    const uint32_t pid = uint32_t(std::strtoul(f[1].c_str(), nullptr, 10));
    std::string who;
    if (pid) {
        const auto cat = apps_ ? apps_->get() : nullptr;
        for (const Comeback::Was &w : comeback_.all())
            if (w.pid == pid && !w.app.empty()) {
                const svc::AppEntry *e = cat ? cat->findLoose(w.app) : nullptr;
                who = e ? e->name : w.app;
                break;
            }
        if (who.empty()) who = name.rfind("xwayland-sat", 0) == 0 ? "an X11 app" : name.empty() ? "an app that has ended" : name;
    }
    std::string body = reason == "hang" ? "It had stopped answering" : "It crashed";
    if (!who.empty()) body += " while handling a request from " + who + ". That app may have set it off, or was only next in line.";
    else if (f[2] == "else") body += " while handling a request from another person's app.";
    else if (at == "drawing") body += " while drawing the screen. No app was being served.";
    else if (at == "interface") body += " in Stillwater's own code. No app was being served.";
    else body += ". No app was being served.";
    host.info("comeback: the last core: " + reason + (who.empty() ? "" : ", serving " + who + " (" + name + " " + f[1] + ", " + request + ")") + (at.empty() ? "" : ", at " + at));
    notifyLocal("Stillwater", "The display crashed and started again", body + " Details are in the system log, under stillwater-display.", "dialog-warning");
}

bool Interface::comebackAct(uint32_t note, const std::string &key) {
    if (!note || note != comebackNote_ || key != "open-again") return false;
    comebackNote_ = 0;
    const auto cat = apps_ ? apps_->get() : nullptr;
    std::vector<std::string> opened;
    for (const std::string &app : comeback_.ended()) {
        const svc::AppEntry *e = cat ? cat->findLoose(app) : nullptr;
        if (!e || e->exec.empty()) continue;
        comeback_.reopening(app);
        if (std::find(opened.begin(), opened.end(), e->id) != opened.end()) continue;
        opened.push_back(e->id);
        launchApp(e->id, "", true, restoring(*e));
    }
    return true;
}

// LM Studio's server, say, keeps the graphics memory its model is in, and the next LM Studio knows nothing of it.
bool Interface::comebackClears(const svc::AppEntry &app, const std::string &placement, const std::string &more) {
    if (!comeback_.on() || app.shells) return false;  // (a job somebody left running in a terminal is theirs)
    const auto cat = apps_ ? apps_->get() : nullptr;
    if (!cat) return false;
    std::map<std::string, int> now;
    std::string units;
    int left = 0;
    std::vector<std::string> own;
    const auto scopes = comeback_.takeScopes([&](const Comeback::Was &w) {
        const svc::AppEntry *e = cat->findLoose(w.app);
        if (!e || e->id != app.id) return false;
        own.push_back("app-org.chromium.Chromium-" + std::to_string(w.pid) + ".scope");
        return true;
    });
    if (scopes.empty()) return false;
    now = scopesNow();
    for (const std::string &s : scopes) {
        // Its launch's, or the one it made for itself: not a terminal's it was typed into, nor another app's that opened it.
        if (!now.count(s) || (!launcher::isScopeOf(s, app.exec) && std::find(own.begin(), own.end(), s) == own.end())) continue;
        if (std::any_of(world.windows.begin(), world.windows.end(), [&](const auto &w) { return launcher::appScopeOf(w.second.pid) == s; })) continue;
        units += " " + launcher::shellQuote(s), left += now[s];
    }
    if (units.empty()) return false;
    host.info("comeback: " + app.id + " left " + std::to_string(left) + " processes running: stopping" + units);
    const ms_handle p = host.processSpawn("timeout 6 systemctl --user stop" + units + " || systemctl --user kill -s KILL" + units, "comeback-stop");
    if (!p) return false;
    comebackStops_[p] = {app.id, placement, more};
    return true;
}

bool Interface::comebackProcessExit(ms_handle p) {
    const auto it = comebackStops_.find(p);
    if (it == comebackStops_.end()) return false;
    const auto [id, placement, more] = it->second;
    comebackStops_.erase(it);
    launchApp(id, placement, true, more);
    return true;
}

std::string Interface::comebackMsg() const {
    if (!comebackOn_) return "this core is the session's first";
    std::string s = "a core before this one: " + std::to_string(comeback_.all().size()) + " windows";
    for (const Comeback::Was &w : comeback_.all())
        s += "\n" + std::to_string(w.id) + " " + (w.app.empty() ? "-" : w.app) + " ws " + std::to_string(w.ws) + (w.fixed ? " (" + std::to_string(w.fixed) + ")" : "") +
             (w.minimized ? " minimized" : "") + (w.now ? " is " + std::to_string(w.now) : " isn't back");
    for (const std::string &app : comeback_.ended()) s += "\nended: " + app;
    return s + (comebackNote_ ? "\ncard " + std::to_string(comebackNote_) : "");
}

}  // namespace stillwater::iface
