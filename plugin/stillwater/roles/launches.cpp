// Launches and their windows. Each app the session starts runs in a systemd scope of its own
// (services/launcher.cpp); every process it forks stays in that cgroup, so a new window's client
// pid finds the launch it belongs to, whichever window maps first. A launch remembers its
// placement (LAUNCH_PLACEMENT here|new|offscreen) for its own first window only, and its later
// windows (a splash's main window, a launcher's game, a second toolbox) join the first for a
// short while. Without a user manager (no scopes) the window's app id stands in.

#include "interface.hpp"

#include "services/launcher.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace stillwater::iface {

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto kWaitFirst = std::chrono::seconds(60);   // for its first window (a slow start under memory pressure)
constexpr auto kWaitMore = std::chrono::seconds(10);    // for more windows after the first
constexpr auto kWaitBare = std::chrono::seconds(15);    // a bare LAUNCH_PLACEMENT

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (s.size() > 8 && s.compare(s.size() - 8, 8, ".desktop") == 0) s.resize(s.size() - 8);
    return s;
}
}  // namespace

Interface::Placement Interface::placementOf(const std::string &where) {
    return where == "here" ? Placement::Here : (where == "new" || where == "offscreen") ? Placement::New : Placement::Auto;
}

// LAUNCH_PLACEMENT here|new|offscreen|auto with no launch named: the next new window's (or the
// next launchApp's, which takes it over), for a little while.
void Interface::setLaunchPlacement(const std::string &where) {
    pendingLaunches_.erase(std::remove_if(pendingLaunches_.begin(), pendingLaunches_.end(),
                                          [](const PendingLaunch &l) { return l.scope.empty() && l.appIds.empty(); }),
                           pendingLaunches_.end());
    if (placementOf(where) == Placement::Auto) return;
    PendingLaunch l;
    l.placement = placementOf(where);
    l.quiet = where == "offscreen";
    l.until = Clock::now() + kWaitBare;
    pendingLaunches_.push_back(std::move(l));
}

Interface::PendingLaunch *Interface::anonymousLaunch() {
    const auto now = Clock::now();
    for (PendingLaunch &l : pendingLaunches_)
        if (l.scope.empty() && l.appIds.empty() && l.until > now) return &l;
    return nullptr;
}

void Interface::addLaunch(const std::string &scope, std::vector<std::string> appIds, const std::string &placement, const std::string &token) {
    PendingLaunch l;
    l.scope = scope;
    l.token = token;
    for (std::string &id : appIds)
        if (!id.empty()) {
            // A desktop id names its windows without ".desktop" (chrome-<app>-Default for a PWA).
            if (id.size() > 8 && lower(id.substr(id.size() - 8)) == ".desktop") id.resize(id.size() - 8);
            l.appIds.push_back(lower(id));
            // org.mozilla.firefox -> firefox too: many apps' app_id is the last part only.
            const size_t dot = l.appIds.back().rfind('.');
            if (dot != std::string::npos && dot + 1 < l.appIds.back().size()) l.appIds.push_back(l.appIds.back().substr(dot + 1));
        }
    if (!placement.empty()) {
        l.placement = placementOf(placement);
        l.quiet = placement == "offscreen";
    } else if (PendingLaunch *bare = anonymousLaunch()) {
        // The shell's LAUNCH_PLACEMENT, sent just before it asked for this launch: this one's now.
        l.placement = bare->placement;
        l.quiet = bare->quiet;
        bare->until = {};
    }
    if (l.scope.empty() && l.appIds.empty() && l.placement == Placement::Auto) return;
    l.until = Clock::now() + kWaitFirst;
    pendingLaunches_.push_back(std::move(l));
}

