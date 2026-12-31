// The web agent: a language model that browses for the person, in one browser window started for it, through words before
// pictures. The program that has the model is stillwater-web-agent (tools/web-agent); it has no access of its own. All it does
// it asks for here, over myshell-wm.sock, and this does it or doesn't:
//
//   WEB_AGENT_ASK {"task":...,"start":URL,"model":...[,"pictures":false]}   may it? (false: its model takes none) A card asks the person.
//     -> EVENT:WEB_AGENT_READY {"pictures":true|false,"name":the app's} | EVENT:WEB_AGENT_DENIED <why>
//     With "here": in the browser window of that app the person used last, on the page in front (no "start").
//     With "app": a desktop id. Not the sandboxed browser but that app of the person's own, signed in as they are: Chrome in a new window
//     at `start` (a public https address), any other app in the window it has open or a new one. Another one only by asking (glue/web_agent_windows.cpp).
//   WEB_AGENT_DO <n> {"act":...}       one thing (parts/web_agent.*: which there are), one at a time
//     -> EVENT:WEB_AGENT_DID <n> {...}  what the window shows after it, and what changed (webAgentSay); a picture as a file. "asked": what the person was
//        asked about it first; "secret": the page asks for a password or a card (the program keeps no history of that)
//        With "see":true a picture of the window comes with it, if it may have pictures: icons and fields marked with their numbers
//   WEB_AGENT_FOUND {"shortcuts":[{"keys","label","menu"}]}   an app's keyboard shortcuts, for the palette's This App
//   WEB_AGENT_END [keep]               done; keep: the window stays, for the person
//   EVENT:WEB_AGENT_ENDED <why>        we ended it
//
// What guards it (docs/web-agent.md has the reasons):
//   - only the installed program may ask, only for the account on screen; each session asks on a card, nothing is remembered. Enter,
//     Escape and the time-out mean no. Pictures are a permission of their own;
//   - the one program it gets is Chrome, started here, not by it: in a sandbox with an empty home, no bus, no sign-ins, downloads
//     and private addresses off (tools/web-agent/browser.cpp). It sees and touches that process's windows, no other;
//   - an app of the person's own (webagent::fitOf: no terminals, file managers, settings, password managers) is asked about on a card that
//     says so, or was chosen in the command palette with the task typed there: then the interface has started the program itself, for that
//     app and that task, with pictures unless its model takes none. More is asked about in it (risky() with Hands), it waits while the person uses the window, and it
//     never closes it;
//   - of a browser window the person had open it gets the page in front and nothing around it: no other tab's title, no address bar, no
//     bookmarks. The browser is told it is full screen (host.pageOnly), draws the page alone, and only then is it looked at (webAgentBare).
//     It closes no tab but those its own clicks opened, on a yes; one it never had comes in front: the person is asked. No window whose title says it is private (Chrome's don't say);
//   - it is in one window at a time. Another one, or another app, is asked about on a card of its own (glue/web_agent_windows.cpp);
//   - it reads text and finds icons (stillwater-capture's `look`; the window with its open menus on it), and acts on what it was told by name. What is there now must look as it did
//     when it was told, or nothing is pressed. A page that asks for a password, a button that buys, sends or agrees: the person
//     is asked, each time;
//   - "Hide from screen capture" on the window ends all of it at once, sight and touch, as does the lock; the core refuses too;
//   - while it lasts a pill says what it does, with Stop (shell_ui/prompts/agent_pill.*), and so does the bar's privacy indicator. 400 acts, 15 minutes, then it is over.
#include "glue/capture_program.hpp"
#include "glue/web_agent_session.hpp"
#include "interface.hpp"
#include "parts/web_agent.hpp"
#include "services/app_menu_config.hpp"
#include "services/app_menu_keys.hpp"
#include "services/launcher.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "util/agent_model.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>

namespace stillwater::iface {

std::string canonicalPath(const std::string &p);               // cast_pick_glue.cpp
std::string besideCore(const std::string &name);               // cast_pick_glue.cpp
std::string exeOfPid(uint32_t pid, bool *verified = nullptr);  // cast_pick_glue.cpp

namespace {
constexpr int kPriority = 94;  // over any client's card, below the share picker and passwords
constexpr uint32_t kAskMs = 60000, kTickMs = 50;
constexpr uint64_t kSettleMs = 600, kWindowMs = 45000, kLiftMs = 150;
constexpr size_t kMaxPixels = 64u << 20;
constexpr double kMaxScroll = 4000;
constexpr uint64_t kBareMs = 900, kBareMostMs = 8000;  // the page alone: it settles; no browser that takes longer does it at all
constexpr uint64_t kLateMs = 2500, kSlowMs = 9000;  // a title may come after the page; a click that led nowhere yet: a slow page
constexpr const char *kTab = "close the tab in front";
constexpr uint64_t kHintMs = 2500, kHeldMs = 120000, kRepickMs = 3000;

std::string programExe() {
    if (const char *e = std::getenv("MYSHELL_WEB_AGENT_EXE"); e && *e) return canonicalPath(e);
    return besideCore("stillwater-web-agent");
}

bool isProgram(uint32_t pid) {
    bool verified = false;
    const std::string exe = exeOfPid(pid, &verified), ours = programExe();
    return verified && !ours.empty() && canonicalPath(exe) == ours;
}

uint32_t parentOf(uint32_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    if (!std::getline(f, s)) return 0;
    const size_t close = s.rfind(')');
    return close == std::string::npos || close + 4 >= s.size() ? 0 : uint32_t(std::strtoul(s.c_str() + close + 4, nullptr, 10));
}

bool under(uint32_t pid, uint32_t root) {
    for (int i = 0; root > 1 && pid > 1 && i < 16; ++i, pid = parentOf(pid))
        if (pid == root) return true;
    return false;
}

std::string id(int n) { return "\"t" + std::to_string(n) + "\""; }

const char *cursorName(uint32_t c) {
    switch (c) {
    case MS_CURSOR_DEFAULT: return "default";
    case MS_CURSOR_HAND: return "hand";
    case MS_CURSOR_TEXT: return "text";
    case MS_CURSOR_BUSY: return "busy";
    default: return "other";
    }
}

// Whether `box` of a picture `a` (`w` px wide) looks the same in `b`, where it is `dx`, `dy` on, but for a little (a caret, a line under a link).
bool alike(const std::vector<uint8_t> &a, int w, const std::vector<uint8_t> &b, int bw, int bh, int dx, int dy, const Box &box) {
    if (box.x + dx < 0 || box.y + dy < 0 || box.x + box.w + dx > bw || box.y + box.h + dy > bh) return false;
    long same = 0, all = 0;
    for (int y = box.y; y < box.y + box.h; ++y)
        for (int x = box.x; x < box.x + box.w; ++x, ++all) {
            const size_t at = (size_t(y) * size_t(w) + size_t(x)) * 4, to = (size_t(y + dy) * size_t(bw) + size_t(x + dx)) * 4;
            same += std::abs(a[at] - b[to]) <= 24 && std::abs(a[at + 1] - b[to + 1]) <= 24 && std::abs(a[at + 2] - b[to + 2]) <= 24;
        }
    return all > 0 && same * 100 >= all * 85;
}

// The picture on a ground of `W` x `H`, `dx`, `dy` on; what is outside is cut off.
std::vector<uint8_t> laid(const std::vector<uint8_t> &px, int w, int h, int dx, int dy, int W, int H) {
    std::vector<uint8_t> out(size_t(W) * size_t(H) * 4);
    const int x0 = std::max(0, dx), x1 = std::min(W, w + dx);
    for (int y = std::max(0, dy); y < std::min(H, h + dy) && x0 < x1; ++y)
        std::copy_n(px.begin() + (long(y - dy) * w + (x0 - dx)) * 4, long(x1 - x0) * 4, out.begin() + (long(y) * W + x0) * 4);
    return out;
}

ms_rect bothOf(const ms_rect &a, const ms_rect &b) {
    const int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.w, b.x + b.w) - x, std::max(a.y + a.h, b.y + b.h) - y};
}
}  // namespace

bool Interface::webAgentLive() const { return webAgent_ && webAgent_->live; }

int64_t Interface::webAgentSince() const { return webAgent_ ? webAgent_->since : 0; }
ms_handle Interface::webAgentConn() const { return webAgent_ ? webAgent_->conn : 0; }

std::string Interface::webAgentTask() const { return webAgentLive() ? webagent::plainLine(webAgent_->task, 80) : std::string(); }

