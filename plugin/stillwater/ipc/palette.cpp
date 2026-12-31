// The command palette's place in the interface: the shell's providers come
// in as SHELL_PALETTE lines (services/palette_model.cpp has the format) and
// are searched here; what is chosen goes back as
//
//   EVENT:SHELL_OPEN palette opened                      the palette opened (lazy providers fill in)
//   EVENT:SHELL_OPEN palette activate <pid> <item> <action> <recent|->
//   EVENT:SHELL_OPEN palette settings <page>             the Settings app on that page
//   EVENT:SHELL_OPEN palette sync                        push everything again
//
// (fields percent-encoded). The shell's CommandPaletteManager answers
// (activateMirrored, mirrorSync). A reload keeps the mirror (stashed).
//
//   msg plugin palette [status]       providers, items, the query, the rows
//   msg plugin palette open|close     as the palette opening or closing
//   msg plugin palette type <text>    typed one character at a time (the space rules run)
//   msg plugin palette set <text>     the box set to it at once
//   msg plugin palette key enter|up|down|tab|backtab|esc|bs|copy|space
//   msg plugin palette click|menu <row>, ctx <i>, chip <title>
//   msg plugin palette rows           the result rows
//   msg plugin palette bench <query>  the search's cost
//   msg plugin palette feed <line>    a SHELL_PALETTE line by hand
//   msg plugin palette sync           ask the shell for everything

#include "interface.hpp"
#include "util/utf8.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <sstream>

