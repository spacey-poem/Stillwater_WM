// The interface layer's entry point: setup, what survives a reload, and the
// world's events fanned out to the parts.

#include "interface.hpp"
#include "glue/picture_program.hpp"
#include "util/tile_capacity.hpp"
#include "util/qsettings_ini.hpp"
#include "shell_ui/base/dnd.hpp"
#include "util/icons.hpp"
#include "util/pe_icon.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "ui/bar_theme.hpp"  // ui::setDarkOverride: the Skia UI follows the flag
#endif

#include <cstdio>
#include "plugins/storage_client.hpp"
#include <cstdlib>
#include <iomanip>
#include <unistd.h>
#include <sstream>

#ifndef MYSHELL_PROTOCOLS_DIR
#define MYSHELL_PROTOCOLS_DIR "protocols"
#endif

namespace stillwater::iface {

namespace {
constexpr uint32_t kKeyF5 = 0xffc2;
// EVENT:WINDOWS_CHANGED at most this often: a burst of changes is one event.
constexpr uint32_t kWindowsEventMs = 16;
}  // namespace

Interface::Interface(const ms_host *h, std::string_view stash) : Plugin(h) {
#ifdef MYSHELL_HAVE_SKIA
    pictures::start([this](const std::string &what) { host.log(1, what); });
#endif
    stillwater::storage::takePass();  // before anything is started from here
    loadSettings();
    loadShortcuts();
    loadWorkspaceAssignments();
    loadPip();
    gameAppsLoad();
    pushInput();
    restore(stash);
    initColorScheme();
    appearanceApply(true);  // the look from TelemetryService.conf (protocols/settings.cpp)
    ++loads_;
    usageStart();
    const char *path = std::getenv("MYSHELL_WM_SOCKET");
    wmSocket_ = host.listen(path && *path ? path : "myshell-wm.sock");
    browserTabs_ = std::make_shared<svc::BrowserTabs>([this](uint64_t conn, std::string_view line) {
        host.sendLine(static_cast<ms_handle>(conn), line);
    });
    browserTabs_->setChangedCallback([this] {
        if (palette_) paletteNativeRefresh(svc::BrowserTabs::kPalettePid);
        skiaBarSync();
    });
    paletteNativeRefresh("");  // ipc/palette_native.cpp: the plugin's own providers (a stashed group's rows replaced)
    paletteRecentFeed();       // and its Recent
    tabsSocket_ = host.listen("myshell-browser-tabs.sock");
    layerShadowGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-layer-shadow-v1.xml", "zmyshell_layer_shadow_manager_v1", 4);
    settingsGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-settings-v1.xml", "zmyshell_settings_v1", 29);
    bgEffectGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/ext-background-effect-v1.xml", "ext_background_effect_manager_v1", 1);
    appMenuGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/kde-appmenu.xml", "org_kde_kwin_appmenu_manager", 2);
    autocorrectGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-autocorrect-v1.xml", "zmyshell_autocorrect_v1", 5);
    // Sandboxed clients (Flatpak) see only the app-facing ones; the rest reach the shell or
    // other clients (settings, shadows, hero, the app list, autocorrect, capture monitor).
    host.globalSandboxed(bgEffectGlobal_, true);
    host.globalSandboxed(appMenuGlobal_, true);
    startCaptureMonitor();
    shellBusStart();  // org.myshell.Shell, CommandPalette, the AppMenu registrar, PrivacyMonitor (ipc/shell_bus_glue.cpp)
    heroGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-hero-v1.xml", "zmyshell_hero_manager_v1", 5);
    appsGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-apps-v1.xml", "zmyshell_apps_v1", 1);
    // Windows come, go and fold away as the plugin draws them
    // (roles/window_motion.cpp), never by the core's fades; the overview is
    // ours too (roles/overview.cpp) where the core can take its geometry.
    setupOverview();
    const uint32_t take = (host.canReveal() ? MS_TAKE_SPAWN | MS_TAKE_MINIMIZE | MS_TAKE_CLOSE : 0u) | (ownsOverview_ ? static_cast<uint32_t>(MS_TAKE_OVERVIEW) : 0u);
    if (take) host.motionTakeover(take);
    if (lookRestored_) pushLook();
    else if (lensSet_) host.lensParams(lens_);
    startAdaptiveBrightness();
    brightnessStart();  // after it: the panel's level goes through it while it adapts
    timersInit();  // after what its settings drive (dark mode, adaptive brightness)
    if (!tiles_.empty()) pruneTimer_ = host.timerStart(0, false);
    // After a reload's replay has handed back the components still running.
    supervisorStartTimer_ = host.timerStart(0, false);
    applyReservedArea();
    kbdIdleArm(kbdIdleMs());  // counting from load (input restarts it)
    extStart();      // third-party plugins (glue/ext_glue.cpp): before the bar (a plugin's style may draw
                     // it) and the desktop (it shows their widgets)
    langInit();      // language packs & input sources (policy/languages.cpp): apply active XKB keymap
    skiaBarStart();  // the Skia top bar, if on (skia_bar.conf, or carried over a reload)
    desktopStart();  // the desktop (ui/desktop_glue.cpp), whatever the bar
    startHeartbeat();  // hung windows (policy/heartbeat.cpp)
    powerInhibitStart();  // hold logind's handle-power-key inhibitor outside the [2s, 5s) window
    kbdHwWatchStart();    // watch kernel brightness_hw_changed for built-in kbd Fn sync
    rotationStart();   // the screen turns with the machine (glue/rotation_glue.cpp)
    comebackStart();   // windows of a core before this one (glue/comeback_glue.cpp)
    houseStart();      // what follows files and the like (glue/housekeeping_glue.cpp)
    greeterEnsure();   // the compositor's own account: straight to the greeter
    host.info("myshell interface up (load #" + std::to_string(loads_) + ")");
}

// ---- surviving a reload ----------------------------------------------
// Connections (with their HELLO in the tag), protocol objects and the
// world come back by themselves (the requests sent on those objects don't).
// Ours to carry: the hitbox switches, what layer-shadow and settings said,
// the windows asking for blur, the load count. One record per line,
// tab-separated.
void Interface::onUnload() {
    soloLandAll();
    keyRulesOff_ = true;
    struct DndGone {
        ui::Dnd *&d;
        ~DndGone() { delete d; d = nullptr; }  // after the UI that used it
    } dndGone{dnd_};
    usageUnload();
    webAgentEnd("", false);  // it can ask again; what it was allowed isn't handed on
    agentStopAll();
    if (helperThread_.joinable()) helperThread_.join();  // its code goes with this version
    if (pinThread_.joinable()) pinThread_.join();
    powerInhibitStop();
    kbdHwWatchStop();
    houseStop();
    uiServiceStop();  // its thread goes with this version
    shellBusStop();   // likewise (the names go with its connection; the next version asks again)
    heroLandAll();
    for (auto &[id, n] : edgeCovers_) host.nodeDestroy(n);
    displayFrameUnload();
    decorationsUnload();
    splitUnload();
    scrollCapStop();
    captureStop();
#ifdef MYSHELL_HAVE_SKIA
    pictures::stop();
#endif
    rotationStop();
    brightnessStop();  // its thread goes with this version (before ab_: it reaches it)
    ab_.reset();  // its shrouds go; the backlight stays where it is
    if (drag_.phase != Drag::Idle) dragFinish();
    splashUnload();  // before the canvases go: its icons are some
    carryUnload();  // after the drag: its icon is the canvas it destroys
    switcherCommit();  // the Alt release would reach a version that knows no switcher
    std::ostringstream o;
    overviewUnload(o);
    desktopStop();  // likewise, before the GPU state goes (skiaBarUnload)
    extUnload(o);   // after the desktop (it held the plugins' cards); their stashes ride in ours
    skiaBarUnload(o);
    barDropSync();  // the bar is gone: so is its drop target
    castUnload(o);
    paletteUnload(o);
    stashState(o);
    host.stash(o.str());
}

// In a process of its own there may be no unload: what the next one needs is with the core soon
// after it changed (what is only on screen, cards and popouts, isn't in it).
void Interface::stashSync() {
    if (keyRulesOff_ || !host.apart() || !stashStale_) return;
    constexpr uint64_t kEvery = 250;
    const uint64_t now = host.timeMs();
    if (!stashNow_ && now - stashedAt_ < kEvery) {
        if (!stashTimer_) stashTimer_ = host.timerStart(kEvery, false);
        return;
    }
    stashNow_ = stashStale_ = false;
    stashedAt_ = now;
    std::ostringstream o;
    stashState(o);
    if (std::string s = o.str(); s != stashed_) host.stash(stashed_ = std::move(s));
}

void Interface::stashState(std::ostream &o) const {
    o << "loads\t" << loads_ << '\n';
    o << "mru\t";
    for (uint64_t id : focusOrder_) o << id << ' ';
    o << '\n';
    o << "ui-dark\t" << settings_.uiDark << '\n';
    // What the status icons show, so that the next version's first bar is the same as this one's
    // last: the services take a moment to be read, and icons that come one by one move the rest.
    {
        const svc::Status &s = uiStatus_;
        const svc::Battery &b = s.battery;
        const svc::Network &n = s.network;
        const svc::Audio &a = s.audio;
        o << "status\t" << b.present << ' ' << b.percent << ' ' << b.charging << ' ' << b.plugged << ' ' << b.full << ' ' << std::quoted(b.profile)
          << ' ' << n.present << ' ' << n.wifiEnabled << ' ' << n.wifiConnected << ' ' << n.strength << ' ' << n.portal << ' ' << n.connecting << ' '
          << n.wired << ' ' << n.wiredPrimary << ' ' << n.internet
          << ' ' << s.bluetooth.available << ' ' << s.bluetooth.powered << ' ' << s.bluetooth.connected
          << ' ' << s.tailscale.available << ' ' << std::quoted(s.tailscale.state)
          << ' ' << a.present << ' ' << a.outVolume << ' ' << a.outMuted << ' ' << a.outBluetooth << ' ' << std::quoted(a.outKind) << '\n';
    }
    {
        const SplashPalette &p = splash_;
        o << "splash\t" << p.strength << ' ' << p.shade;
        for (const float *c : {p.base, p.sweep[0], p.sweep[1], p.sweep[2]}) o << ' ' << c[0] << ' ' << c[1] << ' ' << c[2];
        o << '\n';
    }
    if (osk_.isOpen()) o << "osk\t" << osk_.byItself() << "\n";
    o << "kbd\t" << settings_.kbdIdleSeconds << ' ' << settings_.mediaFocus << ' ' << kbdRolledDown_ << ' ' << mediaFocusConn_ << '\n';
    for (auto &ns : hitboxOff_) o << "hitbox-off\t" << ns << '\n';
    for (auto &[ns, g] : glass_)
        o << "glass\t" << ns << '\t' << g.hasShape << ' ' << g.shape.x << ' ' << g.shape.y << ' ' << g.shape.w << ' ' << g.shape.h << ' '
          << g.radius << ' ' << g.alpha << ' ' << g.blur << ' ' << g.level << '\n';
    if (lookSet_) {
        const Look &l = look_;
        o << "look\t" << l.shadow.blur_per_z << ' ' << l.shadow.offset_per_z << ' ' << l.shadow.alpha << ' ' << l.shadow.ambient;
        for (float v : {l.rim.specular, l.rim.shininess, l.rim.back_light, l.rim.focus_tint, l.rim.lift, l.rim.focus_color[0],
                        l.rim.focus_color[1], l.rim.focus_color[2], l.rim.bloom_strength, l.rim.bloom_px, l.rim.bloom_tail, l.rim.bloom_back,
                        l.rim.bloom_reflect})
            o << ' ' << v;
        o << ' ' << l.rim.bloom_all_sides;
        o << ' ' << l.blur.radius << ' ' << l.blur.passes << ' ' << l.blur.noise << ' ' << l.blur.brightness << ' ' << l.blur.contrast << ' '
          << l.blur.saturation << ' ' << l.blurWindows << ' ' << l.blurPopouts << ' ' << l.blurDock << ' ' << l.windowRadius << ' '
          << l.heightsSet << ' ' << l.motionStyle << ' ' << heights_.window << ' ' << heights_.popout << '\n';
    }
    if (rulesApplied_) o << "rules-applied\t1\n";
    for (auto &[id, r] : rules_) o << "rule\t" << id << '\t' << r.blur << ' ' << r.opacity << ' ' << r.edgeInset << ' ' << r.appBlur << '\n';
    for (ms_handle s : blurCurrent_) o << "blur\t" << s << '\n';
    for (auto &[s, boxes] : blurBoxes_) {
        o << "blurbox\t" << s;
        for (const ms_rect &b : boxes) o << ' ' << b.x << ' ' << b.y << ' ' << b.w << ' ' << b.h;
        o << '\n';
    }
    if (lensSet_) o << "lens\t" << lens_.band << ' ' << lens_.bend << ' ' << lens_.curve << ' ' << lens_.rgb_split << '\n';
    saveTiles(o);
    saveOutTiles(o);
    comebackSave(o);
    o << "ws-fixed\t" << fixedHeld_ << ' ' << fixedHeldSeen_;
    for (uint32_t n : fixedShown_) o << ' ' << n;
    o << '\n';
    if (soloShown_) o << "ws-solo\t" << soloShown_ << '\n';
    saveUsers(o);
    if (sw_.lock)
        o << "switch\t" << sw_.uid << ' ' << sw_.lock << ' ' << sw_.lockConn << ' ' << sw_.waitingDesktop << '\t' << sw_.name << '\n';
    for (auto &[uid, list] : userSettings_)
        for (auto &[key, r] : list) {
            o << "user-setting\t" << uid << '\t' << key << '\t' << r.opcode << ' ' << r.args.size();
            for (size_t k = 0; k < r.args.size(); ++k) {
                const ms_arg &a = r.args[k];
                o << ' ' << a.type << ' ' << a.i << ' ' << a.u << ' ' << a.f << ' ' << (a.data ? 1 : 0) << ' ';
                for (unsigned char c : r.data[k]) o << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
                o << '.';
            }
            o << '\n';
        }
    for (auto &[obj, uid] : screensaverInhibit_) o << "ss-inhibit\t" << obj << ' ' << uid << '\n';
    o << "idle-inhibited\t" << idleInhibited_ << '\n';
    for (auto &[id, r] : winIcons_) o << "win-icon\t" << id << ' ' << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h << '\n';
    if (homeIcon_.w > 0) o << "home-icon\t" << homeIcon_.x << ' ' << homeIcon_.y << ' ' << homeIcon_.w << ' ' << homeIcon_.h << '\n';
    for (auto &[obj, m] : appMenus_)
        if (!m.service.empty()) o << "appmenu\t" << obj << '\t' << m.surface << '\t' << m.service << '\t' << m.path << '\n';
    for (auto &[name, c] : components_)
        o << "component\t" << name << '\t' << c.hangMs << ' ' << static_cast<int>(c.state) << ' ' << c.givenUp << ' ' << c.restartDelayMs << '\t'
          << c.cmd << '\n';
    for (auto &[ns, h] : heroes_) {
        o << "hero\t" << ns << '\t' << h.manager << ' ' << h.fill[0] << ' ' << h.fill[1] << ' ' << h.fill[2] << ' ' << h.fill[3] << ' '
          << h.durationScale << ' ' << h.hasOrigin << ' ' << h.droplet << ' ' << h.hasPanel;
        for (const ms_rect &r : {h.origin, h.panel}) o << ' ' << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h;
        o << ' ' << h.originRadius << ' ' << h.panelRadius << '\n';
    }
    for (uint64_t id : floatUser_) {
        const ms_rect r = pipRects_.count(id) ? pipRects_.at(id) : ms_rect{};
        o << "float-user\t" << id << ' ' << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h << '\n';
    }
    spatial_.stash(o);
    speech_.stash(o);
    for (const auto &[id, put] : onTopSeen_) o << "on-top\t" << id << ' ' << put << '\n';
    if (captureAppsKnown_) {
        o << "capture-apps\t1\n";
        for (const std::string &exe : captureApps_) o << "capture-app\t" << exe << '\n';
    }
}

void Interface::restore(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream f(line);
        std::string kind;
        std::getline(f, kind, '\t');
        if (comebackLine(kind, f)) {
        } else if (kind == "loads") {
            f >> loads_;
        } else if (kind == "ext") {
            std::string rest;
            std::getline(f, rest);
            extStash_ += rest + '\n';
        } else if (kind == "capture-apps") {
            captureAppsKnown_ = true;
        } else if (kind == "capture-app") {
            std::string exe;
            std::getline(f, exe);
            if (!exe.empty()) captureApps_.push_back(exe);
        } else if (kind == "float-user") {
            uint64_t id = 0;
            ms_rect r{};
            if (f >> id >> r.x >> r.y >> r.w >> r.h) {
                floatUser_.insert(id);
                if (r.w > 0 && r.h > 0) pipRects_[id] = r;
            }
        } else if (kind == "on-top") {
            uint64_t id = 0;
            bool put = false;
            if (f >> id >> put) onTopSeen_[id] = put;
        } else if (kind == "spatial") {
            spatial_.restore(f);
        } else if (kind == "speech") {
            speech_.restore(f);
        } else if (kind == "mru") {
            for (uint64_t id; f >> id;) focusOrder_.push_back(id);
        } else if (kind == "cast") {
            std::string rest;
            std::getline(f, rest);
            castRestore(rest);
        } else if (kind == "skiabar") {
            std::string rest;
            std::getline(f, rest);
            skiaBarRestore(rest);
        } else if (kind == "palette") {
            std::string rest;
            std::getline(f, rest);
            paletteRestore(rest);
        } else if (kind == "overview") {
            f >> ov_.open >> ov_.camera >> cameraPos_ >> cameraZoom_;
        } else if (kind == "splash") {
            SplashPalette p;
            if (f >> p.strength >> p.shade) {
                bool ok = true;
                for (float *c : {p.base, p.sweep[0], p.sweep[1], p.sweep[2]}) ok = ok && (f >> c[0] >> c[1] >> c[2]);
                if (ok) splash_ = p;
            }
        } else if (kind == "ui-dark") {
            f >> settings_.uiDark;
        } else if (kind == "status") {
            svc::Status s;
            svc::Battery &b = s.battery;
            svc::Network &n = s.network;
            svc::Audio &a = s.audio;
            if (f >> b.present >> b.percent >> b.charging >> b.plugged >> b.full >> std::quoted(b.profile)
                  >> n.present >> n.wifiEnabled >> n.wifiConnected >> n.strength >> n.portal >> n.connecting
                  >> n.wired >> n.wiredPrimary >> n.internet
                  >> s.bluetooth.available >> s.bluetooth.powered >> s.bluetooth.connected
                  >> s.tailscale.available >> std::quoted(s.tailscale.state)
                  >> a.present >> a.outVolume >> a.outMuted >> a.outBluetooth >> std::quoted(a.outKind))
                uiStatus_ = std::move(s);
        } else if (kind == "osk") {
            int byItself = 0;
            f >> byItself;
            osk_.wasOpen(byItself);
        } else if (kind == "kbd") {
            f >> settings_.kbdIdleSeconds >> settings_.mediaFocus >> kbdRolledDown_ >> mediaFocusConn_;
        } else if (kind == "hitbox-off") {
            std::string ns;
            std::getline(f, ns);
            hitboxOff_.insert(ns);
        } else if (kind == "glass") {
            std::string ns;
            std::getline(f, ns, '\t');
            LayerGlass g;
            if (f >> g.hasShape >> g.shape.x >> g.shape.y >> g.shape.w >> g.shape.h >> g.radius >> g.alpha >> g.blur >> g.level) glass_[ns] = g;
        } else if (kind == "look") {
            Look l;
            Heights h;
            auto &r = l.rim;
            if (f >> l.shadow.blur_per_z >> l.shadow.offset_per_z >> l.shadow.alpha >> l.shadow.ambient >> r.specular >> r.shininess >> r.back_light >>
                r.focus_tint >> r.lift >> r.focus_color[0] >> r.focus_color[1] >> r.focus_color[2] >> r.bloom_strength >> r.bloom_px >>
                r.bloom_tail >> r.bloom_back >> r.bloom_reflect >> r.bloom_all_sides >> l.blur.radius >> l.blur.passes >> l.blur.noise >>
                l.blur.brightness >> l.blur.contrast >> l.blur.saturation >> l.blurWindows >> l.blurPopouts >> l.blurDock >> l.windowRadius >>
                l.heightsSet >> l.motionStyle >> h.window >> h.popout) {
                look_ = l;
                look_.motionStyle = 0;  // glide (an older version's stash may hold another)
                heights_ = h;
                lookSet_ = lookRestored_ = true;
            }
        } else if (kind == "rules-applied") {
            rulesApplied_ = true;
        } else if (kind == "rule") {
            std::string id;
            std::getline(f, id, '\t');
            WindowRule r;
            if (f >> r.blur >> r.opacity >> r.edgeInset >> r.appBlur) rules_[id] = pendingRules_[id] = r;
        } else if (kind == "hero") {
            std::string ns;
            std::getline(f, ns, '\t');
            Hero h;
            if (f >> h.manager >> h.fill[0] >> h.fill[1] >> h.fill[2] >> h.fill[3] >> h.durationScale >> h.hasOrigin >> h.droplet >> h.hasPanel >>
                h.origin.x >> h.origin.y >> h.origin.w >> h.origin.h >> h.panel.x >> h.panel.y >> h.panel.w >> h.panel.h >> h.originRadius >>
                h.panelRadius)
                heroes_[ns] = h;
        } else if (kind == "component") {
            Component c;
            std::getline(f, c.name, '\t');
            int state = 0;
            if (f >> c.hangMs >> state >> c.givenUp >> c.restartDelayMs) {
                f.get();
                std::getline(f, c.cmd);
                c.state = static_cast<Component::State>(state);
                components_[c.name] = c;
            }
        } else if (kind == "ss-inhibit") {
            ms_handle obj = 0;
            uint32_t uid = 0;
            if (f >> obj >> uid) screensaverInhibit_[obj] = uid;
        } else if (kind == "idle-inhibited") {
            f >> idleInhibited_;  // the core kept it
        } else if (kind == "appmenu") {
            std::string obj, surface, service, path;
            std::getline(f, obj, '\t');
            std::getline(f, surface, '\t');
            std::getline(f, service, '\t');
            std::getline(f, path);
            if (!obj.empty() && !surface.empty()) appMenus_[std::stoull(obj)] = AppMenu{std::stoull(surface), service, path};
        } else if (kind == "tiles") {
            loadTiles(f);
        } else if (kind == "free-ws") {  // (after the tiles)
            if (uint32_t ws = 0; f >> ws && ws >= 1 && ws < kMaxWorkspaces) tiles_[ws].setFloats(true);
        } else if (kind == "free") {
            uint64_t id = 0;
            ms_rect r{};
            if (f >> id >> r.x >> r.y >> r.w >> r.h && r.w > 0 && r.h > 0) freeRects_[id] = r;
        } else if (kind == "out-tiles" || kind == "out-home") {
            loadOutTiles(kind, f);
        } else if (kind == "ws-fixed") {
            if (f >> fixedHeld_ >> fixedHeldSeen_)
                for (uint32_t n; f >> n;)
                    if (n >= 1 && (n <= kFixedCount || n == kGameFixed || n == kAgentFixed) && (fixedShown_.empty() || n > fixedShown_.back())) fixedShown_.push_back(n);
        } else if (kind == "ws-solo") {
            if (uint32_t n = 0; f >> n && n < kMaxWorkspaces) soloShown_ = n;
        } else if (kind == "restore" || kind == "max-origin" || kind == "maximized" || kind == "min-tile") {
            loadRestorePoint(kind, f);
        } else if (loadUsers(kind, f)) {
        } else if (kind == "switch") {
            if (f >> sw_.uid >> sw_.lock >> sw_.lockConn >> sw_.waitingDesktop) {
                f.get();
                std::getline(f, sw_.name);
                // A desktop wait cut short by the reload: its timer died with the old version.
                if (sw_.waitingDesktop) sw_.holdTimer = host.timerStart(1000, false);
            }
        } else if (kind == "user-setting") {
            uint32_t uid = 0;
            std::string key;
            SavedRequest r;
            size_t n = 0;
            f >> uid;
            f.get();
            std::getline(f, key, '\t');
            if (!(f >> r.opcode >> n)) continue;
            bool ok = true;
            for (size_t k = 0; k < n && ok; ++k) {
                ms_arg a{};
                int hasData = 0;
                std::string hex;
                ok = static_cast<bool>(f >> a.type >> a.i >> a.u >> a.f >> hasData >> hex);
                std::string data;
                for (size_t c = 0; c + 1 < hex.size(); c += 2) data += static_cast<char>(std::stoi(hex.substr(c, 2), nullptr, 16));
                a.data = hasData ? "" : nullptr;  // pointed at the copy on replay
                a.len = data.size();
                r.args.push_back(a);
                r.data.push_back(data);
            }
            if (ok) userSettings_[uid].emplace_back(key, std::move(r));
        } else if (kind == "win-icon") {
            uint64_t id = 0;
            ms_rect r{};
            if (f >> id >> r.x >> r.y >> r.w >> r.h) winIcons_[id] = r;
        } else if (kind == "home-icon") {
            ms_rect r{};
            if (f >> r.x >> r.y >> r.w >> r.h) homeIcon_ = r;
        } else if (kind == "blur") {
            ms_handle s = 0;
            if (f >> s) blurCurrent_.insert(s);
        } else if (kind == "blurbox") {
            ms_handle s = 0;
            if (f >> s) {
                ms_rect b{};
                while (f >> b.x >> b.y >> b.w >> b.h) blurBoxes_[s].push_back(b);
            }
        } else if (kind == "lens") {
            if (f >> lens_.band >> lens_.bend >> lens_.curve) {
                if (!(f >> lens_.rgb_split)) lens_.rgb_split = 0;
                lensSet_ = true;
            }
        }
    }
}