bool Interface::webAgentCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd.rfind("WEB_AGENT_", 0) != 0) return false;
    castRetired_.clear();  // a socket line: no card callback runs now
    std::string rest;
    if (cmd == "WEB_AGENT_ASK") {
        std::getline(args >> std::ws, rest);
        webAgentAsk(conn, rest);
        return true;
    }
    if (!webAgent_ || webAgent_->conn != conn) return true;
    if (cmd == "WEB_AGENT_END") {
        args >> rest;
        webAgentEnd("", rest != "keep");
    } else if (cmd == "WEB_AGENT_FOUND") {
        std::getline(args >> std::ws, rest);
        webAgentFound(rest);
    } else if (cmd == "WEB_AGENT_DO") {
        uint32_t n = 0;
        args >> n;
        std::getline(args >> std::ws, rest);
        webAgentDo(n, rest);
    } else if (cmd == "WEB_AGENT_SAY") {
        uint32_t n = 0;
        args >> n;
        std::getline(args >> std::ws, rest);
        webAgentTalk(n, rest);
    }
    return true;
}

void Interface::webAgentAsk(ms_handle conn, const std::string &request) {
    const auto refuse = [&](const char *why) {
        host.info("web agent: refused (" + std::string(why) + ")");
        reply(conn, "EVENT:WEB_AGENT_DENIED " + std::string(why));
    };
    const auto c = clients_.find(conn);
    if (c == clients_.end() || !c->second.peerPid || !isProgram(c->second.peerPid)) return refuse("not-the-agent");
    if (!onScreen(conn) || host.sessionLocked()) return refuse("not-on-screen");
    if (webAgentRests()) webAgentEnd("closed", false);  // it had said what came of the last one
    if (webAgent_) return refuse("busy");
    if (!overlay_ || !host.canWindowInput() || !host.hasWindowProbe()) return refuse("unavailable");
    const json::Value v = request.size() <= 8192 ? json::parse(request) : json::Value{};
    auto a = std::make_shared<WebAgent>();
    a->task = webagent::plainLine(v.str("task"), 400);
    a->start = v.str("start");
    a->model = webagent::plainLine(v.str("model"), 120);
    a->app = v.str("app");
    a->background = agent_model::load(nullptr, 500).background;
    const bool chosen = webAgentMine_ && c->second.peerPid == host.processPid(webAgentMine_);  // the palette's: its Enter was the yes
    if (!a->app.empty()) {
        if (!apps_) apps_ = std::make_unique<svc::Apps>();
        const auto cat = apps_->get();
        const svc::AppEntry *e = cat ? cat->findLoose(a->app) : nullptr;
        if (!e || e->exec.empty()) return refuse("no-such-app");
        const webagent::Fit fit = webagent::fitOf(e->id, e->name, e->categories, e->type, e->shells);
        if (fit == webagent::Fit::No) return refuse("not-this-app");
        a->app = e->id;
        a->appName = webagent::plainLine(e->name, 60);
        a->chrome = fit == webagent::Fit::Browser;
        a->follow = !a->chrome && e->type != "chrome-pwa" && e->type != "firefox-pwa";
        const json::Value *here = v.get("here");
        if (a->chrome && here && here->b) {
            a->own = chosen ? webAgentMineWin_ : webAgentFrontTab(a->app);
            const auto w = world.windows.find(a->own);
            if (w == world.windows.end() || !webAgentTab(w->second)) return refuse("no-page-open");
            a->full = true, a->start.clear();
        }
        if (a->chrome && !a->full && !(host.testInput() ? webagent::startUrl(a->start) : webagent::publicUrl(a->start))) return refuse("bad-address");
        if (!a->chrome) a->start.clear();
    }
    if (a->task.empty() || a->model.empty() || (a->app.empty() && !webagent::startUrl(a->start))) return refuse("bad-request");
    if (chosen && (a->app != webAgentMineApp_ || a->task != webAgentMineTask_)) return refuse("not-what-was-asked");
    a->conn = conn;
    a->serial = ++webAgentSerial_;

    if (chosen) {
        a->timer = 0;
        webAgent_ = a;
        host.info("web agent: chosen in the palette");
        const json::Value *p = v.get("pictures");  // (the palette's row says which)
        return webAgentBegin(p && !p->b ? "text" : "pictures");
    }
    ui::NoticeSpec spec;
    spec.icon = "travel_explore";
    spec.title = "Let an AI agent browse for you?";
    spec.body = "Its task: \"" + a->task + "\"\n\nIt starts Google Chrome at " + a->start.substr(0, 120) +
                ", in a window of its own without your sign-ins, files or history. It reads that window only, and points, clicks, types and scrolls in it. What it reads goes to " +
                a->model + ". It asks before it buys, sends or agrees to anything it recognizes as such. Stop it from the privacy indicator in the bar.";
    if (!a->app.empty()) {
        spec.title = a->full ? "Let an AI agent use the page in front?" : "Let an AI agent use " + a->appName + "?";
        spec.body = "Its task: \"" + a->task + "\"\n\nThis is your own " + a->appName + ", signed in as you. It gets " + (a->full ? "the page \"" + webagent::plainLine(world.windows.at(a->own).title, 100) + "\" and where its links lead, not your other tabs" : std::string("one window")) +
                    (a->chrome && !a->full ? ", opened at " + a->start.substr(0, 120) : std::string()) + ": it reads it, and points, clicks, types and scrolls in it. What it reads goes to " + a->model +
                    ". It asks before it uses another app, and before it sends, buys, changes or deletes anything it recognizes as such. Stop it from the pill at the top.";
    }
    // The last button is the filled one, and Enter's: the safe answer.
    spec.buttons = {{"text", "Allow, text only"}, {"pictures", "Allow, pictures too"}, {"deny", "Don't allow"}};
    if (const json::Value *p = v.get("pictures"); p && !p->b) spec.buttons = {{"text", "Allow"}, {"deny", "Don't allow"}};
    const uint64_t serial = a->serial;
    a->content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, serial](const std::string &what) { webAgentAnswer(serial, what); });
    a->askedMs = host.timeMs();
    a->content->setDeadline(a->askedMs + kAskMs);
    a->timer = host.timerStart(kAskMs, false);
    webAgent_ = a;
    a->card = overlay_->show(a->content.get(), ui::Backdrop::Translucent, 0.6f, kPriority, true);
    host.info("web agent: asking");
}

// May run inside the card's own callback: its content is retired, not freed.
void Interface::webAgentAnswer(uint64_t serial, const std::string &action) {
    const auto a = webAgent_;
    if (!a || a->serial != serial || !a->content || action == "hide") return;
    const bool yes = action == "text" || action == "pictures" || action == "allow" || action == "icons" || action == "tabs";
    if (yes && host.timeMs() - a->askedMs < kSettleMs) return;  // a click meant for what was under the card
    if (a->timer) host.timerCancel(std::exchange(a->timer, 0));
    castRetired_.push_back(std::move(a->content));
    a->content.reset();
    if (overlay_ && a->card) overlay_->close(a->card);
    a->card = 0;
    if (a->live) {  // about an act
        a->stage = WebAgent::Idle;
        a->timer = host.timerStart(kTickMs, false);
        if (!yes) {
            if (std::exchange(a->stranger, false)) return webAgentEnd("another-tab", false);
            if (a->act.moves() && a->act.what != Act::Close) a->turnedDown.insert(a->askWhose);
            return webAgentRefuse("the person said no to this");
        }
        if (action == "icons") a->iconsOk = true;
        if (action == "tabs") a->tabsOk = true;
        if (std::exchange(a->stranger, false)) {
            if (const auto w = world.windows.find(a->own); w != world.windows.end()) a->tabs = {}, a->tabs.seen(w->second.title);
            const bool see = a->act.see;
            a->act = {}, a->act.see = see;  // only looked at: what it was about to do was for the page before
        }
        webAgentRun(true);
        return;
    }
    if (!yes || !onScreen(a->conn) || host.sessionLocked()) {
        const ms_handle conn = a->conn;
        webAgent_.reset();
        host.info("web agent: not allowed");
        return reply(conn, std::string("EVENT:WEB_AGENT_DENIED ") + (action == "timeout" ? "timeout" : "cancelled"));
    }
    webAgentBegin(action);
}

