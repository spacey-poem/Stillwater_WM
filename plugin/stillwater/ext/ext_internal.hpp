// ext/ internals: one loaded plugin (Instance), the objects it draws (Surface), the canvas lent
// for one paint. Only ext/*.cpp include this.
#pragma once

#include "ext/ext_host.hpp"
#include "plugins/draw.hpp"
#include "plugins/feeds.hpp"
#include "plugins/package.hpp"
#include "stillwater/plugin.hpp"
#include "stillwater/swr.h"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkM44.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class SkCanvas;

namespace stillwater::bar {
class BarStylePlugin;
}

namespace stillwater::ext {

namespace kit = ui::kit;
struct Instance;

// What a plugin draws and the canvas lent for one paint: the shared library's (plugins/draw.hpp).
using Surface = plugins::draw::Surface;
using Canvas = plugins::draw::Canvas;

struct Timer {
    Instance *inst = nullptr;
    uint32_t id = 0;
    bool repeat = false;
};

struct RuntimeRule {
    std::optional<std::string> appId, title;
    RuleEffect effect;
};

struct Instance final : plugins::draw::Owner {
    Host::Impl *host = nullptr;
    plugins::Package pkg;
    uint32_t perms = 0;  // granted and asked for
    // Confined (docs/plugins.md "Connected and confined packages"; plugins::confined): a third party's that
    // observes the desktop and has no way out. It gets the real theme and other widgets' snapshots.
    bool confined = false;
    // It may be told what the bar shows (app ids, titles): the scope as granted, not only asked for.
    bool seesDesktop() const { return confined && (perms & plugins::PermWmRead); }
    std::unique_ptr<plugins::SettingsStore> settings;
    std::string error;               // why it isn't running ("" running)
    // It has only bars, and none of them is in use: known to the registry, its code not loaded (Host::Impl::wake).
    bool asleep = false;
    uint64_t usedAt = 0;             // when it was last woken or asked something
    uint64_t loadMs = 0;             // how long its load and init took
    std::deque<std::string> logTail; // its last lines (msg plugin pkg log)
    std::map<uint32_t, ms_handle> timers;  // the plugin's timer id -> the host's
    uint32_t nextTimer = 1;
    std::map<uint32_t, RuntimeRule> rules;
    uint32_t nextRule = 1;
    std::vector<std::unique_ptr<Surface>> surfaces;
    std::vector<std::unique_ptr<desktop::DesktopWidgetPlugin>> cards;  // its desktop widgets' adapters
    std::map<std::string, std::string> faces;  // bar widget id -> "icon\tlabel\tbadge"
    // bar widget id -> its last bar-widget-host.publish (shareWithBars widgets only; confined bars read it)
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> published;
    // feed kind -> its last snapshot that passed checkFeed (manifest "publishes"; feeds.wit)
    plugins::FeedMap feeds;
    plugins::FeedMap appFeeds;       // what its app part published (plugins::readAppFeeds)
    int64_t appFeedsStamp = 0;       // that file's time as last read; 0 none
    std::set<std::string> feedNoted;  // kinds whose problem is in the log already
    std::vector<std::unique_ptr<bar::BarStylePlugin>> styles;  // its bar styles' registry entries
    int paletteStrikes = 0;     // palette calls past the ceiling
    bool paletteOff = false;    // three strikes: its rows stay out until it is reloaded
    bool paletteClashLogged = false;
    bool publishRefusedLogged = false;
    // system.act is only ever the answer to the person's input: each press, release, held motion, scroll or key its
    // popout gets allows one action within kActMs (a toolkit answers a click in its next paint), two at most together.
    static constexpr uint32_t kActMs = 500;
    uint32_t actsLeft = 0;
    uint64_t actsUntil = 0;
    void allowAct(uint64_t now) { actsLeft = std::min(2u, (now < actsUntil ? actsLeft : 0u) + 1), actsUntil = now + kActMs; }
    bool takeAct(uint64_t now) { return now < actsUntil && actsLeft > 0 ? (--actsLeft, true) : false; }
    std::set<std::string> actNoted;  // refusals in the log already
    std::string publisher;  // who signed the code that runs ("" nobody): its saved values are theirs
    std::string kvWhy;
    uint8_t kvKey[32]{};
    bool haveKvKey = false;
    uint64_t kvRetryAt = 0;

    Instance() = default;
    ~Instance() override;
    Instance(const Instance &) = delete;
    Instance &operator=(const Instance &) = delete;
    const std::string &id() const { return pkg.manifest.id; }
    bool ownsSurface(uint64_t cookie) const;
    const World &world() const;  // the host's mirror

    // plugins::draw::Owner
    Surface *surface(uint64_t cookie) const override;  // null unless one of its own
    const ui::Theme &theme() const override;
    bool blinded() const override { return !pkg.system && !confined; }  // a third party: the reference palette (draw.hpp)
    float windowRadius() const override;
    float scale() const override;
    ui::Gpu *gpu() const override;
    uint64_t nowMs() const override;
    std::string appIconPath(const std::string &appId) const override;
    swr_status call(const char *what, const std::function<swr_status()> &f) override;
    void log(int severity, const std::string &line) override;
    void frameWanted(Surface &s) override;
    void closeWanted(Surface &s) override;
    void keyboardChanged(Surface &s) override;
    bool startTextDrag(Surface &s, const std::string &text, const ui::kit::Box &box, float hotX, float hotY) override;
};

// The plugin's ctx (an Owner*, what the shared drawing callbacks take) back to its Instance.
inline Instance &instanceOf(void *ctx) { return static_cast<Instance &>(*static_cast<plugins::draw::Owner *>(ctx)); }
inline Instance &instanceOf(Surface &s) { return static_cast<Instance &>(*s.owner); }

// swr_str helpers.
using plugins::draw::S;
using plugins::draw::str;
inline std::string take(swr_buf &b) {
    std::string s = b.ptr ? std::string(b.ptr, b.len) : std::string();
    swr_buf_free(&b);
    return s;
}

// A call into the plugin: never nested (a call from inside one of its own callbacks is refused);
// a trap stops it (trapped()).
swr_status guarded(Instance &inst, const char *what, const std::function<swr_status()> &f);
// Its bar is about to be made: it runs now (true), can't (its error says why), or is still being compiled: the bar is
// made again once it is there (contributionsChanged).
bool wakeForBar(Instance &inst);
// The surface asked for a frame: its wake runs at the next display frame (about 16 ms).
void requestFrame(Instance &inst);

// ext_draw.cpp: the ui callbacks into the table (plugins/draw.hpp's).
void fillDrawCallbacks(swr_host &h);
// One paint of `s` into `ui`, `box` in ui's coordinates (its plugin object made on the first); false
// if the plugin is dead.
bool paintSurface(Surface &s, kit::Ui &ui, const kit::Box &box);
using plugins::draw::surfaceEvent;
using plugins::draw::surfaceKey;
// Bytes <-> lower-case hex (stashes in the interface layer's line stash).
std::string hex(std::string_view b);
std::string unhex(std::string_view h);
using plugins::draw::nextSurfaceSerial;
// Work for after the call in progress (a popout's close): Host's zero-delay timer.
void deferHost(Instance &inst);
// The desktop widget adapter for one of the plugin's declared widgets.
std::unique_ptr<desktop::DesktopWidgetPlugin> makeCard(Instance &inst, const plugins::DesktopWidgetDecl &d);
// A call failed with a trap: the plugin is dead; tell the host (its contributions go).
void trapped(Instance &inst, const char *what);
Env &envOf(Instance &inst);

}  // namespace stillwater::ext