// ---- the world -----------------------------------------------------------
// The icons the core has, sent again after the epoch moved (an install changed an app's icon).
void Interface::iconsSentCheck() {
    if (const uint64_t e = iconEpoch(); e != iconsSentEpoch_) iconsSent_.clear(), iconsSentEpoch_ = e;
}

// A window's own icon (xdg-toplevel-icon; Wine's through xwayland-satellite): a theme name it
// gave, else its picture as a PNG in the runtime dir (named by its content: the core keeps
// textures by path). It is what iconPathFor gives for the app when nothing installed names one.
void Interface::onWindowIcon(uint64_t window, std::string_view name, const uint8_t *rgba, int size) {
    std::string path;
    if (!name.empty()) path = themeIconPath(std::string(name), "Applications");
    if (path.empty() && rgba && size > 0 && size <= 1024) {
        const std::vector<uint8_t> png = stillwater::pe::encodePng(rgba, size, size);
        uint64_t h = 1469598103934665603ull;
        for (uint8_t c : png) h = (h ^ c) * 1099511628211ull;
        const char *rt = std::getenv("XDG_RUNTIME_DIR");
        char file[48];
        std::snprintf(file, sizeof file, "/%016llx.png", static_cast<unsigned long long>(h));
        const std::string p = std::string(rt && *rt ? rt : "/tmp") + "/stillwater-window-icons" + file;
        if (!png.empty() && (::access(p.c_str(), R_OK) == 0 || stillwater::pe::writeFile(p, png))) path = p;
    }
    auto wit = world.windows.find(window);
    const std::string appId = wit != world.windows.end() ? wit->second.appId : std::string();
    if (path.empty()) {
        ownIcons_.erase(window);
        ownIconFollow(window, appId);
        return;
    }
    ownIcons_[window] = {appId, path};
    ownIconFollow(window, appId);
}