void Interface::webAgentBegin(const std::string &action) {
    const auto a = webAgent_;
    a->pictures = action == "pictures";
    a->live = true;
    a->since = svc::nowUs();
    a->startedMs = host.timeMs();
    if (!a->app.empty()) {
        const auto cat = apps_->get();
        const svc::AppEntry *e = cat ? cat->findLoose(a->app) : nullptr;
        if (!e || !webAgentOpen(*e)) return webAgentEnd("no-window", false);
        a->timer = host.timerStart(kTickMs, false);
        host.info(std::string("web agent: in ") + a->app + (a->pictures ? ", with pictures" : ", text only"));
        privacyRebuild();
        return webAgentPill();
    }
    // The browser: started by us, so it is this program and this page whatever the asker has become meanwhile.
    const std::string exe = programExe();
    std::string cmd = "exec " + svc::launcher::shellQuote(exe) + " --browser " + svc::launcher::shellQuote(a->start);
    if (host.testInput()) cmd += " --test";
    a->process = host.processSpawn(cmd, "web-agent");
    a->timer = host.timerStart(kTickMs, false);
    host.info(std::string("web agent: allowed, ") + (a->pictures ? "with pictures" : "text only"));
    privacyRebuild();
    webAgentPill();
}

// The person's own app, in its own scope as if they had started it: it outlives the agent.
bool Interface::webAgentOpen(const svc::AppEntry &app) {
    WebAgent &a = *webAgent_;
    for (const auto &[wid, w] : world.windows) a.before.insert(wid);
    if (a.full) {
        host.setMinimized(a.own, false);
        host.activate(a.own);
        webAgentPageOnly();
        return true;
    }
    const bool later = !a.given.empty();  // (glue/web_agent_windows.cpp: it has looked for an open one, and the person may be elsewhere by now)
    if (!a.chrome && !later)
        if (const uint64_t open = openWindowOf(app)) {
            a.own = open;
            host.setMinimized(open, false);
            host.activate(open);
            return true;
        }
    // In a window without an address bar or tabs. The Chrome that runs takes it over.
    const std::string more = a.chrome ? " --app=" + svc::launcher::shellQuote(a.start) : std::string();
    const std::string token = host.activationToken(app.key());
    const std::string cmd = svc::launcher::appCommand(keptCommand(app.id, app.exec + more), &a.scope, token);
    addLaunch(a.scope, {app.id}, later && fixedOf(world.workspaces.active) != kAgentFixed ? "offscreen" : "", token);
    spawnUser(cmd);
    return true;
}

// Whether it could be the one it was started for.
bool Interface::webAgentMay(const Window &w) {
    const WebAgent &a = *webAgent_;
    if (w.parent || w.id == a.own || a.before.count(w.id)) return false;
    if (a.chrome) return webagent::windowOf(w.appId, a.start);
    const auto cat = apps_ ? apps_->get() : nullptr;
    const svc::AppEntry *e = cat ? cat->findLoose(w.appId) : nullptr;
    return (e && e->id == a.app) || (!a.scope.empty() && svc::launcher::appScopeOf(w.pid) == a.scope);
}

// One that opens on the agent's workspace (roles/agent_workspace.cpp).
bool Interface::agentTakes(const Window &w) {
    if (!webAgentLive() || webAgentRests() || w.parent || w.output || pips_.count(w.id)) return false;
    const WebAgent &a = *webAgent_;
    if (agentKept_.count(w.id) || webAgentOpened(w)) return true;
    if (a.app.empty()) {
        const uint32_t root = a.process ? host.processPid(a.process) : 0;
        return root && under(w.pid, root);
    }
    const auto own = world.windows.find(a.own);
    return (!a.own || own == world.windows.end() || !own->second.mapped()) && webAgentMay(w);
}

// Its one window: the first new one that is this app's (Chrome's: by the address it was opened at). A child of it, a dialog, stands
// for it while it is open. Never another window of the same app, however new.
uint64_t Interface::webAgentOwnWindow() {
    WebAgent &a = *webAgent_;
    const uint64_t now = host.timeMs();
    const auto there = [&](uint64_t wid) {
        const auto w = world.windows.find(wid);
        return w != world.windows.end() && w->second.mapped();
    };
    if (!a.own || (!there(a.own) && !a.chrome && a.goneMs && now - a.goneMs < kRepickMs && !a.scope.empty())) {  // (a splash screen went)
        for (const auto &[wid, w] : world.windows) {
            if (!w.mapped() || !webAgentMay(w)) continue;
            a.own = wid;
            a.goneMs = 0;
            break;
        }
    }
    if (!a.own || !there(a.own)) return 0;
    uint64_t on = a.own;
    if (a.follow)
        for (int deep = 0; deep < 4; ++deep) {
            uint64_t child = 0;
            for (const auto &[wid, w] : world.windows)
                if (w.mapped() && w.parent == on && w.pid == world.windows.at(a.own).pid) child = std::max(child, wid);
            if (!child) break;
            on = child;
        }
    return on;
}

std::string Interface::webAgentHeld() {
    const WebAgent &a = *webAgent_;
    if (a.app.empty()) return {};
    const auto w = world.windows.find(a.win);
    if (w == world.windows.end()) return {};
    if (w->second.minimized()) return "Paused: its window is minimized";
    if (!webAgentBare()) return "Waiting for the page";
    if (host.canApart()) {
        // The person is in another window, and that is fine. But a browser has one pointer for all its windows: not while they drag in it.
        const Window *on = world.focused();
        if (host.pointerHeld() && (!on || on->pid == w->second.pid)) return "Waiting for your mouse";
        return {};
    }
    if ((a.act.what == Act::Type || a.act.what == Act::Key) && !w->second.focused()) return "Paused: it has to type, click its window";
    return {};
}

// A window that the agent's click opened while the person is in another one: beside the agent's, without them.
uint64_t Interface::webAgentOpened(const Window &w) const {
    if (!webAgentLive() || webAgent_->rest || !webAgent_->win || w.id == webAgent_->win || host.timeMs() - webAgent_->clickedMs > 4000) return 0;
    const auto its = world.windows.find(webAgent_->win);
    return its != world.windows.end() && its->second.pid == w.pid && !its->second.focused() ? its->first : 0;
}

// While it works its window is its own: a tinted sheet lies on it, attached, so it goes wherever the window does. The person sees through it,
// but no click, scroll or drag of theirs gets past it, nor a key (webAgentKey), until Stop or the end. The titlebar, where it is the shell's,
// stays free: the window can still be minimized or closed (it stays on its own workspace: roles/agent_workspace.cpp).
void Interface::webAgentVeil() {
    const auto w = webAgentLive() && webAgent_->ready && !webAgent_->rest ? world.windows.find(webAgent_->win ? webAgent_->win : webAgent_->leaving) : world.windows.end();
    const bool up = w != world.windows.end() && w->second.mapped() && !w->second.minimized() && !inMotion(w->first) && host.canNodeAttach();
    const ms_rect b = up ? windowBox(w->second) : ms_rect{};
    if (up && veil_.node && veil_.win == w->first && veil_.w == b.w && veil_.h == b.h) return;
    if (!up || veil_.win != w->first) {
        if (veil_.node) host.nodeDestroy(veil_.node);
        veil_ = {};
    }
    if (!up || b.w <= 0 || b.h <= 0) return;
    if (!veil_.node) veil_.node = host.nodeCreate(MS_NODE_RECT);
    veil_.win = w->first, veil_.w = b.w, veil_.h = b.h;
    host.nodeAttach(veil_.node, w->second.surface);
    host.nodeSet(veil_.node, Node().rect(0, 0, b.w, b.h).z(0.0015f).color(0.40f, 0.31f, 0.64f, 0.16f).radius(w->second.maximized() || w->second.fullscreen() ? 0.f : windowRadius())
                                 .material(MS_MATERIAL_NONE).rim(false).shadow(false).catchPointer(true).opacity(1.f).instant());
}

bool Interface::webAgentVeiled(uint64_t win) const { return win && veil_.node && veil_.win == win; }

// They pressed on it: the pill says what to do.
void Interface::webAgentVeilPressed() {
    if (!webAgentLive() || !veil_.node) return;
    if (webAgent_->stage == WebAgent::Talking) return void(webAgent_->wantKeys = true);  // it waits for an answer: that is what they can do here
    webAgent_->hintMs = host.timeMs();
    webAgentPill();
}

// A key nothing of the shell's wanted, the keyboard in its window: not for the page. The ways out of it stay.
bool Interface::webAgentKey(uint32_t sym, uint32_t mods) {
    const Window *w = veil_.node ? world.focused() : nullptr;
    if (!w || !webAgentVeiled(w->id) || shortcuts::isModifierSym(sym) || (mods & MS_MOD_LOGO)) return false;
    if ((mods & MS_MOD_ALT) && ((mods & MS_MOD_CTRL) || sym == 0xff09 || sym == 0xfe20 || sym == 0xffc1)) return false;  // Ctrl+Alt+..., Alt+Tab, Alt+F4
    webAgentVeilPressed();
    return true;
}

