// Third-party plugins (ext/ext_host.hpp, docs/plugins.md): what ext::Env asks of the interface
// layer, and where the interface layer calls the host.
//
//   start      Interface's constructor, before the desktop (its widgets are the desktop's)
//   unload     onUnload, after the desktop has gone (it held the cards); each plugin's stash rides
//              in ours ("ext" lines) to the next version
//   windows    onWindow: rules as a window appears (floating, size, workspace, output, maximized),
//              then the wm-events; the tiling leaves a floated window alone (tiles())
//   keys       after every built-in binding and shortcuts.conf
//   palette    the native provider "Plugins": every command
//   msg        `msg plugin pkg ...`
#include "interface.hpp"

#include "ext/ext_host.hpp"
#include "plugins/package.hpp"
#include "services/launcher.hpp"
#include "styles/bar_style_registry.hpp"
#include "ui/bar_theme.hpp"
#include "util/icons.hpp"
#include "util/shortcuts.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/base/hero.hpp"
#include "shell_ui/bar/topbar.hpp"
#endif

#include <algorithm>
#include <cstdlib>
#include <set>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

namespace {

std::string shq(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

}  // namespace

class Interface::ExtEnv final : public ext::Env {
public:
    explicit ExtEnv(Interface &i) : i_(i) {}
    const World &world() const override { return i_.world; }
    uint64_t nowMs() const override { return i_.host.timeMs(); }
    ms_handle timerStart(uint32_t ms, bool repeat) override { return i_.host.timerStart(ms, repeat); }
    void timerCancel(ms_handle t) override { i_.host.timerCancel(t); }
    void log(int severity, const std::string &line) override {
        if (severity >= 3) i_.host.error(line);
        else if (severity == 2) i_.host.warn(line);
        else if (severity == 1) i_.host.info(line);
        else i_.host.debug(line);
    }
    uint32_t wmAction(uint32_t action, uint64_t window, uint64_t arg) override { return i_.extWmAction(action, window, arg); }
    uint32_t wmSetGeometry(uint64_t window, int32_t x, int32_t y, int32_t w, int32_t h) override {
        auto it = i_.world.windows.find(window);
        if (it == i_.world.windows.end() || !it->second.mapped()) return 1;
        if (!it->second.floating()) return 4;  // a tiled window's place is the tiling's
        i_.host.item(it->second.surface, Item().rect(x, y, w, h).configure(w, h));
        return 0;
    }
    uint32_t wmActivateWorkspace(uint32_t index) override {
        i_.host.activateWorkspace(index);
        return 0;
    }
    uint32_t wmSetOverview(bool on) override {
        on ? i_.openOverview() : i_.closeOverview();
        return 0;
    }
    uint32_t notify(const std::string &app, const std::string &title, const std::string &body, const std::string &icon) override {
        return i_.notifyLocal(app, title, body, icon);
    }
    void notifyWithdraw(uint32_t id) override { i_.notifyLocalWithdraw(id); }
    void osd(const std::string &icon, const std::string &text, float level) override {
        // The OSD card shows a kind and a level; a plugin's text goes to the log until the OSD takes text.
        i_.host.info("plugin osd: " + icon + " " + text + (level >= 0 ? " " + std::to_string(int(level * 100)) + "%" : ""));
    }
    std::string launch(const std::string &desktopId) override { return i_.extLaunch(desktopId); }
    std::string openUrl(const std::string &url) override {
        i_.spawnUser("exec xdg-open " + shq(url));
        return {};
    }
    // stillwater-app: $STILLWATER_APP_BIN (a dev build), else the one on PATH (install.sh's).
    std::string startApp(const std::string &packageId, const std::string &appId, const std::vector<std::string> &args) override {
        const char *bin = std::getenv("STILLWATER_APP_BIN");
        std::string cmd = "exec " + shq(bin && *bin ? bin : "stillwater-app") + " " + shq(packageId) + " " + shq(appId);
        for (const std::string &a : args) cmd += " " + shq(a);
        i_.spawnUser(cmd);
        return {};
    }
    ms_handle appServiceStart(const std::string &packageId) override {
        const char *bin = std::getenv("STILLWATER_APP_BIN");
        return i_.host.processSpawn(svc::launcher::programCommand(bin && *bin ? bin : "stillwater-app", {"--service", packageId}), "plugin-app " + packageId);
    }
    void appServiceSignal(ms_handle process, int sig) override { i_.host.processSignal(process, sig); }
    std::string barStyleWanted() const override { return i_.pendingBarStyle_.empty() ? i_.settings_.barStyle : i_.pendingBarStyle_; }
    bool ownProcess() const override { return i_.host.apart(); }
    void precompileApps() override {
        if (::access("/run/stillwater-wasm.sock", F_OK) != 0) return;
        const char *bin = std::getenv("STILLWATER_APP_BIN");
        i_.spawnUser("exec " + shq(bin && *bin ? bin : "stillwater-app") + " --precompile");
    }
    bool barLaunch(const std::string &key, ui::hero::Launch &out) const override {
#ifndef MYSHELL_HAVE_SKIA
        (void)key, (void)out;
        return false;
#else
        if (!i_.skiaBar_) return false;
        // Its status button, else, for a shortcut (slot "shortcut"), its pinned button or the
        // control square, where its tile is.
        std::string at = "status:" + key;
        ms_rect r{};
        if (!i_.skiaBar_->targetRect(at, r)) {
            if (i_.quickIcon(key).empty()) return false;  // no enabled plugin's shortcut
            at = i_.extShortcutKey(key);
            if (!i_.skiaBar_->targetRect(at, r)) return false;
        }
        out = i_.skiaBar_->launch(at);
        return true;
#endif
    }
    ui::hero::Launch launchAt(const std::string &key) const override {
#ifdef MYSHELL_HAVE_SKIA
        if (i_.skiaBar_) return i_.skiaBar_->launch(key);
#endif
        return {};
    }
    bool keyTaken(uint32_t mods, uint32_t sym) const override {
        for (const auto &b : i_.shortcuts_)
            if (shortcuts::matches(b, sym, mods)) return true;
        return false;
    }
    std::string appIconPath(const std::string &appId) const override { return iconPathFor(appId); }
    ui::Gpu *gpu() override { return i_.gpu_; }
    const ui::Theme &theme() const override {
        if (const int64_t s = ui::themeStamp(); s != stamp_) {
            stamp_ = s;
            ui::Theme t;
            if (ui::loadTheme(t)) theme_ = t;
        }
        return theme_;
    }
    float windowRadius() const override { return i_.look_.windowRadius > 0 ? i_.look_.windowRadius : 18.f; }
    float scale() const override { return i_.world.output.scale > 0 ? float(i_.world.output.scale) : 1.f; }
    std::vector<ext::SystemItem> systemRead(const std::string &part) override { return i_.extSystemRead(part); }
    std::string systemCover(const std::string &player) override { return i_.extSystemCover(player); }
    void systemAct(const std::string &action, const std::string &target, double value) override { i_.extSystemAct(action, target, value); }
    void contributionsChanged() override { i_.extContributionsChanged(); }
    void barChanged() override { i_.skiaBarSync(); }
    void popoutsChanged() override { i_.skiaBarSync(); }
    const stillwater::Host &msHost() const override { return i_.host; }
    ui::Dnd *dnd() override { return &i_.dnd(); }

private:
    Interface &i_;
    mutable ui::Theme theme_;
    mutable int64_t stamp_ = -1;
};

void Interface::extStart() {
    if (ext_) return;
    extEnv_ = new ExtEnv(*this);
    ext_ = new ext::Host(*extEnv_);
    if (!ext::Host::available()) {
        host.info("plugins: off (" + ext::Host::unavailableReason() + ")");
        return;
    }
    ext_->start(extStash_);
    for (const auto &[process, package] : extProcesses_) ext_->processOpen(process, package);
    extProcesses_.clear();
    extStash_.clear();
    scratchpadMigrate();
}

// The old built-in scratchpad's pages (svc::ScratchStore: scratchpad.json) into the scratchpad
// plugin's storage, in the form its app reads (packages/scratchpad/src/pages.rs): key "index" =
// "v1", the current page's id, then one id per line; key "page/<id>" = its text. Once: only while
// the plugin has no index yet, and only for an account whose old file has pages with text.
void Interface::scratchpadMigrate() {
    if (!ext_ || !ext_->hasApp(kScratchpadPackage, "scratchpad")) return;
    const std::string dir = plugins::dataDir(kScratchpadPackage) + "/storage";
    auto keyPath = [&](const std::string &key) {
        static const char *hexd = "0123456789abcdef";
        std::string name;
        for (unsigned char c : key) name += hexd[c >> 4], name += hexd[c & 15];
        return dir + "/" + name;
    };
    std::error_code ec;
    if (std::filesystem::exists(keyPath("index"), ec)) return;
    svc::ScratchStore old;
    old.load();
    std::vector<const svc::ScratchStore::Note *> pages;
    for (const auto *n : old.pages())
        if (!n->text.empty() && n->id.size() < 200) pages.push_back(n);
    if (pages.empty()) return;
    std::filesystem::create_directories(dir, ec);
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all, ec);
    auto put = [&](const std::string &key, const std::string &value) {
        const std::string path = keyPath(key);
        const std::string tmp = path + ".tmp";
        std::ofstream(tmp, std::ios::binary | std::ios::trunc) << value;
        std::filesystem::permissions(tmp, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, ec);
        std::filesystem::rename(tmp, path, ec);
    };
    std::string index = "v1\n";
    std::string current = old.currentId();
    if (std::none_of(pages.begin(), pages.end(), [&](const auto *n) { return n->id == current; })) current = pages.front()->id;
    index += current + "\n";
    for (const auto *n : pages) {
        put("page/" + n->id, n->text);
        index += n->id + "\n";
    }
    put("index", index);  // last: a crash before it leaves nothing half-carried
    host.info("scratchpad: " + std::to_string(pages.size()) + " page(s) carried over from " + old.path());
}