// The app's own icon is the last one any of its windows set; none left: none
void Interface::ownIconFollow(uint64_t window, const std::string &appId) {
    if (auto it = ownIcons_.find(window); it != ownIcons_.end() && it->second.first != appId) {
        if (const std::string old = it->second.first; !old.empty()) {
            it->second.first = appId;
            ownIconFollow(0, old);  // the id it had before
        }
        it->second.first = appId;
    }
    if (appId.empty()) return;
    std::string path;
    for (const auto &[id, e] : ownIcons_)
        if (e.first == appId) path = e.second;
    setOwnIcon(appId, path);
    // The core's icon nodes (the drag card) follow at once
    iconsSentCheck();
    if (const std::string p = iconPathFor(appId); !p.empty()) {
        host.appIcon(appId, p);
        iconsSent_.insert(appId);
    }
}

void Interface::onWindow(uint32_t what, const Window &w) {
    xPidFix(what, w);  // first: an X11 window's pid is its own process's, not satellite's
    xKnow(what, w);  // which X window it is, what its app asked for
    comebackWindow(what, w);  // one that was open on a core before this one
    if (w.pageOnly() && pageOnly_ != w.id && what != MS_REMOVED) host.pageOnly(w.id, false);  // the agent was in it before a reload
    if (what == MS_REMOVED || !w.mapped() || w.minimized() || w.output || pips_.count(w.id)) soloLand(w.id);
    soloSettle(what, w);  // one on its way to or from the maximized windows' workspaces
    gameKeysCheck(what, w);  // a game focused: sticky modifiers stand aside (policy/game_keys.cpp)
    struct FocusAfter {  // a window went fullscreen, moved or closed: media focus follows (policy/kbd_idle.cpp)
        Interface *i;
        ~FocusAfter() { i->mediaFocusSync(), i->spatial_.windowsChanged(); }
    } focusAfter{this};
    // Its own icon follows its app id (set before or after it); gone with it
    if (what == MS_REMOVED) {
        if (speech_.dictating() == w.id) speech_.dictateEnd();
        if (ownIcons_.erase(w.id)) ownIconFollow(0, w.appId);
    } else if (auto it = ownIcons_.find(w.id); it != ownIcons_.end() && it->second.first != w.appId) {
        ownIconFollow(w.id, w.appId);
    }
    // Its icon for the core's icon nodes (the tile drag's card), once per app.
    iconsSentCheck();
    if (what != MS_REMOVED && !w.appId.empty() && !iconsSent_.count(w.appId)) {
        // Remembered only once it has a file: another account's may come from its agent later.
        if (const std::string path = iconPathFor(w.appId); !path.empty()) {
            host.appIcon(w.appId, path);
            iconsSent_.insert(w.appId);
        }
    }
    usageSettle(what == MS_REMOVED ? w.id : 0);
    pipWindow(what, w);
    if (what == MS_ADDED) extWindowAdded(w);  // the plugins' rules, before the tiling places it
    ownSize(what, w);  // before the tiling places it
    tilingWindow(what, w);
    if (limitsDue_ && drag_.phase == Drag::Idle) enforceLimits();
    extWindow(what, w);
    motionWindow(what, w);
    heartbeatWindow(what, w);
    paletteNativeWindows();  // Running Apps
    lockAppsSync();  // how many, for the lock
    outQuietMapped(what, w);  // before the order of use: the focus goes back to its front
    switcherWindow(what, w);
    minimizeEvents(what, w);
    refreshAppMenu();  // the focused window's menu
    if (what == MS_REMOVED || what == MS_CHANGED) scheduleCleanup();
    stackSync();  // the active one on top, where they float
    if (what != MS_REMOVED) {
        applyWindowLook(w);
        applyDecoration(w);
        if (ab_) ab_->windowSeen(w);
    }
    else {
        winIcons_.erase(w.id);
        blurCurrent_.erase(w.surface);
        blurBoxes_.erase(w.surface);
        blurPendingBoxes_.erase(w.surface);
        if (ab_) ab_->windowGone(w.id);
        decorationDrop(w.id);  // its frame goes too
        floatMaximized_.erase(w.id);
        if (auto e = edgeCovers_.find(w.id); e != edgeCovers_.end()) {  // its ring goes too
            host.nodeDestroy(e->second);
            edgeCovers_.erase(e);
        }
    }
    // The overview's picked window: gone, minimized or moved off the workspace in view, or
    // re-tiled (the ring follows its tile).
    if (w.id == ov_.selected || (ov_.selected && what == MS_CHANGED)) overviewRing();
    displayFrame();
    windowsChanged();
    skiaBarSync();
    splitHandlesSync();  // fullscreen, maximized, a flight: shown or not
    const uint64_t fid = world.focused() ? world.focused()->id : 0;
    if ((what == MS_ADDED && w.focused()) || (fid != 0 && fid != desktopLastFocused_)) {
        desktopDismissModal();
    }
    desktopLastFocused_ = fid;
}
void Interface::onWorkspaces(const ms_workspaces &ws) {
    if (ws.active != desktopLastWs_ || ws.overview != 0) {
        desktopDismissModal();
    }
    desktopLastWs_ = ws.active;
    soloFlightsView();
    stripSwitched(ws.active);
    stackSync();
    extWorkspaces(ws.active);
    stateEvents(ws);
    splitHandlesSync();  // the active workspace's, the overview's state
    overviewChrome();
    displayFrame();
    windowsChanged();
    skiaBarSync();
}
void Interface::onOutput(const ms_output &o) {
    spatial_.viewMoved();
    enforceLimits();  // the usable area moved: what fits may have changed (roles/capacity.cpp)
    layoutAll();  // the usable area moved (the dock, a reserved edge)
    pipOutput();
    overviewParams();  // the zoom pivots on the tiled area
    overviewChrome();
    displayFrame();
    std::ostringstream s;
    s << "EVENT:DISPLAY_SCALE " << o.scale;
    broadcast(s.str());
    skiaBarSync();
    houseSoon(500);  // the desktop goes by its size
}