void Interface::webAgentPill() {
    if (!webAgent_ || !webAgent_->live) return agentPillShow("", false);
    const WebAgent &a = *webAgent_;
    if (a.stage == WebAgent::Talking) return webAgentTalkPill();
    const std::string held = a.ready ? webAgentHeld() : std::string();
    if (a.hintMs && host.timeMs() - a.hintMs <= kHintMs) return agentPillShow("Press Stop to use its window", true);
    if (a.ready && a.stage == WebAgent::Held) return agentPillShow(held.empty() ? "Going on" : held, true);
    agentPillShow(!a.ready                      ? "Starting " + (a.app.empty() ? std::string("its browser") : a.appName)
                  : a.stage == WebAgent::Asking ? "Asking you"
                  : a.stage == WebAgent::Idle   ? "Thinking"
                                                : a.step,
                  false);
}

// ---- a browser window the person had open: its page alone

// The browser's own part of it (other tabs' titles, the address, bookmarks, extensions) is the person's: while the agent is in the window the
// browser is told that it is full screen and draws none of it. It is as before once the person has the window again, or it is over.
void Interface::webAgentPageOnly() {
    WebAgent *a = webAgent_.get();
    const uint64_t want = a && a->live && a->full && !a->rest ? a->own : 0;
    if (pageOnly_ && pageOnly_ != want) host.pageOnly(std::exchange(pageOnly_, 0), false);
    if (a && !want) a->bareMs = 0;
    const auto w = world.windows.find(want);
    if (w == world.windows.end()) return;
    const uint64_t now = host.timeMs();
    if (w->second.pageOnly()) {
        if (!a->bareMs) a->bareMs = now;
        return;
    }
    a->bareMs = 0;
    if (pageOnly_ == want && now - pageOnlyMs_ < 1500) return;
    pageOnly_ = want, pageOnlyMs_ = now;
    host.pageOnly(want, true);
}

bool Interface::webAgentBare() const {
    const WebAgent &a = *webAgent_;
    if (!a.full) return true;
    const auto w = world.windows.find(a.own);
    return a.win == a.own && w != world.windows.end() && w->second.pageOnly() && a.bareMs && host.timeMs() - a.bareMs >= kBareMs;
}

bool Interface::webAgentTab(const Window &w) {
    if (!w.mapped() || w.parent || w.captureHidden() || pips_.count(w.id) || !host.canPageOnly() || webagent::privateTitle(w.title)) return false;
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    const auto cat = apps_->get();
    const svc::AppEntry *e = cat ? cat->findLoose(w.appId) : nullptr;
    return e && !programExe().empty() && webagent::fitOf(e->id, e->name, e->categories, e->type, e->shells) == webagent::Fit::Browser;
}

uint64_t Interface::webAgentFrontTab(const std::string &app) {
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    const auto cat = apps_->get();
    for (uint64_t wid : focusOrder_)
        if (const auto w = world.windows.find(wid); w != world.windows.end() && webAgentTab(w->second) && (app.empty() || cat->findLoose(w->second.appId)->id == app)) return wid;
    return 0;
}

// ---- in the command palette: "agent", the app, what it should do

svc::NativeRows Interface::paletteAgentRows() {
    svc::NativeRows r;
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    const auto cat = apps_->get();
    if (!cat || programExe().empty()) return r;
    std::string shut;
    const agent_model::Config c = agent_model::load(&shut, 500);
    agent_model::Server server;
    const std::string to = !shut.empty() ? "the model in Settings" : c.provider != "openai" ? "Claude (haiku)" : agent_model::readUrl(c.url, server).empty() ? server.host : "the model in Settings";
    if (webAgent_ && webAgent_->stage == WebAgent::Talking)
        r.items.push_back({"reply", webAgent_->say.kind == webagent::Say::Done ? "Reply to the agent" : "Answer the agent", webAgent_->say.text, "symbol:smart_toy", ""});
    // The page in front, if that is what is in front.
    if (const Window *f = world.focused(); f && webAgentTab(*f)) {
        const svc::AppEntry *e = cat->findLoose(f->appId);
        const std::string icon = "image://appicon/" + (e->iconName.empty() ? e->key() : e->iconName);
        r.items.push_back({"here", "This page", f->title, icon, ""});
        r.children["here"] = {{"here:" + std::to_string(f->id), "What should the agent do on this page?",
                               (c.pictures ? "Enter lets it read, see and use this page and where its links lead, not your other tabs. Text and pictures of it go to "
                                           : "Enter lets it read and use this page and where its links lead, not your other tabs. The text in it goes to ") + to, icon, "query:run"}};
    }
    std::vector<svc::NativeEntry> browsers, others;  // Google Chrome, its family, the rest: the first is what a quick Space takes
    for (const svc::AppEntry &e : cat->apps) {
        const webagent::Fit fit = webagent::fitOf(e.id, e.name, e.categories, e.type, e.shells);
        if (fit == webagent::Fit::No || e.exec.empty()) continue;
        const std::string icon = "image://appicon/" + (e.iconName.empty() ? e.key() : e.iconName);
        const bool chrome = fit == webagent::Fit::Browser;
        (!chrome ? others : webagent::googleChrome(e.id) ? r.items : browsers).push_back({e.id, e.name, chrome ? "In a new window without tabs, signed in as you" : "In its window, as you use it", icon, ""});
        r.children[e.id] = {{"ask:" + e.id, "What should the agent do in " + e.name + "?",
                             (c.pictures ? "Enter lets it read, see and use one window. Text and pictures of it go to " : "Enter lets it read and use one window. The text in it goes to ") + to, icon, "query:run"}};
    }
    r.items.insert(r.items.end(), browsers.begin(), browsers.end());
    r.items.insert(r.items.end(), others.begin(), others.end());
    return r;
}

void Interface::paletteAgentActivate(const std::string &item, const std::string &action) {
    if (item == "reply") return webAgentTalkOpen();
    const bool here = item.rfind("here:", 0) == 0;
    if ((!here && item.rfind("ask:", 0) != 0) || action.rfind("query:run:", 0) != 0) return;
    const std::string app = item.substr(4), task = webagent::plainLine(action.substr(10), 400);
    if (task.empty()) return;
    if (here) {
        const uint64_t win = std::strtoull(item.c_str() + 5, nullptr, 10);
        const auto w = world.windows.find(win);
        if (w != world.windows.end() && webAgentTab(w->second)) webAgentStart(apps_->get()->findLoose(w->second.appId)->id, task, " --here", win);
        return;
    }
    webAgentStart(app, task, "");
}

// Its shortcuts, read off its own menus: kept for that app as a scan of its accessible menu would be (glue/app_menu_glue.cpp).
void Interface::webAgentFound(const std::string &list) {
    const WebAgent &a = *webAgent_;
    const auto w = world.windows.find(a.own);
    if (!a.live || a.app.empty() || a.chrome || w == world.windows.end() || list.size() > 65536) return;
    const json::Value v = json::parse(list);
    std::vector<svc::AppMenuShortcutItem> found;
    if (const json::Value *l = v.get("shortcuts"); l && l->isArray())
        for (const json::Value &s : l->a) {
            const std::string keys = svc::canonicalShortcut(s.str("keys")), label = webagent::plainLine(s.str("label"), 120);
            if (!keys.empty() && !label.empty() && found.size() < 300) found.push_back({label, webagent::plainLine(s.str("menu"), 60), keys, "menu item"});
        }
    if (!found.empty()) appMenuKeepShortcuts(w->second.appId, found, "agent");
}

bool Interface::webAgentCan(const Window &w) {
    if (!apps_) apps_ = std::make_unique<svc::Apps>();
    const auto cat = apps_->get();
    const svc::AppEntry *e = cat ? cat->findLoose(w.appId) : nullptr;
    return e && !programExe().empty() && webagent::fitOf(e->id, e->name, e->categories, e->type, e->shells) == webagent::Fit::App;
}

// The palette's "Read Its Shortcuts": the agent on the app in front, for that one task. "" or why not.
std::string Interface::webAgentLearn() {
    const Window *f = world.focused();
    if (!f) return "no focused window";
    if ((webAgent_ || webAgentMine_) && !webAgentRests()) return "the agent is busy";
    if (!webAgentCan(*f)) return "the agent isn't given this app";
    webAgentStart(apps_->get()->findLoose(f->appId)->id, "Find its keyboard shortcuts", " --shortcuts");
    return {};
}