void Interface::extUnload(std::ostream &o) {
    if (!ext_) return;
    // A plugin's bar first: its stash is the plugin's to give (skiaBarUnload would be too late).
    if (skiaBar_ && ext::Host::ownsBar(skiaBar_)) {
        o << "skiabar\t" << skiaBarCarried(skiaBar_->stash()) << '\n';
        skiaBar_.drop(!host.apart());  // in the core the next version adopts its canvas
    }
    std::istringstream in(ext_->unload());
    for (std::string line; std::getline(in, line);) o << "ext\t" << line << '\n';
    delete ext_;
    ext_ = nullptr;
    delete extEnv_;
    extEnv_ = nullptr;
}

bool Interface::extTimer(ms_handle t) {
    if (t && t == extPaletteTimer_) {
        extPaletteTimer_ = 0;
        extPaletteRefresh();
        return true;
    }
    return ext_ && ext_->timer(t);
}

void Interface::extProcessOpen(ms_handle process, const std::string &package) {
    if (ext_ && ext::Host::available()) ext_->processOpen(process, package);
    else extProcesses_[process] = package;  // this version's plugins aren't up yet
}

bool Interface::extProcessExit(ms_handle process, int32_t status) {
    return extProcesses_.erase(process) != 0 || (ext_ && ext_->processExit(process, status));
}