void Interface::onLayer(uint32_t what, const LayerSurface &l) {
    if (what == MS_ADDED) {
        desktopDismissModal();
        applyLayerRules(l);
        overviewLayer(l);
        heroLayerMapped(l);
        userLayerMapped(l);
    } else if (what == MS_REMOVED) {
        heroLayerGone(l);
    }
    if (l.nameSpace.rfind("myshell-topbar-", 0) == 0) skiaBarSync();
}

void Interface::onTimer(ms_handle t) {
    if (t == stashTimer_) {
        stashTimer_ = 0;
        stashNow_ = quiet_ = true;  // (onHookDone, right after; what it is for is noted already)
        return;
    }
    if (extTimer(t)) return statTimer("extTimer");
    if (spatial_.timer(t)) return statTimer("spatial");
    if (speech_.timer(t)) return statTimer("speech");
    if (paletteShortcutTimer(t)) return statTimer("paletteShortcutTimer");
    if (usageTimer(t)) return statTimer("usageTimer");
    if (lockHoldTimer(t)) return statTimer("lockHoldTimer");
    if (shotTimer(t)) return statTimer("shotTimer");
    if (scrollCapTimer(t)) return statTimer("scrollCapTimer");
    if (appMenuMacroTimer(t)) return statTimer("appMenuMacroTimer");
    if (appMenuKeysTimer(t)) return statTimer("appMenuKeysTimer");
    if (appMenuScanTimer(t)) return statTimer("appMenuScanTimer");
    if (appMenuGenTimer(t)) return statTimer("appMenuGenTimer");
    if (notifyTimerFired(t)) return statTimer("notifyTimerFired");
    if (polkitTimer(t)) return statTimer("polkitTimer");
    if (overlayTimer(t)) return statTimer("overlayTimer");
    if (osdKeyTimer(t)) return statTimer("osdKeyTimer");
    if (kbdFnSyncTimer(t)) return statTimer("kbdFnSyncTimer");
    if (reminderTimerFired(t)) return statTimer("reminderTimer");
    if (sessionTimer(t)) return statTimer("sessionTimer");
    if (comebackTimer(t)) return statTimer("comebackTimer");
    if (skiaBarTimer(t)) return statTimer("skiaBarTimer");
    if (heroTimer(t)) return statTimer("heroTimer");
    if (motionTimer(t)) return statTimer("motionTimer");
    if (appMorphTimer(t)) return statTimer("appMorphTimer");
    if (rimBenchTimer(t)) return statTimer("rimBenchTimer");
    if (ab_ && ab_->timer(t)) return statTimer("ab");
    if (rotationTimer(t)) return statTimer("rotationTimer");
    if (brightnessTimer(t)) return statTimer("brightnessTimer");
    if (timersTimer(t)) return statTimer("timersTimer");
    if (t == supervisorStartTimer_) {
        supervisorStartTimer_ = 0;
        statTimer("supervisorStart");
        startSupervisor();
        // A reload refreshes the shell too (its QML may count on the new
        // plugin); the first load just started it.
        if (loads_ > 1 && restartComponent("shell")) host.info("plugin reloaded: restarting the shell");
        if (loads_ > 1) restartComponent("media");
        scheduleCleanup();  // the core starts with a row of empty workspaces
        return;
    }
    if (supervisorTimer(t)) return statTimer("supervisorTimer");
    if (houseTimer(t)) return statTimer("houseTimer");
    if (heartbeatTimer(t)) return statTimer("heartbeatTimer");
    if (scrollTimer(t)) return statTimer("scrollTimer");
    if (kbdIdleTimer(t)) return statTimer("kbdIdleTimer");
    if (deskBackTimer(t)) return statTimer("deskBackTimer");
    if (userSwitchTimer(t)) return statTimer("userSwitchTimer");
    if (lockPinTimer(t)) return statTimer("lockPinTimer");
    if (cleanupTimer(t)) return statTimer("cleanupTimer");
    if (followNewTimer(t)) return statTimer("followNewTimer");
    if (dialogFocusTimer(t)) return statTimer("dialogFocusTimer");
    if (outTimer(t)) return statTimer("outTimer");
    if (outPreviewTimer(t)) return statTimer("outPreviewTimer");
    if (stripSwitchTimer(t)) return statTimer("stripSwitchTimer");
    if (captureTick(t)) return statTimer("captureTick");
    if (shareTimer(t)) return statTimer("shareTimer");
    if (remoteTimer(t)) return statTimer("remoteTimer");
    if (webAgentTimer(t)) return statTimer("webAgentTimer");
    if (dragTimer(t)) return statTimer("dragTimer");
    if (growthTimer(t)) return statTimer("growthTimer");
    if (barDropTimer(t)) return statTimer("barDropTimer");
    if (eventTimer(t)) return statTimer("eventTimer");
    if (t == pruneTimer_) {
        pruneTimer_ = 0;
        statTimer("prune");
        pruneTiles();
        return;
    }
    if (t == windowsTimer_) {
        windowsTimer_ = 0;
        statTimer("windows");
        if (windowsDirty_) {
            windowsDirty_ = false;
            broadcast("EVENT:WINDOWS_CHANGED");
        }
    }
}

// What redrew since the last `msg plugin paints`: per canvas owner its paints a second and the
// px a paint redrew (its damage), and per timer handler its firings a second. Resets the count.
std::string Interface::paintsMsg() {
    const uint64_t now = host.timeMs();
    const double secs = paintStatsSince_ ? std::max(0.001, double(now - paintStatsSince_) / 1000.0) : 0.0;
    std::ostringstream o;
    if (!secs) o << "counting from now: run it again in a few seconds\n";
    else {
        o << "over " << secs << " s\npaints/s  px/paint  canvas\n";
        for (const auto &[who, st] : paintStats_)
            o << double(st.n) / secs << "  " << (st.n ? st.px / st.n : 0) << "  " << who << '\n';
        o << "fires/s  timer\n";
        for (const auto &[who, n] : timerStats_) o << double(n) / secs << "  " << who << '\n';
    }
    paintStats_.clear();
    timerStats_.clear();
    paintStatsSince_ = now;
    return o.str();
}

void Interface::windowsChanged() {
    windowsDirty_ = true;
    if (!windowsTimer_) windowsTimer_ = host.timerStart(kWindowsEventMs, false);
}

void Interface::onButton(uint32_t button, bool pressed) {
#ifdef MYSHELL_HAVE_SKIA
    stillwater::ui::kit::Ui::setTouchOnly(host.touchOnly());
#endif
    kbdActivity();
    if (pressed) {
        if (veil_.node && host.pointerNode() == veil_.node) webAgentVeilPressed();
        superTap_ = false;  // a click with Super held isn't a tap
        if (!desktopOwnsPointer()) desktopDismissModal();
    } else {
        barDropEnd();  // a drag ends with its button
    }
    if (!pressed && barPressed_) return void(decorationButton(button, false));  // pressed on a titlebar's button
#ifdef MYSHELL_HAVE_SKIA
    if (osk_.button(pointerX_, pointerY_, button, pressed)) return;  // a key on the screen: closes nothing, and types into a card too
#endif
    if (overlayButton(button, pressed)) return;  // the critical overlay is modal
    if (shotButton(button, pressed)) return;  // the screenshot editor (modal) or its menu
    if (notifyButton(button, pressed)) return;  // a banner or the center
    if (splitButton(button, pressed)) return;   // a divider between tiles
    skiaBarButton(button, pressed);
    if (overviewButton(button, pressed)) return;
    if (desktopButton(button, pressed)) return;  // nothing above the desktop there
    decorationButton(button, pressed);
}