void Interface::webAgentStart(const std::string &app, const std::string &task, const std::string &how, uint64_t win) {
    // The program is ours to start, so whose words it brings is known: the ones typed here (webAgentAsk compares).
    const std::string cmd = "exec " + svc::launcher::shellQuote(programExe()) + " --notify" + how + " --app " + svc::launcher::shellQuote(app) + " -- " + svc::launcher::shellQuote(task);
    webAgentMine_ = host.processSpawn(cmd, "web-agent-loop");
    webAgentMineApp_ = app;
    webAgentMineWin_ = win;
    webAgentMineTask_ = task;
    host.info("web agent: asked for in the palette, " + app);
}

void Interface::webAgentEnd(const std::string &why, bool closeBrowser) {
    const auto a = std::move(webAgent_);
    webAgent_.reset();
    if (!a) return;
    if (a->timer) host.timerCancel(a->timer);
    if (a->content) castRetired_.push_back(a->content);
    if (overlay_ && a->card) overlay_->close(a->card);
    webAgentTalkClose(*a, a->say.kind != webagent::Say::Done);
    webAgentPageOnly();
    if (a->win) {
        host.windowDamageStop(a->win);
        host.windowInput(a->win, MS_WINDOW_INPUT_LEAVE);
    }
    const bool closing = closeBrowser && a->process;
    agentScatter(closing);
    if (closing) host.processSignal(a->process, SIGTERM);
    if (!why.empty()) reply(a->conn, "EVENT:WEB_AGENT_ENDED " + why);
    host.info("web agent: over" + (why.empty() ? std::string() : " (" + why + ")") + ", " + std::to_string(a->acts) + " acts");
    if (a->live) privacyRebuild();
    webAgentVeil();
    webAgentPill();
}

bool Interface::webAgentProcessExit(ms_handle process) {
    if (process && process == webAgentMine_) return webAgentMine_ = 0, true;
    if (!webAgent_ || !process || webAgent_->process != process) return false;
    webAgent_->process = 0;
    webAgentEnd(webAgent_->ready ? "browser-closed" : "no-browser", false);
    return true;
}

// The browser's windows, by whose process they are; the newest is the one it is on.
bool Interface::webAgentWindow() {
    WebAgent &a = *webAgent_;
    const uint32_t root = a.process ? host.processPid(a.process) : 0;
    uint64_t newest = a.app.empty() ? 0 : webAgentOwnWindow();
    for (const auto &[wid, w] : world.windows) {
        if (!a.app.empty()) break;
        if (!w.mapped()) continue;
        auto j = a.judged.find(wid);
        if (j == a.judged.end()) j = a.judged.emplace(wid, under(w.pid, root)).first;
        if (j->second) newest = std::max(newest, wid);
    }
    if (newest != a.win) {
        if (a.win) host.windowDamageStop(a.win);
        a.win = newest;
        a.page.clear();
        a.px.clear();
        a.file.reset();
        a.seen = {};
        a.after.reset();
        a.switched = true;
        if (newest) host.windowDamage(newest, webAgentDamage_);  // watched from here on
    }
    return newest != 0;
}

void Interface::webAgentGather() {
    const WebAgent &a = *webAgent_;
    std::vector<uint64_t> its;
    if (!a.app.empty()) its.push_back(a.own);
    for (const auto &[wid, is] : a.judged)
        if (is) its.push_back(wid);
    agentGather(its, !a.settled && !a.background);
}

void Interface::webAgentRefuse(const std::string &why) {
    WebAgent &a = *webAgent_;
    a.stage = WebAgent::Idle;
    webAgentPill();
    reply(a.conn, "EVENT:WEB_AGENT_DID " + std::to_string(a.n) + " {\"refused\":" + json::quote(why) + (a.allowed.empty() ? "" : ",\"asked\":" + json::quote(a.allowed)) + (a.secret ? ",\"secret\":true" : "") + "}");
}

// Why the window can't be read or touched now, "" if it can.
std::string Interface::webAgentBarred() {
    const WebAgent &a = *webAgent_;
    const auto w = world.windows.find(a.win);
    if (w == world.windows.end()) return "there is no window yet";
    if (w->second.captureHidden()) return "the person has hidden this window from screen capture";
    if (host.sessionLocked()) return "the screen is locked";
    if (overlay_ && overlay_->modalUp()) return "a question for the person is on the screen";
    if (w->second.minimized()) return "the window is minimized";
    return {};
}

void Interface::webAgentDo(uint32_t n, const std::string &request) {
    WebAgent &a = *webAgent_;
    if (!a.live || !a.ready) return;
    if (a.stage == WebAgent::Opening && a.silent) return void(a.queued = {n, request});
    if (a.stage != WebAgent::Idle) return reply(a.conn, "EVENT:WEB_AGENT_DID " + std::to_string(n) + " {\"refused\":\"one at a time\"}");
    a.n = n;
    a.sofar = {};
    a.after.reset();
    a.allowed.clear();
    a.closing = 0;
    a.secret = a.page.secrets();
    if (++a.acts > webagent::kMaxActs) return webAgentEnd("too-many-acts", false);
    std::string why;
    const auto act = webagent::parse(request, why);
    if (!act) return webAgentRefuse(why);
    a.act = *act;
    webAgentWindow();
    webAgentPageOnly();
    if (!a.app.empty() && !act->moves() && !webAgentHeld().empty()) {
        a.stage = WebAgent::Held;
        a.heldMs = host.timeMs();
        if (a.timer) host.timerCancel(a.timer);
        a.timer = host.timerStart(kTickMs, false);
        return webAgentPill();
    }
    webAgentRun(false);
}

// A card about an act; webAgentAnswer has the answer.
void Interface::webAgentCard(ui::NoticeSpec spec) {
    WebAgent &a = *webAgent_;
    const uint64_t serial = a.serial;
    a.stage = WebAgent::Asking;
    webAgentPill();
    a.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, serial](const std::string &answer) { webAgentAnswer(serial, answer); });
    a.askedMs = host.timeMs();
    a.content->setDeadline(a.askedMs + kAskMs);
    if (a.timer) host.timerCancel(a.timer);
    a.timer = host.timerStart(kAskMs, false);
    a.card = overlay_->show(a.content.get(), ui::Backdrop::Translucent, 0.6f, kPriority, true);
}