namespace stillwater::iface {
namespace {

std::string enc(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

std::string word(std::string_view &s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    const size_t sp = s.find(' ');
    std::string w(s.substr(0, sp));
    s = sp == std::string_view::npos ? std::string_view{} : s.substr(sp + 1);
    return w;
}

}  // namespace

void Interface::paletteEnsure() {
    if (palette_) return;
    paletteModel_ = std::make_unique<svc::PaletteModel>();
    palette_ = std::make_unique<svc::PaletteController>(*paletteModel_);
}

void Interface::paletteCommand(std::string_view args) {
    paletteEnsure();
    palette_->nowMs = static_cast<int64_t>(host.timeMs());
    std::string_view rest = args;
    const std::string verb = word(rest);
    if (verb == "toggle" || verb == "open" || verb == "close") {
        // The way in from the shell: the popout's, or (built without Skia) the controller alone.
        std::string text;
        for (char c : rest) text += c;
        if (!paletteUiCommand(verb, svc::pctDecodeField(text))) {
            if (verb == "close") palette_->closed();
            else palette_->opened();
        }
    } else {
        // Recent is the plugin's (ipc/palette_native.cpp): the shell's list is left out.
        if (verb == "recent") return;
        // The shell's Settings Timer entries are the plugin's now (ipc/timers.cpp): its
        // provider for that group is left out, and a reset gets the plugin's back.
        if (args.rfind("provider ", 0) == 0) {
            std::string_view r = args.substr(9);
            const std::string pid = word(r), group = word(r);
            if (svc::pctDecodeField(group) == "Settings Timer" && pid != "plugin.timers") return;
            // A group a native provider owns (ipc/palette_native.cpp): the shell's goes quiet.
            // Its line is kept either way, for when the native one turns off (paletteNativeRefresh).
            paletteNativeInit();
            // Nor may a line from outside be one of ours: what a row of ours does, only we say.
            for (const NativePalette &n : paletteNatives_)
                if (n.pid == svc::pctDecodeField(pid)) return;
            if (pid.rfind("plugin.", 0) != 0 && paletteNativeShellLine(svc::pctDecodeField(group), svc::pctDecodeField(pid), args)) return;
        }
        const bool had = paletteModel_->hasData();
        if (paletteModel_->feed(args)) {
            if (args.rfind("reset", 0) == 0) {
                timersFeedPalette();
                for (NativePalette &n : paletteNatives_) {  // the reset dropped them all
                    n.last.clear();
                    n.on = false;
                    n.shell.clear();
                    n.shellPid.clear();
                }
                paletteNativeRefresh("");
                dbusPaletteRefeed();  // and the D-Bus providers (ipc/shell_bus_glue.cpp)
            }
            palette_->modelChanged();
            paletteUiRefresh();
            // The first push from a shell that mirrors: the popout may take the palette over.
            if (!had && paletteModel_->hasData()) skiaBarSync();
        }
    }
    palettePump();
}

std::string Interface::palettePump() {
    if (!palette_) return {};
    std::string said;
    for (svc::PaletteAction &a : palette_->takeActions()) {
        std::string line;
        switch (a.kind) {
        case svc::PaletteAction::Opened:
            paletteNativeOpened();  // the apps catalog, the windows, the app's menus as they are now
            dbusPaletteOpened();    // D-Bus providers hear PaletteOpened (ipc/shell_bus_glue.cpp)
            line = "palette opened";
            break;
        case svc::PaletteAction::Activate:
            if (!a.d.empty()) paletteRecentRecord(a.a, a.d);  // the row Recent shows ("" for This App)
            if (paletteNativeActivate(a.a, a.b, a.c)) {
                said += "native " + a.a + " " + a.c + '\n';
                break;
            }
            if (a.a.rfind("plugin.", 0) == 0) break;  // the plugin's own (Settings Timer: the editor does it)
            if (dbusPaletteActivate(a.a, a.b, a.c)) {   // a provider registered over D-Bus: its ItemActivated
                said += "dbus " + a.a + " " + a.b + '\n';
                break;
            }
            // A group the shell still serves: its provider carries it out (Recent is kept here).
            line = "palette activate " + enc(a.a) + ' ' + enc(a.b) + ' ' + enc(a.c) + " -";
            break;
        case svc::PaletteAction::Entered:
            if (a.a == "plugin.appmenu") paletteAtspiEntered(a.c);
            break;
        case svc::PaletteAction::Copy:
            clipboard_.copyText(a.a, "stillwater.palette");  // (the old shell did it once: nobody else does)
            said += "copied " + a.a + '\n';
            break;
        case svc::PaletteAction::Settings:
            // The Skia Settings app (ui/shell_actions.cpp), no longer the shell's QML one.
            openSettingsApp(a.a);
            said += "settings " + a.a + '\n';
            break;
        case svc::PaletteAction::Timer:
            // The timer editor is the clock popout's (shell_ui/popouts/calendar_timers.cpp) for now: the
            // palette's sheet turns into it.
            said += "timer " + a.a + " " + a.b + (paletteUiTimer(a.a, a.b) ? "\n" : " (no clock popout)\n");
            break;
        case svc::PaletteAction::Close:
            said += "close\n";
            if (!paletteUiClose()) palette_->closed();
            break;
        }
        if (!line.empty()) {
            broadcast("EVENT:SHELL_OPEN " + line);
            said += "sent " + line + '\n';
        }
    }
    paletteAtspiSettle();
    return said;
}

// A Chrome Tabs pick (action tab:<tabId>:<chromeWindowId>): the extension switches to the tab,
// and the Wayland window showing that Chrome window comes up (found by its title, as the dock
// menu finds its tabs).
void Interface::browserTabsPaletteActivate(const std::string &action) {
    int tabId = 0, winId = 0;
    if (!browserTabs_ || std::sscanf(action.c_str(), "tab:%d:%d", &tabId, &winId) != 2) return;
    browserTabs_->activateTab(tabId, winId);
    uint64_t target = 0;
    for (const auto &[id, w] : world.windows) {
        if (!svc::BrowserTabs::isBrowser(w.appId)) continue;
        for (const svc::BrowserTab &t : browserTabs_->tabsForWindow(w.title, w.focused()))
            if (t.windowId == winId) target = id;
        if (target) break;
    }
    if (target) {
        host.setMinimized(target, false);
        host.activate(target);
    }
}

void Interface::paletteUnload(std::ostream &o) {
    if (!paletteModel_) return;
    for (const std::string &line : paletteModel_->stash()) o << "palette\t" << line << '\n';
}

void Interface::paletteRestore(std::string_view line) {
    paletteEnsure();
    if (paletteModel_->feed(line)) palette_->modelChanged();
}

std::string Interface::paletteMsg(std::string_view args) {
    paletteEnsure();
    svc::PaletteModel &m = *paletteModel_;
    svc::PaletteController &c = *palette_;
    c.nowMs = static_cast<int64_t>(host.timeMs());
    std::string_view rest = args;
    const std::string verb = word(rest);

    const auto rowsText = [&] {
        std::ostringstream o;
        const std::string *group = nullptr;
        int i = 0;
        for (const svc::PaletteRow &r : m.rows()) {
            if (i == 40) {
                o << "... " << m.rows().size() - 40 << " more\n";
                break;
            }
            if (!group || *group != *r.group) o << "-- " << *r.group << '\n';
            group = r.group;
            o << (i == c.current() ? "> " : "  ") << i << ' ' << r.e->text;
            if (!r.e->desc.empty()) o << "  (" << r.e->desc << ')';
            o << "  [" << r.score << (r.hasChildren() ? " branch" : "") << (r.hasContext() ? " menu" : "") << ']';
            if (i == c.contextRow())
                for (size_t k = 0; k < c.contextItems().size(); ++k)
                    o << "\n      " << (int(k) == c.contextIndex() ? "* " : "  ") << c.contextItems()[k].text
                      << (c.contextItems()[k].action.empty() ? " (detail)" : "");
            o << '\n';
            ++i;
        }
        return o.str();
    };
    const auto status = [&] {
        std::ostringstream o;
        o << "providers " << m.providerCount() << ", items " << m.itemCount() << "\nbox \"" << c.text() << "\"";
        const auto path = m.treePath();
        if (!path.empty()) {
            o << " in";
            for (const std::string &p : path) o << " › " << p;
        }
        if (c.calcMode()) {
            const svc::CalcResult &r = c.calcResult();
            o << "\ncalc " << (r.ok ? r.text : r.incomplete ? "(incomplete)" : r.error);
            if (const svc::CalcResult *shown = c.calcShown())
                for (size_t k = 0; k < shown->forms.size(); ++k)
                    o << "\n  " << (int(k) == c.formIndex() ? "* " : "  ") << shown->forms[k].label << ": " << shown->forms[k].text;
        }
        if (c.chips().size() > 1) {
            o << "\nchips";
            for (const svc::PaletteChip &chip : c.chips()) o << (chip.title == c.activeChip() ? " [" : " ") << chip.title << " " << chip.count << (chip.title == c.activeChip() ? "]" : "");
        }
        o << "\n" << rowsText();
        return o.str();
    };
    if (verb.empty() || verb == "status") return status();
    if (verb == "rows") return rowsText();
    if (verb == "native") return paletteNativeMsg();
    if (verb == "feed") {  // as the shell's line: native-owned groups are dropped
        if (!svc::PaletteModel().feed(rest)) return "not a SHELL_PALETTE line";
        paletteCommand(rest);
    } else if (verb == "open") {
        c.opened();
    } else if (verb == "close") {
        c.closed();
    } else if (verb == "type") {
        std::string text = c.text();
        for (char32_t cp : utf8::decode(rest)) {
            utf8::append(text, cp);
            c.edited(text);
            text = c.text();
        }
    } else if (verb == "set") {
        c.edited(std::string(rest));
    } else if (verb == "key") {
        const std::string k = word(rest);
        if (k == "enter") c.enter();
        else if (k == "up") c.up();
        else if (k == "down") c.down();
        else if (k == "tab") c.tab();
        else if (k == "backtab") c.backtab();
        else if (k == "esc") c.escape();
        else if (k == "bs") {
            if (!c.backspaceOnEmpty() && !c.text().empty()) {
                std::u32string t = utf8::decode(c.text());
                t.pop_back();
                c.edited(utf8::encode(t));
            }
        } else if (k == "copy") c.copy();
        else if (k == "space") c.edited(c.text() + " ");  // (msg trims a typed trailing space)
        else return "keys: enter up down tab backtab esc bs copy space";
    } else if (verb == "click" || verb == "menu") {
        const int row = std::atoi(std::string(rest).c_str());
        if (verb == "click") c.clickRow(row);
        else c.rightClickRow(row);
    } else if (verb == "ctx") {
        c.clickContext(std::atoi(std::string(rest).c_str()));
    } else if (verb == "chip") {
        c.clickChip(std::string(rest));
    } else if (verb == "bench") {
        const std::string q(rest);
        const auto t0 = std::chrono::steady_clock::now();
        constexpr int n = 200;
        for (int i = 0; i < n; ++i) m.search(q);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / n;
        c.edited(q);
        char buf[160];
        std::snprintf(buf, sizeof buf, "search \"%s\": %.1f us over %zu items, %zu rows\n", q.c_str(), us, m.itemCount(), m.rows().size());
        return buf;
    } else if (verb == "sync") {
        broadcast("EVENT:SHELL_OPEN palette sync");
        return "asked the shell";
    } else {
        return "palette: status rows open close type set key click menu ctx chip bench feed sync";
    }
    // What it decided, sent as the shell hears it, then where it stands.
    const std::string said = palettePump();
    return said + status();
}

}  // namespace stillwater::iface