void Interface::onPointer(double x, double y) {
#ifdef MYSHELL_HAVE_SKIA
    stillwater::ui::kit::Ui::setTouchOnly(host.touchOnly());
#endif
    const bool dark = kbdRolledDown_, over = ov_.open;
    kbdActivity();
    pointerX_ = x;
    pointerY_ = y;
    if (dnd_) dnd_->pointer(x, y);  // a drag's icon follows
#ifdef MYSHELL_HAVE_SKIA
    if (osk_.pointer(x, y)) return;
#endif
    if (overlayPointer(x, y)) return;  // the critical overlay covers everything
    if (shotPointer(x, y)) return;  // the screenshot editor covers everything
    if (splitPointer()) return;  // a divider being dragged
    notifyPointer(x, y);
    skiaBarPointer(x, y);
    barDropPointer();
    desktopPointer(x, y);
    if (drag_.phase != Drag::Idle) dragPointer();
    decorationPointer();
    outPreviewPointer();  // a monitor's preview (or symbol) pointed at in the overview
    pipMovePointer();
    pipResizePointer();
    freePointer();
    if (pipMove_ || pipResize_) spatial_.viewMoved();  // its sound goes along
    if (x > -9000) {  // (that far out: a finger lifted. What an edge brought out stays until something else is touched)
        hotCorner();
        edges();
    }
    quiet_ = drag_.phase == Drag::Idle && !freeGrab_.win && !pipMove_ && !pipResize_ && dark == kbdRolledDown_ && over == ov_.open;
}

// The edges the shell reveals things from (the original's broadcastEdge):
// EVENT:EDGE <name> 1 on the way in, 0 once well away (QML decides what
// each does). TOP — the menu bar's and the top bar's way back out — fires
// in the top-left corner only, and holds until the pointer is 60 px down;
// TOPRIGHT (the dock slid off), RIGHT (the sidebar), BOTTOM (the middle
// half) as the original.
void Interface::edges() {
    const double w = world.output.rect.w, h = world.output.rect.h, x = pointerX_, y = pointerY_;
    // Off the main output, or an edge another monitor carries on past: no
    // reveal there (roles/extra_outputs.cpp).
    const bool off = offMainAt(x, y);
    const bool openTop = !off && !offMainAt(x, -2.0), openRight = !off && !offMainAt(w + 2.0, y), openBottom = !off && !offMainAt(x, h + 2.0);
    auto edge = [this](const char *name, bool &state, bool in, bool out) {
        if (in && !state) {
            state = true;
            broadcast(std::string("EVENT:EDGE ") + name + " 1");
        } else if (out && state) {
            state = false;
            broadcast(std::string("EVENT:EDGE ") + name + " 0");
        }
    };
    const bool wasTop = edgeTop_;
    edge("TOP", edgeTop_, openTop && x <= 3.0 && y <= 3.0, off || y > 60.0);
    if (edgeTop_ != wasTop) skiaMenuEdge(edgeTop_);
    edge("TOPRIGHT", edgeTopRight_, openTop && openRight && x >= w - 3.0 && y <= 3.0, off || x < w - 40.0 || y > 40.0);
    edge("RIGHT", edgeRight_, openRight && x >= w - 1.0, off || x < w - 40.0);
    edge("BOTTOM", edgeBottom_, openBottom && y >= h - 1 && x >= w * 0.25 && x <= w * 0.75, off || y < h - 100 || x < w * 0.2 || x > w * 0.8);
}

// The bottom-left hot corner (the original's top-left one, moved for this
// UI): the pointer into it toggles the overview, once per visit — it has to
// leave a 35 px square around the corner before it fires again. Not while
// fullscreen is shown (a fullscreen window or fullscreen video: a stray flick
// mid-video), nor carrying a window or a PiP; arriving there that way still
// counts as a visit.
void Interface::hotCorner() {
    const double h = world.output.rect.h;
    // Not where another monitor carries on past the corner.
    const bool in = pointerX_ <= 3.0 && pointerY_ >= h - 1 - 3.0 && !offMainAt(pointerX_, pointerY_) && !offMainAt(-2.0, pointerY_) &&
                    !offMainAt(pointerX_, h + 2.0);
    if (!in) {
        if (pointerX_ > 35.0 || pointerY_ < h - 1 - 35.0) hotCornerArmed_ = true;
        return;
    }
    if (!hotCornerArmed_) return;
    hotCornerArmed_ = false;
    if (drag_.phase != Drag::Idle || pipMove_ || pipResize_ || freeGrab_.win) return;
    if (fullscreenShown()) return;
    toggleOverview();
}

// ---- display -------------------------------------------------------------
namespace {
// The Skia UI's own light/dark (ui/bar_theme.cpp; none without Skia).
void darkOverride(int dark) {
#ifdef MYSHELL_HAVE_SKIA
    ui::setDarkOverride(dark);
#else
    (void)dark;
#endif
}
}  // namespace

// The compositor owns light/dark. The flag comes back with a reload (the stash),
// else from gsettings on a first start; setDark() is the only way it changes.
void Interface::initColorScheme() {
    svc::ColorScheme::Env env;
    // gsettings (dconf), gtk-theme and KDE's scheme are each account's own: for a person on
    // screen the command runs as them, through their agent (apps such as Chrome read their own
    // dconf, through their own portal); the compositor's own account runs it here.
    env.run = [this](const std::string &cmd, const std::string &tag) {
        const uint32_t owner = ownerUid();
        if (owner != primaryUid())
            if (auto a = agents_.find(owner); a != agents_.end() && a->second.conn) {
                reply(a->second.conn, "EVENT:AGENT_SPAWN " + cmd);
                return;
            }
        host.processSpawn(cmd, tag);
    };
    env.changed = [this](bool dark) {
        settings_.uiDark = dark ? 1 : 0;
        darkOverride(settings_.uiDark);
        if (ab_) ab_->setDarkUi(dark);
        appearanceApply(false);  // the frame colours, edge glow and glass tone per mode
        broadcast(std::string("EVENT:DARK ") + (dark ? "1" : "0"));
        skiaBarSync();
        desktopSync();
        // The desktop repaints in the new colours, but the blur behind glass is remade only on
        // hard damage: without it the widgets keep showing the old mode through the glass.
        desktopRepaintHard();
    };
    scheme_ = std::make_unique<svc::ColorScheme>(std::move(env));
    scheme_->restore(settings_.uiDark);
    scheme_->syncFromSystem();
    settings_.uiDark = scheme_->state();
    darkOverride(settings_.uiDark);
}

void Interface::setDark(bool dark) {
    if (!scheme_) return;
    // gsettings, GTK and KDE are the session owner's: another account's choice stays in the shell.
    if (ownerUid() != primaryUid()) scheme_->adopt(dark);
    else scheme_->set(dark);
}

void Interface::startAdaptiveBrightness() {
    AdaptiveBrightness::Env env;
    env.host = &host;
    env.world = &world;
    env.broadcast = [this](const std::string &line) { broadcast(line); };
    env.isVideo = [this](const Window &w) { return (pips_.count(w.id) && !pipApps_.count(w.id)) || pipVideoFor(w) != 0; };
    env.overviewOpen = [this] { return overviewShown(); };
    ab_ = std::make_unique<AdaptiveBrightness>(std::move(env));
    ab_->setDarkUi(settings_.uiDark == 1);
    updateLuminanceWatch();
}

// The core measures the picture only while someone needs it.
void Interface::updateLuminanceWatch() {
    host.luminanceWatch(ab_ && (ab_->active() || !lumWatchers_.empty()) ? 125 : 0);
}

void Interface::onLuminance(const float *grid, uint32_t w, uint32_t h, uint32_t outW, uint32_t outH) {
    if (!ab_) return;
    ab_->onGrid(grid, w, h, outW, outH);
    // `msg plugin luminance`: each row's mean, top first (checking the grid).
    lastGridRows_.clear();
    for (uint32_t y = 0; y < h; ++y) {
        double s = 0;
        for (uint32_t x = 0; x < w; ++x) s += grid[y * w + x];
        lastGridRows_ += std::to_string(static_cast<int>(s / w * 100)) + (y + 1 < h ? " " : "\n");
    }
    if (lumWatchers_.empty()) return;
    const std::string line = ab_->luminanceLine();
    for (ms_handle c : lumWatchers_) host.sendLine(c, line);
}

// ---- drag and drop (shell_ui/base/dnd.hpp) -------------------------------------------
ui::Dnd &Interface::dnd() {
    if (!dnd_) dnd_ = new ui::Dnd(host);
    return *dnd_;
}
uint32_t Interface::onDndOver(ms_handle node, double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) {
    return dnd_ ? dnd_->over(node, x, y, mimes, actions, own, mime) : 0;
}
void Interface::onDndLeave(ms_handle node) {
    if (dnd_) dnd_->leave(node);
}
void Interface::onDndDrop(ms_handle node, double x, double y, std::string_view mime, std::string_view data, uint32_t action, bool own) {
    if (dnd_) dnd_->drop(node, x, y, mime, data, action, own);
}
void Interface::onDndChanged(bool active) {
    dndOn_ = active;
    if (barFloats()) skiaBarSync();  // it comes out, for what is dragged to be held over its icons
}
void Interface::onDndEnd(bool dropped, uint32_t action) {
    barDropEnd();
    if (dnd_) dnd_->end(dropped, action);
}