void Interface::extPoll() {
    if (ext_) ext_->poll();
    if (appsIconPending_ && gpu_) sessionAppsSync();  // a glyph icon that had nothing to draw with
}

// A window has just appeared (not mapped yet): the plugins' rules for it.
void Interface::extWindowAdded(const Window &w) {
    if (!ext_) return;
    // An app's floating window started from a bar button opens out of it (rulesFor uses the opener up).
    if (auto a = ext_->appPlace(w, false); a && !a->pip) appMorphNote(w, *a);
    const ext::RuleEffect e = ext_->rulesFor(w);
    if (!e.any()) return;
    host.info("plugins: rules for window " + std::to_string(w.id) + " (" + w.appId + ")");
    if (e.floating && *e.floating && !w.floating()) host.setFloating(w.id, true);
    if (e.workspace && !(e.floating && *e.floating)) extRuleWorkspace_[w.id] = *e.workspace;
    if (e.output) {
        for (const auto &o : world.outputs)
            if (o.name == *e.output && !o.primary) extRuleOutput_[w.id] = o.id;
    }
    if (e.size) extRuleSize_[w.id] = {int32_t(std::lround(e.size->first)), int32_t(std::lround(e.size->second))};
    if (e.size && e.position) extRulePos_[w.id] = {int32_t(std::lround(e.position->first)), int32_t(std::lround(e.position->second))};
    if (e.maximized && *e.maximized) host.setMaximized(w.id, true);
}

