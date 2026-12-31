// The web agent in more than one window (docs/web-agent.md "More than one window"): for a task that has an app of the person's own.
//
//   {"act":"windows"}                          which windows are open that it could have -> {"windows":[{"id":"w1","app":...,"yours":b,"now":b,"title":...}]}
//   {"act":"switch","id":"w2"}                 to that one: what it shows
//   {"act":"launch","text":"Calculator"}       to that app's window, or a new one; a browser with "url", the address it begins at
//   {"act":"close","id":"w2"}                  close one it has -> "closed":true, or it is still there (it may ask something)
//
//   - One at a time: what it sees and touches is the window it is in. That is on its workspace under the sheet; the one it leaves goes back to its place.
//   - A window it wasn't given is the person's to give, on a card each: which one, and that what it reads in one it can use in the other. No is no for the task.
//   - The list has apps' names only; a title is told once the window is given. What it can't have (webagent::fitOf, hidden from captures, private windows) isn't on it.
//   - It closes what it opened itself; anything else is asked about. Never the last one: that is the person's to close.
//   - A browser window the person has open is given as the page in front in it (webAgentPageOnly), and never closed: it has their other tabs.

#include "glue/web_agent_session.hpp"
#include "interface.hpp"
#include "services/launcher.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint64_t kOpenMs = 30000;
constexpr size_t kMostListed = 24;

AgentApp *had(WebAgent &a, uint64_t win) {
    if (!win) return nullptr;
    if (a.own == win) return &a;
    const auto g = std::find_if(a.given.begin(), a.given.end(), [&](const AgentApp &g) { return g.own == win; });
    return g != a.given.end() ? &*g : nullptr;
}
}  // namespace

bool Interface::webAgentGivable(const Window &w) {
    return w.mapped() && !w.parent && !w.captureHidden() && !pips_.count(w.id) && (webAgentCan(w) || webAgentTab(w));
}

void Interface::webAgentList() {
    WebAgent &a = *webAgent_;
    std::vector<uint64_t> its;
    const auto take = [&](uint64_t id) {
        const auto w = world.windows.find(id);
        if (w != world.windows.end() && its.size() < kMostListed && std::find(its.begin(), its.end(), id) == its.end() && (had(a, id) || webAgentGivable(w->second))) its.push_back(id);
    };
    for (uint64_t id : focusOrder_) take(id);
    for (const auto &[id, w] : world.windows) take(id);
    const auto cat = apps_ ? apps_->get() : nullptr;
    std::ostringstream o;
    const char *sep = "";
    for (uint64_t id : its) {
        const Window &w = world.windows.at(id);
        auto n = std::find(a.named.begin(), a.named.end(), id);
        if (n == a.named.end()) n = a.named.insert(a.named.end(), id);
        const AgentApp *g = had(a, id);
        const svc::AppEntry *e = !g && cat ? cat->findLoose(w.appId) : nullptr;
        o << std::exchange(sep, ",") << "{\"id\":\"w" << n - a.named.begin() + 1 << "\",\"app\":" << json::quote(webagent::plainLine(g ? g->appName : e ? e->name : w.appId, 60)) << ",\"yours\":" << (g ? "true" : "false");
        if (id == a.own) o << ",\"now\":true";
        if (g && !w.captureHidden()) o << ",\"title\":" << json::quote(webagent::plainLine(w.title, 120));
        o << '}';
    }
    a.stage = WebAgent::Idle;
    webAgentPill();
    reply(a.conn, "EVENT:WEB_AGENT_DID " + std::to_string(a.n) + " {\"windows\":[" + o.str() + "]}");
}