Interface::LaunchMatch Interface::takeLaunch(const Window &w) {
    const auto now = Clock::now();
    pendingLaunches_.erase(std::remove_if(pendingLaunches_.begin(), pendingLaunches_.end(),
                                          [&](const PendingLaunch &l) { return l.until <= now; }),
                           pendingLaunches_.end());
    LaunchMatch m;
    if (const uint64_t by = webAgentOpened(w)) return m.with = by, m.quiet = true, m;
    if (pendingLaunches_.empty()) return m;
    const std::string scope = svc::launcher::appScopeOf(w.pid);
    const std::string app = lower(w.appId);
    // The window's app id, and the desktop entry it belongs to (by id or name) as its launch named it.
    std::vector<std::string> names;
    if (!app.empty()) {
        names.push_back(app);
        if (auto cat = apps_ ? apps_->get() : nullptr)
            if (const svc::AppEntry *e = cat->findLoose(w.appId)) names.push_back(lower(e->key()));
    }
    auto named = [&](const PendingLaunch &l) {
        for (const std::string &n : names)
            if (std::find(l.appIds.begin(), l.appIds.end(), n) != l.appIds.end()) return true;
        return false;
    };
    // By scope (certain), then the sandbox's app id (a Flatpak leaves our scope for its own;
    // its sandbox names it by its desktop id), then the window's app id; the bare placement last.
    // A scope can hold several apps: a browser's PWAs are all windows of the browser's process,
    // in the scope it was started in, while each PWA launch hands over and exits. A launch that
    // names this window's app beats one that only shares its scope.
    PendingLaunch *hit = nullptr;
    if (!scope.empty())
        for (PendingLaunch &l : pendingLaunches_)
            if (l.scope == scope) hit = &l;
    if (hit && !named(*hit))
        for (PendingLaunch &l : pendingLaunches_)
            if (&l != hit && named(l)) hit = &l;
    if (!hit)
        if (const std::string sandboxApp = lower(Host::sandboxOf(w.sandbox).appId); !sandboxApp.empty())
            for (PendingLaunch &l : pendingLaunches_)
                if (std::find(l.appIds.begin(), l.appIds.end(), sandboxApp) != l.appIds.end()) hit = &l;
    if (!hit)
        for (PendingLaunch &l : pendingLaunches_)
            // (a single-instance app's window comes from its older process, in another scope)
            if (named(l)) hit = &l;
    if (!hit) hit = anonymousLaunch();
    if (!hit) return m;
    if (hit->firstWindow && hit->firstWindow != w.id) {
        // A later window of the same launch: with the first, if that is still tiled on the strip.
        auto first = world.windows.find(hit->firstWindow);
        if (first != world.windows.end() && first->second.mapped() && !first->second.output) m.with = hit->firstWindow;
        m.quiet = hit->quiet;
        return m;
    }
    m.placement = hit->placement;
    m.quiet = hit->quiet;
    if (hit->scope.empty() && hit->appIds.empty()) {
        hit->until = {};  // the bare one: once
    } else {
        hit->firstWindow = w.id;
        hit->placement = Placement::Auto;
        hit->until = now + kWaitMore;
    }
    return m;
}

// A window activates (xdg-activation). With a launch's token: that launch's window, even one
// from a process outside its scope (a single-instance app's older process, a D-Bus activated
// one). It is brought up, unless the launch was quiet (offscreen) and the window sits on a
// workspace not shown: then it stays where it was put. A client's own token (asked for from a
// click or key while it had focus: the core checked) always counts.
bool Interface::onWindowActivation(uint64_t window, uint32_t kind, std::string_view token) {
    if (kind != MS_ACTIVATION_LAUNCH || token.empty()) return true;
    const auto now = Clock::now();
    for (PendingLaunch &l : pendingLaunches_) {
        if (l.token != token || l.until <= now) continue;
        if (!l.firstWindow) {
            l.firstWindow = window;
            l.placement = Placement::Auto;
            l.until = now + kWaitMore;
        }
        auto w = world.windows.find(window);
        const bool hidden = w != world.windows.end() && !w->second.output && w->second.workspace != world.workspaces.active;
        if (l.quiet && hidden) {
            host.info("launch: window " + std::to_string(window) + " asked for focus; its launch is offscreen, left there");
            return false;
        }
        return true;
    }
    return true;  // the launch is over (60 s): an ordinary activation
}

std::string Interface::launchesStatus() {
    const auto now = Clock::now();
    std::ostringstream out;
    int n = 0;
    for (const PendingLaunch &l : pendingLaunches_) {
        if (l.until <= now) continue;
        ++n;
        out << (l.scope.empty() ? "(no scope)" : l.scope) << " ids=";
        for (size_t i = 0; i < l.appIds.size(); ++i) out << (i ? "," : "") << l.appIds[i];
        out << " placement=" << (l.placement == Placement::Here ? "here" : l.placement == Placement::New ? (l.quiet ? "offscreen" : "new") : "auto")
            << " first=" << l.firstWindow << (l.token.empty() ? "" : " token")
            << " for=" << std::chrono::duration_cast<std::chrono::seconds>(l.until - now).count() << "s\n";
    }
    if (!n) out << "no launches waiting\n";
    out << "active workspace " << world.workspaces.active << " of " << world.workspaces.count << "\n";
    // Each window's scope: what the launches go by.
    for (const auto &[id, w] : world.windows) {
        out << "window " << id << (w.focused() ? " (focused)" : "") << " ws=" << w.workspace << " pid=" << w.pid << xPidNote(id) << " app=" << w.appId << " scope=" << svc::launcher::appScopeOf(w.pid);
        if (const auto sb = Host::sandboxOf(w.sandbox)) out << " sandbox=" << sb.engine << ":" << sb.appId;
        if (auto d = dialogs_.find(id); d != dialogs_.end()) out << " owner=" << d->second.owner << "(" << ownerByName(d->second.by) << ")";
        if (w.floating()) out << " floating";
        out << "\n";
    }
    return out.str();
}

}  // namespace stillwater::iface