// The act of `a.act`; `agreed`: the person was asked about it.
void Interface::webAgentRun(bool agreed) {
    WebAgent &a = *webAgent_;
    if (a.act.moves()) return webAgentMove(agreed);
    if (const std::string why = webAgentBarred(); !why.empty()) return webAgentRefuse(why);
    if (!webAgentBare()) return webAgentRefuse("the browser doesn't show the page alone: the agent isn't given the rest of it");
    const Act &act = a.act;
    const Window &w = world.windows.at(a.win);
    const double s = a.scale;
    const bool tab = act.what == Act::Key && act.key == webagent::kCloseTab && act.mods;
    if (tab && !(a.full && a.tabs.own())) return webAgentRefuse("only a tab that a click of yours opened can be closed, and only once the key back did nothing in it");
    const bool hands = act.what == Act::Click || act.what == Act::Type || act.what == Act::Key || act.what == Act::Hover;
    if (a.full && hands && host.timeMs() > a.ledMs && a.tabs.strange(w.title)) return webAgentRefuse("another page came in front: look again");
    // What it is about, in the picture's px.
    const Item *on = act.id ? a.page.find(act.id) : nullptr;
    if (act.id && !on) return webAgentRefuse("t" + std::to_string(act.id) + " isn't there any more: look again");
    Box at = on ? on->at : Box{};
    if (!on && act.box) {
        if (!a.w) return webAgentRefuse("look first");
        at = Box{int(act.box->x * s), int(act.box->y * s), std::max(1, int(act.box->w * s)), std::max(1, int(act.box->h * s))};
        if (at.x >= a.w || at.y >= a.h) return webAgentRefuse("that is outside the window");
        at.w = std::min(at.w, a.w - at.x), at.h = std::min(at.h, a.h - at.y);
        if (act.what == Act::Click || act.what == Act::Hover) on = a.page.at(at.x, at.y);
    }
    const double x = at.cx() / s + a.all.x, y = at.cy() / s + a.all.y;  // the window's
    if (act.what == Act::Picture && !a.pictures) return webAgentRefuse("the person allowed text only, no pictures");
    if (act.what == Act::Click) {
        if (!on && !a.pictures) return webAgentRefuse("nothing was read there, and what can't be read isn't pressed without pictures");
        // What is there now is what it was told, or it isn't pressed.
        std::vector<uint8_t> now;
        ms_rect r{};
        if (!host.windowReadOpen(a.win, now, r, a.scale)) return webAgentRefuse("the window can't be read");
        const int around = int(12 * s);
        Box part = on ? at : Box{at.cx() - around, at.cy() - around, 2 * around, 2 * around};
        if (on && !act.id) part = on->at;
        const int right = std::min(part.x + part.w, a.w), bottom = std::min(part.y + part.h, a.h);
        part.x = std::clamp(part.x, 0, a.w), part.y = std::clamp(part.y, 0, a.h);
        part.w = right - part.x, part.h = bottom - part.y;
        const ms_rect own = windowBox(w);
        if (own.w != a.winW || own.h != a.winH || now.size() < size_t(r.w) * size_t(r.h) * 4 ||
            !alike(a.px, a.w, now, r.w, r.h, int(std::lround((a.all.x - r.x) * s)), int(std::lround((a.all.y - r.y) * s)), part))
            return webAgentRefuse("it changed since you looked: look again");
    }
    if ((act.what == Act::Type || act.what == Act::Key) && !host.canApart())
        if (!w.focused()) return webAgentRefuse("the window doesn't have the keyboard: the person is using another one");
    if (act.what == Act::Click && on && a.own == a.win && a.own && !a.full && webagent::closes(*on, {int(-a.all.x * s), int(-a.all.y * s), int(a.winW * s), int(a.winH * s)}, s))
        return webAgentRefuse("that closes the window you work in");
    std::string what = agreed ? std::string() : webagent::risky(act, a.page, on, a.app.empty() ? nullptr : &a.hands);
    if (what == webagent::kNameless) {
        if (!on->pointed) {
            // Its tooltip says what it is, most often: that first, then this act again.
            a.after = act;
            a.act = {}, a.act.what = Act::Hover, a.act.id = on->id;
            return webAgentRun(true);
        }
        if (a.iconsOk) what.clear();
    }
    if (tab && !agreed && !a.tabsOk) what = kTab;
    if (!what.empty()) {
        a.allowed = what;
        ui::NoticeSpec spec;
        spec.icon = "travel_explore";
        spec.title = "Let the agent do this?";
        spec.body = "It wants to " + what + (act.what == Act::Type ? ": \"" + webagent::plainLine(act.text, 80) + "\"" : std::string()) + ".\n\nThe page: " +
                    webagent::plainLine(w.title, 100) + "\nIts task: \"" + webagent::plainLine(a.task, 160) + "\"";
        spec.buttons = {{"allow", "Allow once"}, {"deny", "Don't allow"}};
        if (what == kTab) {
            spec.body = "\"" + webagent::plainLine(w.title, 100) + "\"\n\nIt takes this for a tab that opened from a link it clicked, and wants to go back to \"" + webagent::plainLine(a.tabs.before.back(), 100) +
                        "\". It isn't told of your tabs, so it can be wrong.\n\nIts task: \"" + webagent::plainLine(a.task, 160) + "\"";
            spec.buttons.insert(spec.buttons.begin() + 1, {"tabs", "All such tabs in this task"});
        }
        if (what == webagent::kNameless) spec.buttons.insert(spec.buttons.begin() + 1, {"icons", "All icons in this task"});
        return webAgentCard(std::move(spec));
    }

    if (!a.app.empty() && act.what == Act::Type && !a.hands.clicked) return webAgentRefuse("click the field to type into first");
    a.hands.did(act, on);
    a.title = w.title;
    a.step = webagent::doing(act, on);
    host.windowDamage(a.win, webAgentDamage_);  // what came before doesn't count
    a.actMs = a.quietMs = host.timeMs();
    a.stage = WebAgent::Settling;
    if (a.timer) host.timerCancel(a.timer);
    a.timer = host.timerStart(kTickMs, false);
    webAgentPill();
    const auto wait = [&](uint64_t least, uint64_t quiet, uint64_t most) { a.minMs = least, a.quietFor = quiet, a.maxMs = most; };
    switch (act.what) {
    case Act::Look:
    case Act::Read:
    case Act::Picture: wait(0, 120, 1500); break;
    default: break;
    case Act::Wait: wait(uint64_t(act.ms), 150, uint64_t(act.ms) + 1500); break;
    case Act::Hover:
        host.windowInput(a.win, MS_WINDOW_INPUT_POINT, x, y, 0, 0, true, true);
        wait(on && on->kind == Item::Icon ? 1100 : 250, 250, 1800);  // a tooltip takes its time
        break;
    case Act::Click:
        if (!host.canReadOpen()) host.popupsDismiss(a.win);  // one the picture didn't show would take it
        a.clickedMs = host.timeMs();
        host.windowInput(a.win, MS_WINDOW_INPUT_CLICK, x, y, 0, 0, true, true);
        wait(1200, 400, 7000);  // a page being fetched draws nothing for a while
        break;
    case Act::Type:
        for (size_t i = 0; i < act.text.size();) host.windowInput(a.win, MS_WINDOW_INPUT_KEY, 0, 0, webagent::nextKeysym(act.text, i), 0, true);
        wait(300, 300, 3000);
        break;
    case Act::Key:
        host.windowInput(a.win, MS_WINDOW_INPUT_KEY, 0, 0, act.key, act.mods, true);
        wait(act.key == 0xff0d || act.mods ? 1200 : 250, 400, 7000);
        break;
    case Act::Scroll: {
        if (!a.w) return webAgentRefuse("look first");
        const double sx = at.w ? x : a.winW / 2.0, sy = at.w ? y : a.winH / 2.0;
        a.asked = std::clamp(act.pages * a.h / a.gain, -kMaxScroll, kMaxScroll);
        if (!host.windowScroll(a.win, sx, sy, 0, a.asked, false, true, true)) return webAgentRefuse("it can't be scrolled now");
        a.stage = WebAgent::Lifting;
        wait(200, 250, 3000);
        break;
    }
    }
}

bool Interface::webAgentTimer(ms_handle t) {
    if (!t || !webAgent_ || webAgent_->timer != t) return false;
    const auto a = webAgent_;
    a->timer = 0;
    if (a->content) return webAgentAnswer(a->serial, "timeout"), true;
    webAgentTick();
    // Idle: only to see the lock, the limits and the windows.
    if (webAgent_ == a && !a->timer) a->timer = host.timerStart(a->stage == WebAgent::Idle && a->ready ? 400 : a->stage == WebAgent::Talking ? 150 : kTickMs, false);
    return true;
}