// ---- keys ---------------------------------------------------------------
bool Interface::onKey(uint32_t sym, uint32_t mods) {
    kbdActivity();
    // First: a held-back Alt must be settled before anything else acts.
    if (captureKey(sym, mods)) return true;  // the Settings shortcut setter is listening
    if (sym == 0x1008ff2a) return powerKey(sym);  // before overlayKey so the power menu / [2s, 5s) pass-through window still see it
    // A card with the keyboard (the polkit prompt, a client's field) before an autocorrect
    // bubble: the bubble belongs to a window, the card is over it.
    if (overlayKey(sym, mods)) return true;  // every key is the critical overlay's while it is up
    // Game mode: the workspace keys and the hardware controls; the rest is the game's.
    if (bool taken = false; gameModeKey(sym, mods, taken)) return taken;
    if (dragKey(sym)) return true;  // a window in the hand: Escape is for it, before any bubble's or menu's
#ifdef MYSHELL_HAVE_SKIA
    if (osk_.emojiMode() && osk_.key(sym, mods)) return true;  // emoji picker search / nav / Esc
#endif
    if (extPopoutKey(sym, mods)) return true;  // a plugin's bar popout, while it is open
    if (autocorrectKey(sym, mods)) return true;
    if (shotKey(sym, mods)) return true;
    if (userShortcut(sym, mods)) return true;  // shortcuts.conf (policy/shortcuts.cpp)
    // Super+L: lock (a shortcuts.conf binding above wins). The core had it as another Super+Right.
    if ((sym == 'l' || sym == 'L') && (mods & MS_MOD_LOGO) && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_SHIFT))) {
        superTap_ = false;
        lockSession(0);
        return true;
    }
    // Super+A, Super+N, Super+X: the Control menu, the notifications, the shortcuts.
    if ((mods & MS_MOD_LOGO) && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_SHIFT)))
        if (const uint32_t s = shortcuts::normalizeSym(sym); s == 'a' || s == 'n' || s == 'x') {
            superTap_ = false;
            return popoutByKey(s == 'a' ? "control" : s == 'n' ? "notifications" : "shortcuts");
        }
    // Super+Alt+S: the screen reader on or off, GNOME's key for it.
    if ((sym == 's' || sym == 'S') && (mods & MS_MOD_LOGO) && (mods & MS_MOD_ALT) && !(mods & (MS_MOD_CTRL | MS_MOD_SHIFT))) {
        superTap_ = false;
        return speechAct("reader_toggle");
    }
    // Super+.: the emoji picker (a shortcuts.conf binding above wins).
    if (sym == '.' && (mods & MS_MOD_LOGO) && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_SHIFT))) {
        superTap_ = false;
        oskEmojiToggle();
        return true;
    }
    // Print Screen: the default screenshot keys (a shortcuts.conf binding above wins).
    // Print: the whole screen; Alt+Print: the focused window; Shift+Print: the screenshot menu.
    if (sym == 0xff61 && !(mods & (MS_MOD_CTRL | MS_MOD_LOGO))) {
        if (!shotEditor_) shotStart();
        if (mods & MS_MOD_SHIFT) shotCommand("menu");
        else if (mods & MS_MOD_ALT) shotCaptureWindow(0);
        else shotCaptureScreen();
        return true;
    }
    if (notifyKey(sym, mods)) return true;
    if (skiaCalendarKey(sym, mods)) return true;
    if (lockKey(sym)) return true;
    if (switcherKey(sym, mods)) return true;
    if (overviewKey(sym, mods)) return true;
    if (mediaKey(sym)) return true;
    if (topRowKey(sym)) return true;
    if (launcherKey(sym, mods)) return true;
    if (monitorKey(sym, mods)) return true;  // Ctrl+Alt+Super(+Shift)+arrows (roles/output_workspaces.cpp)
    if (fixedKey(sym, mods)) return true;  // Super(+Shift)+1..0: the numbered workspaces (roles/fixed_workspaces.cpp)
    // Super+Ctrl+Shift+R: every component restarted (the original's binding;
    // saving the shell's QML or reloading the plugin does it for the shell).
    if ((sym == 'r' || sym == 'R') && (mods & MS_MOD_LOGO) && (mods & MS_MOD_CTRL) && (mods & MS_MOD_SHIFT)) {
        restartAllComponents();
        return true;
    }
    // Mod+Q: the core's binding, taken so a hung app's ignored close is noticed.
    if ((sym == 'q' || sym == 'Q') && (mods & MS_MOD_MAIN) && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_SHIFT))) {
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && w.focused()) {
                closeWindow(id);
                break;
            }
        return true;
    }
    if (sym == kKeyF5 && (mods & MS_MOD_MAIN) && (mods & MS_MOD_SHIFT)) {
        host.requestReload();
        return true;
    }
    if (webAgentKey(sym, mods)) return true;
    if (extKey(sym, mods)) return true;  // a plugin command's keys: only what nothing above took
    return false;
}

// ---- protocols ------------------------------------------------------------
void Interface::onProtoObject(ms_handle obj, std::string_view iface, uint32_t version, ms_handle client, std::string_view tag) {
    objects_[obj] = std::string(iface);
    if (client) objectUid_[obj] = host.pidUid(host.clientPid(client));
    objectVersion_[obj] = version;
    if (iface == "zmyshell_capture_monitor_v1") captureMonitorBound(obj, client);
    if (iface == "zmyshell_apps_v1") sessionAppsBound(obj);
    if (iface == "zmyshell_autocorrect_v1") autocorrectObjs_.insert(obj);
    if (iface == "org_kde_kwin_appmenu" && !tag.empty()) appMenus_[obj].surface = std::stoull(std::string(tag));  // a reload's replay
    if (iface == "ext_background_effect_manager_v1") {
        host.send(obj, 0, {arg::u(look_.blurWindows ? 1u : 0u)});  // capabilities: blur
    } else if (iface == "ext_background_effect_surface_v1" && !tag.empty()) {
        effectSurface_[obj] = std::stoull(std::string(tag));  // replayed after a reload
    }
    host.debug("protocol object " + std::to_string(obj) + ": " + std::string(iface) + " v" + std::to_string(version));
}

void Interface::onProtoDestroyed(ms_handle obj) {
    bgEffectGone(obj);
    sessionAppsGone(obj);
    appMenuGone(obj);
    captureObjectGone(obj);
    choices_.erase(obj);
    undoArmed_.erase(obj);
    autocorrectObjs_.erase(obj);
    if (screensaverInhibit_.erase(obj)) updateIdleInhibit();
    objectVersion_.erase(obj);
    objectUid_.erase(obj);
    objects_.erase(obj);
}

void Interface::onProtoRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    auto it = objects_.find(obj);
    if (it == objects_.end()) return;
    const std::string &iface = it->second;
    // Each account's shell talks for its own screen (roles/user_switch.cpp):
    // an account's that isn't on screen is kept for when it is.
    const uint32_t uid = objectUid(obj);
    const bool shown = uid == ownerUid();
    if (iface == "zmyshell_layer_shadow_manager_v1") {
        if (shown) {
            layerShadowRequest(obj, opcode, a);
        } else {
            std::swap(glass_, userStates_[uid].glass);
            offScreenGlass_ = true;
            layerShadowRequest(obj, opcode, a);
            offScreenGlass_ = false;
            std::swap(glass_, userStates_[uid].glass);
        }
    } else if (iface == "zmyshell_settings_v1") {
        if (screensaverRequest(obj, uid, opcode, a)) return;  // per object, not a look setting
        recordSetting(uid, opcode, a);
        if (shown) settingsRequest(obj, opcode, a);
    } else if (iface == "zmyshell_hero_manager_v1") {
        if (shown) heroRequest(obj, opcode, a);
    }
    else if (iface.rfind("org_kde_kwin_appmenu", 0) == 0) appMenuRequest(obj, opcode, a);
    else if (iface == "zmyshell_autocorrect_v1") autocorrectRequest(obj, opcode, a);
    else if (iface.rfind("zmyshell_capture_", 0) == 0) captureRequest(obj, opcode, a);
    else if (iface.rfind("ext_background_effect_", 0) == 0) bgEffectRequest(obj, opcode, a);
    else if (iface == "zmyshell_apps_v1") sessionAppsRequest(obj, opcode, a);
}

// ---- `myshell-core msg plugin ...` -------------------------------------------
// The core's socket takes a command from any program of the account, and the tool that sends it,
// `myshell-core msg`, is anyone's to run: who asks can't be told. So on a live session (no
// MYSHELL_CORE_TEST_INPUT) only what gives no one more than the screen's owner allowed: states,
// looks, windows moved about. Not a picture of a window, one shown to captures again, a recording,
// a plugin turned on with all it asks for, or made-up typing and clicks. A command that isn't here
// is a test's.
namespace {
bool liveCommand(std::string_view cmd) {
    const size_t sp = cmd.find(' ');
    const std::string_view what = cmd.substr(0, sp);
    std::string_view arg = sp == std::string_view::npos ? std::string_view{} : cmd.substr(sp + 1);
    arg = arg.substr(0, arg.find(' '));
    auto in = [](std::string_view s, std::initializer_list<std::string_view> l) { return std::find(l.begin(), l.end(), s) != l.end(); };
    if (in(what, {"windows", "pip", "modhint", "paints", "components", "luminance", "lens", "glass", "tiles", "splits", "icons", "clients", "layers",
                  "settings", "overview", "dark", "fixed", "outputs", "containers", "barstyle", "brightness", "lang", "autocorrect", "timers", "notify", "rotation",
                  "remote", "spatial", "floating", "x11", "agents", "shellbus", "osd", "float", "heights", "grain", "rimbench", "launch"}))
        return (what != "agents" && what != "floating") || arg.empty();
    if (what == "polkit" || what == "overlay" || what == "webagent") return true;  // they look at testInput() themselves
    if (what == "capture") return arg.empty() || arg == "hide" || arg == "reload";
    if (what == "shot") return in(arg, {"", "menu", "window", "screen", "close"});  // the editor, for the person to save from
    if (what == "scrollcap") return in(arg, {"", "status", "cancel", "ui"});        // ui: the person clicks
    if (what == "pkg") return in(arg, {"", "list", "log", "popout", "disable", "reload"});
    if (what == "skiabar") return in(arg, {"", "on", "off", "restart", "target", "water", "xp", "shortcuts"});
    if (what == "speech") return in(arg, {"", "stop"});  // (never the microphone)
    if (what == "palette") return in(arg, {"", "status", "open", "close"});
    if (what == "desktop") return in(arg, {"", "status", "refresh"});
    if (what == "uiservice") return arg == "dump";
    if (what == "launches" || what == "session" || what == "cast" || what == "comeback" || what == "pictures") return arg.empty();
    return false;
}
}  // namespace