// After the tiling has seen it: a rule's size (a floating window, centred) and output, once it maps.
void Interface::extWindow(uint32_t what, const Window &w) {
    if (!ext_) return;
    if (what == MS_REMOVED) {
        // An app window with place "last": where it was is where it opens next (a PiP-layer one is
        // remembered by its role, roles/pip.cpp, as it is moved).
        if (auto a = ext_->appPlace(w, false); a && a->remember && !a->pip && w.rect.w > 0) ext_->rememberPlace(w.appId, w.rect);
        extRuleWorkspace_.erase(w.id);
        extRuleOutput_.erase(w.id);
        extRuleSize_.erase(w.id);
        extRulePos_.erase(w.id);
    } else {
        if (auto s = extRuleSize_.find(w.id); s != extRuleSize_.end() && extKeepsFloating(w.id)) {
            const ms_rect u = world.output.usable.w > 0 ? world.output.usable : world.output.rect;
            const int32_t sw = std::min(s->second.first, std::max(1, u.w)), sh = std::min(s->second.second, std::max(1, u.h));
            int32_t x = u.x + (u.w - sw) / 2, y = u.y + (u.h - sh) / 2;
            if (auto p = extRulePos_.find(w.id); p != extRulePos_.end()) {  // beside the button that started it
                x = p->second.first, y = p->second.second;
                extRulePos_.erase(p);
            }
            host.item(w.surface, Item().rect(x, y, sw, sh).configure(sw, sh));
            extRuleSize_.erase(s);
        }
        if (auto o = extRuleOutput_.find(w.id); o != extRuleOutput_.end() && w.mapped()) {
            const uint32_t id = o->second;
            extRuleOutput_.erase(o);
            moveToOutput(w.id, id);
        }
    }
    ext_->windowEvent(what, w);
}

void Interface::extWorkspaces(uint32_t active) {
    if (ext_) ext_->workspaceEvent(active);
}

bool Interface::extKeepsFloating(uint64_t id) const { return ext_ && ext_->keepsFloating(id); }

// A rule's workspace for a new window (placeNewWindow), consumed.
bool Interface::extTakeRuleWorkspace(uint64_t id, uint32_t &ws) {
    auto it = extRuleWorkspace_.find(id);
    if (it == extRuleWorkspace_.end()) return false;
    ws = it->second;
    extRuleWorkspace_.erase(it);
    return true;
}

bool Interface::extKey(uint32_t sym, uint32_t mods) { return ext_ && ext_->key(sym, mods); }

bool Interface::extPopoutKey(uint32_t sym, uint32_t mods) {
    if (!ext_ || !ext_->popoutOpen()) return false;
    if (ext_->popoutKey(sym, mods, host.keyChar())) return true;
    return stripMenuBeside(sym);
}