void Interface::webAgentTick() {
    WebAgent &a = *webAgent_;
    const uint64_t now = host.timeMs();
    if (host.sessionLocked()) return webAgentEnd("locked", false);
    if (!onScreen(a.conn)) return webAgentEnd("not-on-screen", false);
    if (a.stage != WebAgent::Talking && now - a.startedMs > webagent::kMaxMs) return webAgentEnd("too-long", false);
    const bool there = webAgentWindow();
    webAgentPageOnly();
    if (a.stage == WebAgent::Opening) return webAgentOpening(there);
    if (!a.app.empty() && a.ready && !there) {  // closed: by the person, or it was done
        if (!a.goneMs) a.goneMs = now;
        if (now - a.goneMs <= (a.chrome || a.closing ? 0 : kRepickMs)) return;
        const bool idle = a.stage != WebAgent::Settling && a.stage != WebAgent::Held && a.stage != WebAgent::Lifting && a.stage != WebAgent::Reading;
        if (a.stage == WebAgent::Asking || a.stage == WebAgent::Talking) return webAgentEnd("window-closed", false);
        if (!webAgentFallBack()) return webAgentEnd("window-closed", false);
        a.silent = idle;
        return;
    }
    if (!a.ready) {
        if (!there) {
            if (now - a.startedMs > kWindowMs) webAgentEnd(a.app.empty() ? "no-browser" : "no-window", true);
            return;
        }
        if (!webAgentBare()) {
            if (now - a.startedMs > kBareMostMs + 4000) webAgentEnd("no-page", false);
            return;
        }
        a.ready = true;
        a.stage = WebAgent::Idle;
        webAgentGather();  // before its first look
        webAgentVeil();
        webAgentPill();
        return reply(a.conn, std::string("EVENT:WEB_AGENT_READY {\"pictures\":") + (a.pictures ? "true" : "false") + ",\"name\":" + json::quote(a.appName) + "}");
    }
    if (!webAgentRests()) webAgentGather();
    if (a.stage == WebAgent::Talking) return webAgentTalkTick();
    if (a.stage == WebAgent::Held) {
        if (!webAgentHeld().empty() && now - a.heldMs < kHeldMs) return webAgentPill();
        return webAgentRun(false);
    }
    if (a.hintMs && now - a.hintMs > kHintMs) a.hintMs = 0, webAgentPill();
    if (a.stage == WebAgent::Lifting && now - a.actMs >= kLiftMs) {
        host.windowScroll(a.win, 0, 0, 0, 0, false, false, true);  // the focus goes back; no fling
        a.stage = WebAgent::Settling;
    }
    if (a.stage != WebAgent::Settling) return;
    if (const std::string why = webAgentBarred(); !why.empty()) return webAgentRefuse(why);
    if (!webAgentBare()) {
        if (now - a.actMs > kBareMostMs) webAgentRefuse("the browser doesn't show the page alone: the agent isn't given the rest of it");
        return;
    }
    host.windowDamage(a.win, webAgentDamage_);
    // A blinking caret isn't the page.
    if (std::any_of(webAgentDamage_.begin(), webAgentDamage_.end(), [](const ms_rect &r) { return r.w > 4 || r.h > 60; })) a.quietMs = now;
    const uint64_t took = now - a.actMs;
    if (took < a.maxMs && (took < a.minMs || now - a.quietMs < a.quietFor)) return;
    if (a.full && a.act.what == Act::Key && a.act.key == webagent::kCloseTab && a.act.mods && !a.tabs.closed(world.windows.at(a.win).title)) return webAgentEnd("another-tab", false);
    webAgentRead();
}

// The window as it is now, to the program that reads it.
void Interface::webAgentRead() {
    WebAgent &a = *webAgent_;
    a.cursor = host.cursorKind();
    std::vector<uint8_t> px;
    ms_rect r{};
    const Window &win = world.windows.at(a.win);
    double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    if (const OutputInfo *o = world.extraOutput(win.output)) scale = o->scale;
    if (!host.windowReadOpen(a.win, px, r, scale) || r.w <= 0 || r.h <= 0 || px.size() < size_t(r.w) * size_t(r.h) * 4 || px.size() > kMaxPixels)
        return webAgentRefuse("the window can't be read");
    int w = r.w, h = r.h;
    const ms_rect own = windowBox(win);
    const auto px1 = [&](int logical) { return int(std::lround(logical * scale)); };
    const ms_rect seen{r.x, r.y, int(std::lround(r.w / scale)), int(std::lround(r.h / scale))};
    ms_rect all = seen;
    const bool same = a.file && own.w == a.winW && own.h == a.winH && scale == a.scale;
    // A menu may reach out of the window: this picture and the last one on the same ground, so what stayed keeps its name.
    if (same && (seen.x != a.all.x || seen.y != a.all.y || w != a.w || h != a.h)) {
        all = bothOf(seen, a.seen);
        const int W = std::max({px1(all.w), px1(seen.x - all.x) + w, 1}), H = std::max({px1(all.h), px1(seen.y - all.y) + h, 1});
        if (size_t(W) * size_t(H) * 4 > kMaxPixels) return webAgentRefuse("the window can't be read");
        px = laid(px, w, h, px1(seen.x - all.x), px1(seen.y - all.y), W, H);
        const int dx = px1(a.all.x - all.x), dy = px1(a.all.y - all.y);
        a.px = laid(a.px, a.w, a.h, dx, dy, W, H);
        a.page.shift(dx, dy, W, H);
        a.all = all, a.w = w = W, a.h = h = H;
        a.file = std::make_shared<capture::Fd>(capture::fileOf(a.px.data(), a.px.size()));
        if (!*a.file) return webAgentRefuse("out of memory");
    }
    if (!same) a.page.clear();
    auto file = std::make_shared<capture::Fd>(capture::fileOf(px.data(), size_t(w) * size_t(h) * 4));
    if (!*file) return webAgentRefuse("out of memory");
    // A part asked for is read again whatever was known of it.
    Box again;
    if (a.act.what == Act::Read) {
        if (const Item *i = a.page.find(a.act.id)) again = i->at;
        else if (a.act.box) again = Box{int(a.act.box->x * scale), int(a.act.box->y * scale), int(a.act.box->w * scale), int(a.act.box->h * scale)};
        if (a.act.id && !again.w) again = Box{0, 0, w, h};
    }
    std::ostringstream line;
    line << "look " << scale << ' ' << w << ' ' << h << ' ' << again.x << ' ' << again.y << ' ' << again.w << ' ' << again.h << ' ' << (same ? 1 : 0);
    const capture::Fd known = capture::fileOf(a.page.text().data(), a.page.text().size());
    a.stage = WebAgent::Reading;
    const uint64_t serial = a.serial, on = a.win;
    auto done = [this, serial, on, file, again, w, h, scale, seen, all, own, px = std::move(px)](capture::Heard &heard) mutable {
        const auto a = webAgent_;
        if (!a || a->serial != serial || a->stage != WebAgent::Reading) return;
        if (a->win != on) return webAgentRefuse("the window went away: look again");
        std::istringstream said(heard.line);
        std::string what;
        int rows = 0, dy = 0;
        said >> what >> rows >> dy;
        webagent::Change change;
        const std::string text = heard.what == capture::Heard::Line && what == "looked" ? capture::bytesOf(heard.files[0], 1 << 20) : std::string();
        if (what != "looked" || said.fail() || (rows && text.empty()) || !a->page.take(text, rows, dy, w, h, change)) {
            host.warn("web agent: not read: " + capture::plain(heard.line));
            return webAgentRefuse("the text couldn't be read" + (what == "failed" ? ": " + capture::plain(heard.line.substr(7)) : std::string()));
        }
        a->w = w, a->h = h, a->scale = scale, a->seen = seen, a->all = all, a->winW = own.w, a->winH = own.h;
        a->px = std::move(px);
        a->file = file;
        if (const auto w = world.windows.find(on); a->full && w != world.windows.end() && a->act.what != Act::Click && a->act.what != Act::Key && host.timeMs() > a->ledMs &&
                                                   a->tabs.strange(w->second.title) && change.gone.size() * 2 > a->page.items().size()) {
            a->stranger = true;
            a->allowed = "go on with another page";
            ui::NoticeSpec spec;
            spec.icon = "travel_explore";
            spec.title = "Let the agent go on with this page?";
            spec.body = "\"" + webagent::plainLine(w->second.title, 100) + "\"\n\nIt came in front by itself, not by a link the agent clicked. The agent hasn't been told what is on it.\n\nIts task: \"" + webagent::plainLine(a->task, 160) + "\"";
            spec.buttons = {{"allow", "Allow"}, {"deny", "Stop the agent"}};
            return webAgentCard(std::move(spec));
        }
        if (a->act.what == Act::Scroll && webAgentScrolled(change, dy)) return;
        if (a->act.what == Act::Hover) a->page.pointed(a->act.id, change.fresh, scale);
        if (a->after) {
            a->sofar = change;
            a->act = *std::exchange(a->after, std::nullopt);
            return webAgentRun(false);
        }
        if (a->act.what == Act::Click && a->sofar.any()) change = webAgentBoth(change);
        webAgentSay(change, again);
    };
    if (same) captureJob(line.str(), {file->fd, a.file->fd, known.fd}, std::move(done));
    else captureJob(line.str(), {file->fd}, std::move(done));
}

// After a scroll: what a unit of it does to this page. The first is a short one; the rest of the way goes with what it told. True: it goes on.
bool Interface::webAgentScrolled(webagent::Change &c, int dy) {
    WebAgent &a = *webAgent_;
    host.debug("web agent: scroll " + std::to_string(a.asked) + " moved it " + std::to_string(dy) + " px (" + std::to_string(a.gain) + " a unit so far)");
    if (dy * a.asked > 0) {
        const double gain = std::clamp(double(dy) / a.asked, 0.2, 60.0);
        // Less than before is the page's end more often than another gain: only twice in a row is it one. (Taken for one, the next would go too far, past things unseen.)
        const bool less = a.measured && gain < a.gain * 0.8;
        if (!less || a.less) a.gain = less ? std::max(gain, a.less) : gain;
        a.less = less && !a.less ? gain : 0;
    } else if (c.gone.size() > a.page.items().size() / 2) {
        a.gain = kGain, a.measured = false;  // too far to tell: shorter again
        return false;
    }
    if (!std::exchange(a.measured, dy != 0) && dy) {
        const double left = a.act.pages * a.h - dy;
        if (left * dy > 0 && std::abs(left) > a.h * 0.05 && webAgentBarred().empty()) {
            a.sofar = c;
            a.act.pages = left / a.h;
            a.act.id = 0, a.act.box.reset();
            webAgentRun(true);
            return true;
        }
    }
    if (a.sofar.any()) c = webAgentBoth(c);
    return false;
}