// The acts about which window. `agreed`: the person said yes to the card (askKey says to what).
void Interface::webAgentMove(bool agreed) {
    WebAgent &a = *webAgent_;
    const Act &act = a.act;
    if (host.sessionLocked()) return webAgentRefuse("the screen is locked");
    if (overlay_ && overlay_->modalUp()) return webAgentRefuse("a question for the person is on the screen");
    if (a.app.empty()) return webAgentRefuse("this task has one browser window and nothing else");
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    const auto cat = apps_->get();
    if (!cat) return webAgentRefuse("the apps aren't known yet");
    if (act.what == Act::Windows) return webAgentList();

    // Which window, or which app without one.
    uint64_t win = 0;
    const svc::AppEntry *app = nullptr;
    if (act.what == Act::Launch) {
        std::vector<webagent::Named> names;
        std::vector<const svc::AppEntry *> of;
        for (const svc::AppEntry &e : cat->apps) {
            if (e.exec.empty() || webagent::fitOf(e.id, e.name, e.categories, e.type, e.shells) == webagent::Fit::No) continue;
            names.push_back({e.name, e.genericName}), of.push_back(&e);
        }
        std::string why;
        int n = webagent::appNamed(names, act.text, why);
        // An address with a browser it can't have, or none by that name: the one it can (the card says which).
        for (const bool google : {true, false})
            for (size_t i = 0; n < 0 && !act.url.empty() && i < of.size(); ++i)
                if (webagent::fitOf(of[i]->id, of[i]->name, of[i]->categories, of[i]->type, of[i]->shells) == webagent::Fit::Browser && (!google || webagent::googleChrome(of[i]->id))) n = int(i);
        if (n < 0) return webAgentRefuse(why);
        app = of[size_t(n)];
        const bool chrome = webagent::fitOf(app->id, app->name, app->categories, app->type, app->shells) == webagent::Fit::Browser;
        if (chrome && !(host.testInput() ? webagent::startUrl(act.url) : webagent::publicUrl(act.url))) return webAgentRefuse("a browser needs url, the public https address to begin at");
        if (!chrome) {  // the window it has open: one it was given, else the last used
            bool hidden = false;
            const auto look = [&](uint64_t id) {
                const auto w = world.windows.find(id);
                if (win || w == world.windows.end() || !w->second.mapped() || w->second.parent || cat->findLoose(w->second.appId) != app) return;
                if (w->second.captureHidden()) hidden = true;
                else win = id;
            };
            if (a.app == app->id) look(a.own);
            for (const AgentApp &g : a.given)
                if (g.app == app->id) look(g.own);
            for (uint64_t id : focusOrder_) look(id);
            for (const auto &[id, w] : world.windows) look(id);
            if (!win && hidden) return webAgentRefuse("the person has hidden its window from screen capture");
        }
    } else {
        win = act.win >= 1 && size_t(act.win) <= a.named.size() ? a.named[size_t(act.win) - 1] : 0;
        if (!win || !world.windows.count(win)) return webAgentRefuse("w" + std::to_string(act.win) + " isn't open: the act windows lists those that are");
    }
    AgentApp *const its = had(a, win);

    if (act.what == Act::Close) {
        if (!its) return webAgentRefuse("that window isn't yours to close");
        if (its->full) return webAgentRefuse("the person has other tabs in that window: it stays");
        if (std::none_of(a.given.begin(), a.given.end(), [&](const AgentApp &g) { return world.windows.count(g.own) != 0; })) return webAgentRefuse("it is the only window you have: leave it to the person");
        const std::string name = its->appName;
        if (!its->opened && !agreed) {
            a.askKey = "close " + std::to_string(win);
            a.allowed = "close " + name;
            ui::NoticeSpec spec;
            spec.icon = "travel_explore";
            spec.title = "Let the agent close " + name + "?";
            spec.body = "The window: " + webagent::plainLine(world.windows.at(win).title, 100) + "\nIt was open before the agent came. What isn't saved in it may be lost.\n\nIts task: \"" + webagent::plainLine(a.task, 160) + "\"";
            spec.buttons = {{"allow", "Allow once"}, {"deny", "Don't allow"}};
            return webAgentCard(std::move(spec));
        }
        if (!its->opened && a.askKey != "close " + std::to_string(win)) return webAgentRefuse("that isn't what the person said yes to");
        a.closing = win;
        a.step = "Closing " + name;
        a.stage = WebAgent::Settling;
        a.actMs = a.quietMs = host.timeMs();
        a.minMs = 800, a.quietFor = 300, a.maxMs = 4000;
        host.close(win);
        host.info("web agent: closes window " + std::to_string(win));
        if (a.timer) host.timerCancel(a.timer);
        a.timer = host.timerStart(50, false);
        return webAgentPill();
    }

    if (its == &a) {  // it is there
        a.act = {}, a.act.see = act.see;
        return webAgentRun(false);
    }
    if (its) {
        AgentApp next = *its;
        std::erase_if(a.given, [&](const AgentApp &g) { return g.own == win; });
        const std::string step = "Going to " + next.appName;
        return webAgentGo(std::move(next), step);
    }
    // One it wasn't given.
    if (win) {
        const Window &w = world.windows.at(win);
        if (w.captureHidden()) return webAgentRefuse("the person has hidden this window from screen capture");
        app = cat->findLoose(w.appId);
        if (!app || !webAgentGivable(w)) return webAgentRefuse("you aren't given that window");
    }
    const std::string key = win ? "window " + std::to_string(win) : "app " + app->id + " " + act.url;
    const std::string whose = win ? key : "app " + app->id;  // (another address is no other question)
    if (a.turnedDown.count(whose)) return webAgentRefuse("the person said no to " + app->name + " before");
    const std::string name = webagent::plainLine(app->name, 60);
    const bool full = win && webAgentTab(world.windows.at(win));
    const bool chrome = !act.url.empty() && !win && webagent::fitOf(app->id, app->name, app->categories, app->type, app->shells) == webagent::Fit::Browser;
    if (!agreed) {
        a.askKey = key, a.askWhose = whose;
        a.allowed = "use " + name;
        ui::NoticeSpec spec;
        spec.icon = "travel_explore";
        spec.title = "Let the agent use " + name + " too?";
        const std::string title = win ? webagent::plainLine(world.windows.at(win).title, 100) : "";
        spec.body = "Its task: \"" + webagent::plainLine(a.task, 160) + "\"\n\nIt is in " + a.appName + " and asks for " +
                    (full     ? "the page in front in it: \"" + title + "\", not your other tabs (whether it is a private window can't be told)"
                     : win    ? "a window that is open" + (title.empty() ? "" : ": \"" + title + "\"")
                     : chrome ? "a new window, signed in as you, at " + act.url
                              : "a new window of " + name) +
                    ".\n\nIt would read" + (a.pictures ? ", see" : "") + " and use that one too, and can write in one what it read in the other. What is in it goes to " + a.model + ".";
        spec.buttons = {{"allow", "Allow"}, {"deny", "Don't allow"}};
        return webAgentCard(std::move(spec));
    }
    if (key != a.askKey) return webAgentRefuse("that isn't what the person said yes to");
    AgentApp next;
    next.app = app->id, next.appName = name, next.chrome = chrome || full, next.full = full;
    next.follow = !next.chrome && app->type != "chrome-pwa" && app->type != "firefox-pwa";
    if (chrome) next.start = act.url;
    next.own = win;
    next.opened = !win;
    webAgentGo(std::move(next), (win ? "Going to " : "Opening ") + name);
}