uint32_t Interface::extWmAction(uint32_t action, uint64_t window, uint64_t arg) {
    auto it = world.windows.find(window);
    if (it == world.windows.end()) return 1;  // no-such-window
    switch (action) {
    case 0: host.activate(window); return 0;
    case 1: closeWindow(window); return 0;
    case 2: host.setMinimized(window, arg != 0); return 0;
    case 3: host.setMaximized(window, arg != 0); return 0;
    case 4: host.setFullscreen(window, arg != 0); return 0;
    case 5: host.setFloating(window, arg != 0); return 0;
    case 6:
        // Never the home workspace (0), as MOVE_WINDOW_TO_WORKSPACE.
        if (arg < 1 || arg >= world.workspaces.count || agentBars(window, uint32_t(arg))) return 2;
        host.moveToWorkspace(window, uint32_t(arg));
        return 0;
    default: return 4;
    }
}

std::string Interface::extLaunch(const std::string &desktopId) {
    auto cat = apps_ ? apps_->get() : nullptr;
    if (!cat) return "the app list isn't read yet";
    const svc::AppEntry *app = cat->findLoose(desktopId);
    if (!app || app->exec.empty()) return "no app " + desktopId;
    launchApp(app->id, "");
    return {};
}

void Interface::extContributionsChanged() {
    sessionAppsSync();  // the apps of the packages on now: the app list, its icons, zmyshell_apps_v1
    styleSeen_ = 0;
    barStylesFromPlugins();
    desktopWidgetsSync();
    if (palette_) paletteNativeRefresh("plugin.ext");
    extPaletteSchedule();  // a plugin's group came or went
}

// ---- the plugins' own palette groups (sdk/wit/palette.wit) ----
// Asked a moment after the palette has opened (its first answer is the system's, never waiting on
// a plugin), each call timed by ext::Host against the palette's ceiling. Rows come in as providers
// "ext.<package id>" in the plugin's own group; the system's groups and words stay off limits.

void Interface::extPaletteSchedule() {
    if (!ext_ || !palette_ || extPaletteTimer_) return;
    extPaletteTimer_ = host.timerStart(1, false);
}

void Interface::extPaletteRefresh() {
    if (!ext_ || !palette_ || !paletteModel_) return;
    const auto groups = ext_->paletteGroups(paletteModel_->systemTitles(), paletteModel_->systemWords());
    std::set<std::string> live;
    bool changed = false;
    for (const ext::PaletteGroup &g : groups) {
        const std::string pid = "ext." + g.pkg;
        live.insert(pid);
        extPaletteMicros_[pid] = g.micros;
        if (auto old = extPaletteGroups_.find(pid); old != extPaletteGroups_.end() && old->second != g.group) paletteModel_->removeGroup(old->second);
        extPaletteGroups_[pid] = g.group;
        paletteModel_->addGroup(g.group, g.abbr);
        svc::NativeRows r;
        for (const ext::PaletteRow &row : g.rows) {
            svc::NativeEntry e{row.id, row.title, row.detail, row.icon, row.query ? "query:row" : "row"};
            if (row.parent.empty()) r.items.push_back(std::move(e));
            else r.children[row.parent].push_back(std::move(e));
        }
        const std::string line = svc::paletteProviderLine(pid, g.group, r);
        std::string &last = extPaletteLines_[pid];
        if (line == last) continue;
        last = line;
        changed = paletteModel_->feed(line) || changed;
    }
    for (auto it = extPaletteLines_.begin(); it != extPaletteLines_.end();) {
        if (live.count(it->first)) {
            ++it;
            continue;
        }
        changed = paletteModel_->feed("drop " + svc::paletteEnc(it->first)) || changed;
        if (auto g = extPaletteGroups_.find(it->first); g != extPaletteGroups_.end()) paletteModel_->removeGroup(g->second), extPaletteGroups_.erase(g);
        extPaletteMicros_.erase(it->first);
        it = extPaletteLines_.erase(it);
    }
    if (!changed) return;
    palette_->modelChanged();
    paletteUiRefresh();
}