std::string Interface::onCommand(std::string_view cmd) {
    if (!host.testInput() && !liveCommand(cmd))
        return "test runs only: \"" + std::string(cmd.substr(0, cmd.find(' '))) + "\" asked this way is off on a live session (MYSHELL_CORE_TEST_INPUT=1 when it starts)";
    if (cmd == "windows") return windowsJson();
    if (cmd == "pip") return pipMsg();
    if (cmd == "x11") return xMsg();
    if (cmd == "comeback") return comebackMsg();
    if (cmd == "rotation menu" && host.testInput()) rotationMenu(shortcutKey("rotation"));
    if (cmd == "rotation" || cmd == "rotation menu") return rotationJson();
    if (cmd == "osk" || cmd.rfind("osk ", 0) == 0) return oskCommand(cmd.substr(std::min<size_t>(cmd.size(), 4)));
    if (cmd == "speech" || cmd.rfind("speech ", 0) == 0) return speechCommand(cmd.substr(std::min<size_t>(cmd.size(), 7)));
    if (cmd == "spatial" || cmd.rfind("spatial ", 0) == 0) return spatialCommand(cmd.substr(std::min<size_t>(cmd.size(), 8)));
    if (cmd == "comeback open") return comebackAct(comebackNote_, "open-again") ? "ok" : "no card";  // as its button
    if (cmd == "containers" || cmd.rfind("containers ", 0) == 0) return containersMsg(cmd.substr(10));
    if (cmd.rfind("shellopen ", 0) == 0) {
        // shellopen <what> [arg...]: as the Skia UI asking (ui/shell_actions.cpp); says who did it.
        const std::string rest(cmd.substr(10));
        const size_t sp = rest.find(' ');
        const std::string what = rest.substr(0, sp), arg = sp == std::string::npos ? "" : rest.substr(sp + 1);
        if (what == "scroll") {  // scroll <status key> <steps>: the status icons' wheel with no shell
            const size_t k = arg.find(' ');
            const std::string key = arg.substr(0, k);
            const int steps = k == std::string::npos ? 0 : std::atoi(arg.c_str() + k + 1);
            statusScroll(key, steps);
            return "stepped " + key + " " + std::to_string(steps);
        }
        if (shellOpenHere(what, arg)) return "done here";
        broadcast("EVENT:SHELL_OPEN " + what + (arg.empty() ? "" : " " + arg));
        return "sent to the shell";
    }
    if (cmd == "desktop" || cmd.rfind("desktop ", 0) == 0) return desktopMsg(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
#ifdef MYSHELL_HAVE_SKIA
    if (cmd == "pictures") return pictures::describe();
#endif
    if (cmd == "cast" || cmd.rfind("cast ", 0) == 0) return castMsg(cmd.size() > 5 ? cmd.substr(5) : std::string_view{});
    if (cmd == "session" || cmd.rfind("session ", 0) == 0) return sessionMsg(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
    if (cmd == "remote") return remoteMsg();
    if (cmd == "webagent" || cmd.rfind("webagent ", 0) == 0) return webAgentMsg(cmd.size() > 9 ? cmd.substr(9) : std::string_view{});
    if (cmd == "capture" || cmd.rfind("capture ", 0) == 0) return captureAccessMsg(cmd.size() > 8 ? std::string_view(cmd).substr(8) : std::string_view{});
    if (cmd == "overlay" || cmd.rfind("overlay ", 0) == 0) return overlayMsg(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
    if (cmd == "polkit" || cmd.rfind("polkit ", 0) == 0) return polkitMsg(cmd.size() > 7 ? cmd.substr(7) : std::string_view{});
    if (cmd == "notify" || cmd.rfind("notify ", 0) == 0) return notifyMsg(cmd.size() > 7 ? cmd.substr(7) : std::string_view{});
    if (cmd == "scrollcap" || cmd.rfind("scrollcap ", 0) == 0) return scrollCapMsg(cmd.size() > 10 ? cmd.substr(10) : std::string_view{});
    if (cmd == "shot" || cmd.rfind("shot ", 0) == 0) return shotMsg(cmd.size() > 5 ? cmd.substr(5) : std::string_view{});
    if (cmd == "pkg" || cmd.rfind("pkg ", 0) == 0) return extMsg(cmd.size() > 4 ? cmd.substr(4) : std::string_view{});
    if (cmd == "barstyle" || cmd.rfind("barstyle ", 0) == 0) return barStyleMsg(cmd.size() > 9 ? cmd.substr(9) : std::string_view{});
    if (cmd == "skiabar" || cmd.rfind("skiabar ", 0) == 0) return skiaBarCommand(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
    if (cmd == "appmenu" || cmd.rfind("appmenu ", 0) == 0) return appMenuMsg(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
    if (cmd == "palette" || cmd.rfind("palette ", 0) == 0) return paletteMsg(cmd.size() > 8 ? cmd.substr(8) : std::string_view{});
    if (cmd == "agents" || cmd.rfind("agents ", 0) == 0) return agentMsg(cmd.size() > 7 ? cmd.substr(7) : std::string_view{});
    if (cmd == "shellbus" || cmd.rfind("shellbus ", 0) == 0) return shellBusMsg(cmd.size() > 9 ? cmd.substr(9) : std::string_view{});
    if (cmd == "brightness" || cmd.rfind("brightness ", 0) == 0) return brightnessMsg(cmd.size() > 11 ? cmd.substr(11) : std::string_view{});
    if (cmd == "osd" || cmd.rfind("osd ", 0) == 0) return builtinOsdMsg(cmd.size() > 4 ? cmd.substr(4) : std::string_view{});
    if (cmd == "modhint") return modHintMsg();
    if (cmd == "keys") return keysMsg();
    if (cmd == "uiservice" || cmd.rfind("uiservice ", 0) == 0) return uiServiceCommand(cmd.size() > 10 ? cmd.substr(10) : std::string_view{});
    if (cmd == "dark" || cmd.rfind("dark ", 0) == 0) {
        const std::string_view a = cmd.size() > 5 ? cmd.substr(5) : std::string_view{};
        if (a == "on") setDark(true);
        else if (a == "off") setDark(false);
        else if (a == "toggle") setDark(settings_.uiDark != 1);
        else if (!a.empty()) return "usage: dark [on|off|toggle]";
        return settings_.uiDark == 1 ? "dark" : "light";
    }
    if (cmd == "autocorrect" || cmd.rfind("autocorrect ", 0) == 0)
        return autocorrectMsg(cmd.size() > 12 ? cmd.substr(12) : std::string_view{});
    if (cmd == "lang" || cmd.rfind("lang ", 0) == 0)
        return langMsg(cmd.size() > 5 ? cmd.substr(5) : std::string_view{});
    if (cmd.rfind("float ", 0) == 0) {  // float ID on|off (tests: a floating window's live glass)
        std::istringstream in{std::string(cmd.substr(6))};
        uint64_t id = 0;
        std::string on;
        if (!(in >> id >> on) || !world.windows.count(id)) return "usage: float ID on|off (ids: msg plugin windows)";
        host.setFloating(id, on == "on");
        return "float " + std::to_string(id) + " " + on;
    }
    if (cmd.rfind("heights ", 0) == 0) {  // heights WINDOW_PCT POPOUT_PCT, as Settings sends them (tests)
        std::istringstream in{std::string(cmd.substr(8))};
        uint32_t w = 0, p = 0;
        if (!(in >> w >> p)) return "usage: heights WINDOW_PCT POPOUT_PCT";
        setShadowHeights(w, p);
        return "heights " + std::to_string(heights_.window) + "/" + std::to_string(heights_.popout);
    }
    if (cmd.rfind("grain ", 0) == 0) {  // grain STRENGTH_PCT SPECK_PX TEXTURE_PCT, as Settings sends them (tests)
        std::istringstream in{std::string(cmd.substr(6))};
        uint32_t s = 0, px = 1, t = 40;
        if (!(in >> s)) return "usage: grain STRENGTH_PCT [SPECK_PX [TEXTURE_PCT]]";
        in >> px >> t;
        host.paperGrain(s, px, t);
        return "grain " + std::to_string(s) + "% " + std::to_string(px) + "px texture " + std::to_string(t) + "%";
    }
    if (cmd == "rimbench" || cmd.rfind("rimbench ", 0) == 0) return rimBenchMsg(cmd.size() > 9 ? cmd.substr(9) : std::string_view{});
    if (cmd == "timers" || cmd.rfind("timers ", 0) == 0) return timersMsg(cmd.size() > 7 ? cmd.substr(7) : std::string_view{});
    if (cmd == "paints") return paintsMsg();
    if (cmd == "components") return componentsText();
    if (cmd == "luminance") return lastGridRows_.empty() ? "no sample" : lastGridRows_;
    // The glass's lens: how far from the edge the blur bends (band), how
    // far it bends at the edge (bend; 0: none) and along what curve.
    if (cmd == "lens" || cmd.rfind("lens ", 0) == 0) {
        std::istringstream in(cmd.size() > 5 ? std::string(cmd.substr(5)) : std::string());
        float band = 0, bend = 0, curve = lens_.curve;
        uint32_t rgb_split = lens_.rgb_split;
        if (in >> band >> bend) {
            if (in >> curve) in >> rgb_split;
            lens_ = {band, bend, curve, rgb_split ? 1u : 0u};
            lensSet_ = true;
            host.lensParams(lens_);
        } else if (cmd != "lens") {
            return "usage: lens [<band px> <bend px> [curve [rgb_split]]]";
        }
        std::ostringstream o;
        o << "band " << lens_.band << " bend " << lens_.bend << " curve " << lens_.curve << " rgb_split " << lens_.rgb_split
          << (lensSet_ ? "" : " (the core's)");
        return o.str();
    }
    // Each window's glass as applyWindowLook picks it (0 none, 1 desktop
    // picture, 2 live).
    if (cmd == "glass") {
        std::ostringstream o;
        for (auto &[id, w] : world.windows) {
            if (!w.mapped()) continue;
            uint32_t material = windowGlass(w);
            float fill[4];
            if (inMotion(id)) motionBody(w, material, fill);
            o << id << ' ' << w.appId << " ws " << w.workspace << (w.floating() ? " floating" : "") << (shellAppWindow(w) ? " shell-app" : "")
              << (blurCurrent_.count(w.surface) ? " asks-blur" : "") << (inMotion(id) ? " in-motion" : "") << " material " << material << '\n';
        }
        return o.str().empty() ? "no windows" : o.str();
    }
    // The core's "overview" binding and request come as "overview toggle".
    if (cmd == "overview toggle") toggleOverview();
    else if (cmd == "overview open") openOverview();
    else if (cmd == "overview close") closeOverview();
    else if (cmd.rfind("overview axis ", 0) == 0) {
        // overview axis <dx> <dy>: a touchpad scroll (0 0: the fingers lifted), for tests (the
        // core's `msg axis` sends only dy).
        std::istringstream in{std::string(cmd.substr(14))};
        double dx = 0, dy = 0;
        if (in >> dx >> dy) onAxis(dx, dy, 0, 0, MS_AXIS_FINGER);
    }
    if (cmd.rfind("overview", 0) == 0) {
        std::ostringstream o;
        o << "overview " << (overviewShown() ? "open" : "shut") << (ownsOverview_ ? " (plugin's)" : " (core's)") << " camera " << cameraPos_
          << " zoom " << cameraZoom_ << " target " << ov_.camera << " frames " << ov_.frames.size() << " strip " << (horizontal() ? "row" : "column")
          << " pivot " << strip_.pivotX << ',' << strip_.pivotY << " selected " << ov_.selected << " labels "
          << std::count_if(ov_.labels.begin(), ov_.labels.end(), [](const Overview::Label &l) { return l.number != 0; });
        return o.str();
    }
    // fixed: the numbered workspaces shown; fixed show <n> / fixed move <n> (the focused window) as Super(+Shift)+n;
    // fixed monitor <connector> <n|0>: number n lives on that monitor.
    if (cmd.rfind("fixed monitor ", 0) == 0) {
        std::istringstream in{std::string(cmd.substr(14))};
        std::string name;
        uint32_t n = 0;
        if (!(in >> name >> n) || !setMonitorNumber(name, n)) return "fixed monitor <connector> <1-10|0>";
        return fixedStatus();
    }
    if (cmd == "fixed" || cmd.rfind("fixed ", 0) == 0) {
        std::istringstream in{std::string(cmd.substr(5))};
        std::string what;
        uint32_t n = 0;
        if (in >> what >> n) {
            if (what == "show") showFixed(n);
            else if (what == "move") {
                if (const Window *w = world.focused()) {
                    if (!moveToFixed(w->id, n)) return "not moved (full, or no such workspace)";
                } else {
                    return "no focused window";
                }
            } else {
                return "fixed [show|move <1-10>]";
            }
        }
        return fixedStatus();
    }
    if (cmd == "launches") return launchesStatus();
    if (cmd.rfind("launches expect ", 0) == 0) {
        // launches expect <scope|-> <app id|-> <here|new|offscreen|auto>: a launch to wait for
        // (tests: a client started in a scope of its own).
        std::istringstream args{std::string(cmd.substr(16))};
        std::string scope, app, where, withToken;
        if (!(args >> scope >> app >> where)) return "launches expect <scope|-> <app id|-> <here|new|offscreen|auto> [token]";
        args >> withToken;
        const std::string token = withToken == "token" ? host.activationToken(app == "-" ? "" : app) : "";
        addLaunch(scope == "-" ? "" : scope, {app == "-" ? "" : app}, where == "auto" ? "" : where, token);
        return (token.empty() ? "" : "token " + token + "\n") + launchesStatus();
    }
#ifdef MYSHELL_HAVE_SKIA
    if (cmd.rfind("launch ", 0) == 0) {
        // launch <desktop id> [here|new|offscreen]: as the launcher does (a new instance).
        std::istringstream args{std::string(cmd.substr(7))};
        std::string id, where;
        args >> id >> where;
        launchApp(id, where, true);
        return launchesStatus();
    }
#endif
    if (cmd == "outputs" || cmd.rfind("outputs ", 0) == 0) {
        // outputs [move <window id|focused> <output id|0>]: the monitors and
        // their windows; or a window carried onto one (0: the strip's end).
        std::istringstream args{std::string(cmd.substr(7))};
        std::string sub, which;
        uint32_t to = 0;
        if (args >> sub && sub == "move" && args >> which >> to) {
            uint64_t id = 0;
            if (which == "focused") {
                if (const Window *w = world.focused()) id = w->id;
            } else {
                id = std::strtoull(which.c_str(), nullptr, 10);
            }
            if (!world.windows.count(id)) return "no such window";
            if (to == 0) {
                if (!outputOf(id)) return "not on an extra output";
                outputToStrip(id);
            } else if (!moveToOutput(id, to)) {
                return "not moved (full, or no such output)";
            }
        }
        return outStatus() + outPreviewStatus();
    }
    if (cmd == "floating" || cmd.rfind("floating ", 0) == 0) return freeMsg(cmd.size() > 9 ? cmd.substr(9) : std::string_view{});
    if (cmd == "tiles") {
        // The limit and grid first (roles/capacity.cpp), the extra monitors' trees after.
        std::ostringstream o;
        auto grid = [](ms_rect a) {
            const auto c = tiles::capacity(a.w, a.h, 10);
            return std::to_string(c.cols) + "x" + std::to_string(c.rows);
        };
        const ms_rect a = tileArea();
        o << "limit " << mainLimit() << " grid " << grid(a) << " area " << a.w << 'x' << a.h << '\n';
        for (auto &out : world.outputs) {
            if (out.primary) continue;
            o << "output " << out.name << " limit " << outLimit(out) << " grid " << grid(outTileArea(out)) << ": ";
            if (auto t = outTiles_.find(out.id); t != outTiles_.end()) o << t->second.text();
            o << '\n';
        }
        for (auto &[ws, t] : tiles_) {
            if (t.empty()) continue;
            o << "workspace " << ws << ": " << t.text() << '\n';
        }
        for (auto &[id, s] : ownSizes_) o << "needs " << id << ' ' << s.w << 'x' << s.h << '\n';
        return o.str();
    }
    if (cmd == "splits") {
        // The split resize handles shown (roles/split_handles.cpp): kind lane.tile hit-x y w h, and which is lit.
        static const char *kinds[] = {"line", "tile", "cross", "segment"};
        std::ostringstream o;
        o << "ws " << split_.ws << " dragging " << split_.dragging << " lit " << split_.shown << " cursor " << split_.cursor << '\n';
        for (auto &h : split_.list)
            o << kinds[static_cast<int>(h.kind)] << ' ' << h.lane << '.' << h.tile << ' ' << h.hit.x << ' ' << h.hit.y << ' ' << h.hit.w << ' ' << h.hit.h << ' '
              << (h.movesX ? "x" : "y") << '\n';
        return o.str();
    }
    if (cmd.rfind("icons ", 0) == 0) {  // an app's icon, and its own
        const std::string id(cmd.substr(6));
        return iconPathFor(id) + "\nown " + iconPathOwn(id) + (iconsPackage_.empty() ? "" : "\nfrom " + iconsPackage_);
    }
    if (cmd == "icons") {
        // The bar's icons a tile drag can be held over (SET_DOCK_ICON, SET_HOME_ICON).
        std::ostringstream o;
        o << "home " << homeIcon_.x << ' ' << homeIcon_.y << ' ' << homeIcon_.w << ' ' << homeIcon_.h << '\n';
        for (auto &[id, r] : winIcons_) {
            auto it = world.windows.find(id);
            o << "window " << id << " ws " << (it != world.windows.end() ? static_cast<int>(it->second.workspace) : -1) << ' ' << r.x << ' ' << r.y
              << ' ' << r.w << ' ' << r.h << '\n';
        }
        return o.str();
    }
    if (cmd == "clients") {
        std::string o;
        for (auto &[c, cl] : clients_) o += std::to_string(c) + " " + (cl.role.empty() ? "?" : cl.role) + " pid " + std::to_string(cl.pid) + "\n";
        return o.empty() ? "no clients" : o;
    }
    if (cmd == "layers") {
        std::string o;
        for (auto &[h, l] : world.layers)
            o += std::to_string(h) + " " + l.nameSpace + " layer " + std::to_string(l.layer) + " at " + std::to_string(l.rect.x) + "," +
                 std::to_string(l.rect.y) + " " + std::to_string(l.rect.w) + "x" + std::to_string(l.rect.h) +
                 (hitboxOff_.count(l.nameSpace) ? " (no hitbox)" : "") + layerGlassText(l.nameSpace) + "\n";
        return o.empty() ? "no layer surfaces" : o;
    }
    if (cmd == "settings") {
        std::ostringstream o;
        o << "dock_width " << settings_.dockWidth << "\nshell_layout " << settings_.shellLayout << " compact " << settings_.shellCompact
          << "\nmax_windows " << mainLimit() << "\nui_dark " << settings_.uiDark
          << "\n";
        o << "window_radius " << look_.windowRadius << " heights " << heights_.window << '/' << heights_.popout << (look_.heightsSet ? "" : " (core's)")
          << "\nblur radius " << look_.blur.radius << " passes " << look_.blur.passes << " windows " << look_.blurWindows << " popouts "
          << look_.blurPopouts << " dock " << look_.blurDock << "\nbloom " << look_.rim.bloom_strength << ' ' << look_.rim.bloom_px << "px tail "
          << look_.rim.bloom_tail << " back " << look_.rim.bloom_back << "\nmotion " << look_.motionStyle << "\nrules"
          << (rulesApplied_ ? "" : " (not sent)") << ":";
        for (auto &[id, r] : rules_) o << ' ' << id << (r.blur ? "=glass@" : "=opaque@") << r.opacity << (r.appBlur ? "" : ",no-app-blur");
        o << "\nlook file " << qs::shellConfPath() << (appearanceApplied_ ? "" : " (not read)") << " radius " << appearanceLast_.radiusPx
          << " blur " << appearanceLast_.blurWindows << appearanceLast_.blurPopouts << appearanceLast_.blurDock << " motion "
          << appearanceLast_.motionStyle << " cursor " << appearanceLast_.cursorSize;
        o << "\napp blur:";
        for (ms_handle s : blurCurrent_) o << ' ' << s;
        o << '\n';
        return o.str();
    }
    return "myshell interface: windows | tiles | components | clients | layers | settings | overview [toggle|open|close]";
}

}  // namespace stillwater::iface

STILLWATER_PLUGIN(stillwater::iface::Interface)