// What an act in two steps did: `sofar`, then `c`.
webagent::Change Interface::webAgentBoth(const webagent::Change &c) {
    webagent::Change all = std::exchange(webAgent_->sofar, {});
    all.scrolled += c.scrolled;
    for (const Item &g : c.gone)
        if (!std::erase(all.fresh, g.id)) all.gone.push_back(g);
    all.fresh.insert(all.fresh.end(), c.fresh.begin(), c.fresh.end());
    all.parts = c.parts;
    return all;
}

// The answer to an act: what the window shows, all of it, and what became different.
void Interface::webAgentSay(const webagent::Change &c, const Box &again) {
    WebAgent &a = *webAgent_;
    const double s = a.scale;
    const auto box = [&](const Box &b) {
        return "[" + std::to_string(int(b.x / s)) + "," + std::to_string(int(b.y / s)) + "," + std::to_string(std::max(1, int(b.w / s))) + "," + std::to_string(std::max(1, int(b.h / s))) + "]";
    };
    std::ostringstream o;
    const Window &w = world.windows.at(a.win);
    if (a.full) {
        const bool back = a.act.what == Act::Key && a.act.key == 0xff51 && a.act.mods;
        if (back) a.tabs.back(a.title, w.title, c.gone.size() * 3 > a.page.items().size() + c.gone.size());
        else if (!a.title.empty() && !(a.act.what == Act::Key && a.act.key == webagent::kCloseTab)) a.tabs.clicked(a.title, w.title);
        a.tabs.seen(w.title);
        if (a.act.what == Act::Click || a.act.what == Act::Key) a.ledMs = host.timeMs() + (webagent::sameTitle(a.title) == webagent::sameTitle(w.title) ? kSlowMs : kLateMs);
    }
    o << "{\"title\":" << json::quote(webagent::plainLine(w.title, 200)) << ",\"size\":[" << int(a.w / s) << ',' << int(a.h / s) << "],\"focused\":" << (w.focused() ? "true" : "false");
    if (!a.app.empty()) o << ",\"app\":" << json::quote(a.appName) << ",\"browser\":" << (a.chrome ? "true" : "false");
    if (a.full) o << ",\"page\":true" << (a.tabs.own() ? ",\"tab\":true" : "");
    if (a.closing) o << ",\"closed\":" << (world.windows.count(a.closing) ? "false" : "true");
    if (a.act.what == Act::Hover) o << ",\"cursor\":\"" << cursorName(a.cursor) << '"';
    if (std::exchange(a.switched, false) && a.acts > 1) o << ",\"new_window\":true";
    if (!a.allowed.empty()) o << ",\"asked\":" << json::quote(a.allowed);
    if (a.secret || a.page.secrets()) o << ",\"secret\":true";
    if (c.scrolled) o << ",\"scrolled\":" << int(c.scrolled / s);
    o << ",\"items\":[";
    const char *sep = "";
    for (const Item &i : a.page.items()) {
        o << sep << "{\"id\":" << id(i.id) << ",\"kind\":\"" << (i.kind == Item::Line ? "line" : i.kind == Item::Button ? "button" : i.kind == Item::Field ? "field" : "icon") << "\",\"at\":" << box(i.at)
          << ",\"sure\":" << i.confidence << ",\"text\":" << json::quote(i.words);
        if (!i.shape.empty()) o << ",\"looks\":" << json::quote(i.shape);
        o << '}';
        sep = ",";
    }
    o << "],\"new\":[";
    sep = "";
    for (const int n : c.fresh) o << std::exchange(sep, ",") << id(n);
    o << "],\"gone\":[";
    sep = "";
    for (const Item &i : c.gone) o << std::exchange(sep, ",") << "{\"id\":" << id(i.id) << ",\"text\":" << json::quote(i.words) << '}';
    o << "],\"changed\":[";
    sep = "";
    for (const Box &b : c.parts) o << std::exchange(sep, ",") << box(b);
    o << ']';
    if (again.w) {
        o << ",\"read\":[";
        sep = "";
        for (const Item &i : a.page.items())
            if (again.holds(i.at.cx(), i.at.cy())) o << std::exchange(sep, ",") << id(i.id);
        o << ']';
    }
    const std::string head = "EVENT:WEB_AGENT_DID " + std::to_string(a.n) + " " + o.str();
    if (a.act.what != Act::Picture && !(a.act.see && a.pictures)) {
        a.stage = WebAgent::Idle;
        webAgentPill();
        return reply(a.conn, head + "}");
    }
    // A part, or the window; what has no words of its own is marked with its number.
    const Item *on = a.act.what == Act::Picture ? a.page.find(a.act.id) : nullptr;
    Box part = on ? on->at : a.act.what == Act::Picture && a.act.box ? Box{int(a.act.box->x * s), int(a.act.box->y * s), int(a.act.box->w * s), int(a.act.box->h * s)} : Box{};
    if (part.w > a.w * 3 / 4 && part.h > a.h * 3 / 4) part = {};
    std::ostringstream line;
    line << "view " << (part.w ? 1000 : 1400) << " 0 " << a.w << ' ' << a.h << ' ' << a.w * 4 << ' ' << part.x << ' ' << part.y << ' ' << part.w << ' ' << part.h << " 0 0 0 0";
    std::string marks;
    for (const Item &i : a.page.items())
        if ((i.kind == Item::Icon || i.kind == Item::Field || i.words.size() < 3) && (!part.w || (part.holds(i.at.x, i.at.y) && !(on && on->id == i.id))))
            marks += std::to_string(i.id) + ' ' + std::to_string(i.at.x - part.x) + ' ' + std::to_string(i.at.y - part.y) + ' ' + std::to_string(i.at.w) + ' ' + std::to_string(i.at.h) + '\n';
    const capture::Fd marked = capture::fileOf(marks.data(), marks.size());
    const uint64_t serial = a.serial;
    captureJob(line.str(), {a.file->fd, marked.fd}, [this, serial, head](capture::Heard &heard) {
        const auto a = webAgent_;
        if (!a || a->serial != serial || a->stage != WebAgent::Reading) return;
        if (const std::string why = webAgentBarred(); !why.empty()) return webAgentRefuse(why);  // hidden meanwhile
        std::istringstream said(heard.line);
        std::string what;
        int w = 0, h = 0;
        off_t size = 0;
        if (!(said >> what >> w >> h) || what != "viewed" || heard.what != capture::Heard::Line || !heard.files[0] || !capture::sealed(heard.files[0].fd, size) || size > 16 << 20)
            return webAgentRefuse("no picture could be made");
        a->stage = WebAgent::Idle;
        webAgentPill();
        host.sendLineWithFd(a->conn, head + ",\"picture\":[" + std::to_string(w) + "," + std::to_string(h) + "]}", heard.files[0].fd);
    });
}

// `answer text|pictures|allow|deny`: the card's buttons, where the tests' mouse could press them too (a session with nothing to draw with has none).
std::string Interface::webAgentMsg(std::string_view arg) {
    if (!arg.empty() && !host.testInput()) return "test runs only";
    if (!webAgent_) return "no web agent";
    if (arg.rfind("talk ", 0) == 0) return webAgentTalkMsg(std::string(arg.substr(5)));
    if (arg.rfind("answer ", 0) == 0) return webAgentAnswer(webAgent_->serial, std::string(arg.substr(7))), "answered";
    const WebAgent &a = *webAgent_;
    std::ostringstream o;
    o << (a.live ? a.ready ? "browsing" : "starting" : "asking") << (a.pictures ? ", pictures too" : ", text only") << ", window " << a.win << ", " << a.acts << " acts, "
      << a.page.items().size() << " things on the page" << (a.stage == WebAgent::Asking ? ", asking about an act" : "") << (a.stage == WebAgent::Idle ? "" : ", busy");
    return o.str() + webAgentTalkMsg("") + "\npill " + agentPillMsg();
}

}  // namespace stillwater::iface