// A plugin's row was picked: the plugin is told (it may start one of its own apps).
void Interface::extPalettePick(const std::string &pkg, const std::string &item, const std::string &action) {
    if (!ext_) return;
    const std::string query = action.rfind("query:row:", 0) == 0 ? action.substr(10) : std::string();
    if (const std::string err = ext_->paletteActivate(pkg, item, query); !err.empty()) host.warn("plugin palette " + pkg + ": " + err);
}

std::string Interface::extPaletteMsg() const {
    std::string o;
    for (const auto &[pid, line] : extPaletteLines_) {
        auto g = extPaletteGroups_.find(pid);
        auto m = extPaletteMicros_.find(pid);
        o += pid + " (" + (g != extPaletteGroups_.end() ? g->second : "?") + "): answered in " +
             std::to_string(m != extPaletteMicros_.end() ? m->second : 0) + " us\n";
    }
    return o;
}

// The plugins' bar styles into the registry. The bar follows: one built from a style that went
// (its plugin stopped, was disabled or reloaded) is rebuilt as its family's built-in; the chosen
// style coming (back) is built again.
void Interface::barStylesFromPlugins() {
    if (!barStyles_) return;  // read when the registry is made
    barStyles_->setExternal(ext_ ? ext_->barStyles() : std::vector<bar::BarStylePlugin *>{}, "plugin");
    houseSoon(0);  // its icons for the apps come and go with it
    if (!pendingBarStyle_.empty() && std::chrono::steady_clock::now() < pendingBarStyleUntil_ && barStyles_->find(pendingBarStyle_)) {
        const std::string id = std::move(pendingBarStyle_);
        pendingBarStyle_.clear();
        host.info("bar style " + id + ": in force, as asked before its plugin came");
        if (setBarStyle(id, "")) packageStyleForBar(id);
        return;
    }
    const std::string want = settings_.barStyle;
    const bool pluginBar = skiaBar_ && ext::Host::ownsBar(skiaBar_);
    if (!pluginBarStyle(want) && !pluginBar) return;
    const bool here = barStyles_->find(want) != nullptr;
    // The bar in force is that style's own (not a style that went, nor the built-in standing in).
    const bool drawn = pluginBar && ext::Host::barStyleOf(skiaBar_) == want && here;
    if (here) barStyleAdopt(want);  // its thickness and way (gone: 0, the family's)
    else styleThickness_ = styleStrip_ = 0, styleFloats_ = false, styleRow_ = -1;
    applyReservedArea();
    // A plugin bar not that style's (its plugin went): the built-in; the built-in standing in for
    // a style that is here again: the style.
    if (!skiaBar_ || (pluginBar ? drawn : !here)) return;
    host.info(here ? "bar style " + want + ": drawn by its plugin" : "bar style " + want + ": its plugin is away, the built-in meanwhile");
    skiaBarRemake();
}

std::vector<stillwater::desktop::DesktopWidgetPlugin *> Interface::extDesktopWidgets() {
    return ext_ ? ext_->desktopWidgets() : std::vector<stillwater::desktop::DesktopWidgetPlugin *>{};
}

std::string Interface::extMsg(std::string_view args) {
    if (!ext_ || !ext::Host::available()) return "plugins are off: " + ext::Host::unavailableReason();
    return ext_->msg(args);
}

svc::NativeRows Interface::extPaletteRows() {
    svc::NativeRows r;
    if (!ext_) return r;
    for (const ext::Command &c : ext_->commands())
        r.items.push_back({c.qualified, c.title, c.plugin + (c.bound ? " · " + c.keys : ""), "extension", "run:" + c.qualified});
    return r;
}

void Interface::extPaletteActivate(const std::string &action) {
    if (!ext_ || action.rfind("run:", 0) != 0) return;
    if (const std::string err = ext_->run(action.substr(4), {}); !err.empty()) host.warn("plugin command " + action.substr(4) + ": " + err);
}

}  // namespace stillwater::iface