// On to `next`: its window is had out, or made. The one it was in stays under the sheet till then.
void Interface::webAgentGo(AgentApp next, const std::string &step) {
    WebAgent &a = *webAgent_;
    if (a.win) {
        host.popupsDismiss(a.win);
        host.windowInput(a.win, MS_WINDOW_INPUT_LEAVE);
        a.leaving = a.win;
    }
    next.hands = {}, next.goneMs = 0;
    a.bareMs = 0, a.title.clear();
    a.given.push_back(std::move(static_cast<AgentApp &>(a)));
    static_cast<AgentApp &>(a) = std::move(next);
    a.step = step;
    a.stage = WebAgent::Opening;
    a.settled = true;
    a.actMs = host.timeMs();
    if (a.timer) host.timerCancel(a.timer);
    a.timer = host.timerStart(50, false);
    if (!a.own) {
        const auto cat = apps_->get();
        if (const svc::AppEntry *e = cat ? cat->findLoose(a.app) : nullptr) webAgentOpen(*e);
    } else if (const auto w = world.windows.find(a.own); w != world.windows.end() && w->second.minimized()) {
        const Window *f = world.focused();
        agentCalled_ = a.own, agentFocus_ = f ? f->id : 0;
        host.setMinimized(a.own, false);
    }
    host.info("web agent: " + step);
    webAgentPill();
}

// Until the window is there; then it is what an act sees.
void Interface::webAgentOpening(bool there) {
    WebAgent &a = *webAgent_;
    const auto w = there ? world.windows.find(a.own) : world.windows.end();
    if (w == world.windows.end() || w->second.minimized() || inMotion(a.own) || !webAgentBare()) {
        if (host.timeMs() - a.actMs < kOpenMs) return webAgentVeil();
        const std::string name = a.appName;
        if (!webAgentFallBack()) return webAgentEnd("no-window", false);
        if (a.silent) return;
        a.silent = true;
        const std::string asked = a.allowed.empty() ? "" : ",\"asked\":" + json::quote(a.allowed);
        return reply(a.conn, "EVENT:WEB_AGENT_DID " + std::to_string(a.n) + " {\"refused\":" + json::quote(name + (there ? " didn't show its page" : " opened no window")) + asked + "}");
    }
    a.gain = kGain, a.measured = false;
    a.switched = !a.act.moves();  // the window was closed under it
    a.leaving = 0;
    webAgentGather();
    agentLeave(a.own);
    if (const uint32_t home = fixedIndex(kAgentFixed); home != kNoWorkspace && world.workspaces.active == home) host.activate(a.own);  // the person is watching
    webAgentVeil();
    if (std::exchange(a.silent, false)) {
        a.stage = WebAgent::Idle;
        webAgentPill();
        const auto [n, request] = std::exchange(a.queued, {});
        if (n) webAgentDo(n, request);
        return;
    }
    a.actMs = a.quietMs = host.timeMs();
    a.stage = WebAgent::Settling;
    const bool fresh = a.act.what == Act::Launch && a.opened;
    a.minMs = fresh ? 1500 : 500, a.quietFor = fresh ? 600 : 300, a.maxMs = fresh ? 9000 : 4000;
    webAgentPill();
}

// The window it was in is gone: back to the last one it had. False: there is none.
bool Interface::webAgentFallBack() {
    WebAgent &a = *webAgent_;
    while (!a.given.empty() && !world.windows.count(a.given.back().own)) a.given.pop_back();
    if (a.given.empty()) return false;
    AgentApp next = std::move(a.given.back());
    a.given.pop_back();
    const std::string step = "Back to " + next.appName;
    webAgentGo(std::move(next), step);
    a.given.pop_back();  // (the one that went)
    a.leaving = 0;
    return true;
}

}  // namespace stillwater::iface
