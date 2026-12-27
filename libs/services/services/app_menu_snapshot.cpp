#include "services/app_menu_snapshot.hpp"

#include "services/app_menu.hpp"
#include "services/atspi_rules.hpp"
#include "util/json.hpp"

#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>
#include <vector>

namespace stillwater::svc {

namespace {

json::Value jStr(std::string_view s) {
    json::Value v;
    v.kind = json::Value::String;
    v.s = std::string(s);
    return v;
}

json::Value jBool(bool b) {
    json::Value v;
    v.kind = json::Value::Bool;
    v.b = b;
    return v;
}

json::Value jNum(double d) {
    json::Value v;
    v.kind = json::Value::Number;
    v.n = d;
    return v;
}

void addStrIf(json::Value &obj, const char *key, std::string_view val) {
    if (!val.empty()) obj.o.emplace_back(key, jStr(val));
}

void collectMenuDbus(const std::vector<MenuItem> &items, const std::string &path, int maxEntries,
                     json::Value &out, int &total) {
    for (const MenuItem &m : items) {
        if (m.type == "separator" || !m.visible || m.label.empty()) continue;
        const std::string next = path.empty() ? m.label : path + " > " + m.label;
        if (m.submenu && !m.items.empty()) {
            collectMenuDbus(m.items, next, maxEntries, out, total);
            continue;
        }
        ++total;
        if (int(out.a.size()) >= maxEntries) continue;
        json::Value mv;
        mv.kind = json::Value::Object;
        mv.o.emplace_back("source", jStr("dbusmenu"));
        mv.o.emplace_back("path", jStr(next));
        mv.o.emplace_back("label", jStr(m.label));
        addStrIf(mv, "keys", m.shortcut);
        if (!m.enabled) mv.o.emplace_back("enabled", jBool(false));
        if (m.toggleState >= 0) mv.o.emplace_back("toggle", jBool(m.toggleState != 0));
        out.a.push_back(std::move(mv));
    }
}

void collectMenuBar(const std::vector<AtspiMenuNode> &nodes, const std::string &path, int maxEntries,
                    json::Value &out, int &total) {
    for (const AtspiMenuNode &n : nodes) {
        if (n.separator || n.item.label.empty()) continue;
        const std::string next = path.empty() ? n.item.label : path + " > " + n.item.label;
        if (!n.items.empty()) {
            collectMenuBar(n.items, next, maxEntries, out, total);
            continue;
        }
        ++total;
        if (int(out.a.size()) >= maxEntries) continue;
        json::Value mv;
        mv.kind = json::Value::Object;
        mv.o.emplace_back("source", jStr("menubar"));
        mv.o.emplace_back("path", jStr(next));
        mv.o.emplace_back("label", jStr(n.item.label));
        addStrIf(mv, "keys", n.item.shortcut);
        if (!n.enabled) mv.o.emplace_back("enabled", jBool(false));
        if (n.toggle >= 0) mv.o.emplace_back("toggle", jBool(n.toggle != 0));
        out.a.push_back(std::move(mv));
    }
}

}  // namespace

std::string buildAppMenuSnapshotJson(const AppMenuSnapshotInput &in) {
    json::Value root;
    root.kind = json::Value::Object;
    root.o.emplace_back("schema", jStr("stillwater.app-menu-snapshot/v1"));

    // App metadata.
    json::Value app;
    app.kind = json::Value::Object;
    addStrIf(app, "id", normalizeAppMenuId(in.appId));
    addStrIf(app, "name", in.appName);
    addStrIf(app, "class", in.appClass.empty() ? classifyAppMenu(in.appId, "", in.dbus, in.atspi) : in.appClass);
    addStrIf(app, "title", in.windowTitle);
    if (in.windowW > 0 && in.windowH > 0) {
        json::Value sz;
        sz.kind = json::Value::Array;
        sz.a.push_back(jNum(in.windowW));
        sz.a.push_back(jNum(in.windowH));
        app.o.emplace_back("size", std::move(sz));
    }
    root.o.emplace_back("app", std::move(app));

    // Native menus (dbusmenu / AT-SPI menuBar).
    json::Value menus;
    menus.kind = json::Value::Array;
    int dbusCount = 0, barCount = 0;
    if (in.dbus && in.dbus->available) collectMenuDbus(in.dbus->menus, "", in.maxMenuEntries, menus, dbusCount);
    if (in.atspi && !in.atspi->menuBar.empty()) collectMenuBar(in.atspi->menuBar, "", in.maxMenuEntries, menus, barCount);

    // Controls (with privacy guards + extended AT-SPI metadata).
    json::Value controls;
    controls.kind = json::Value::Array;
    int titleCount = 0, controlCount = 0;
    std::set<std::string> seenControls;
    if (in.atspi) {
        for (const AtspiItem &it : in.atspi->items) {
            if (it.label.empty()) continue;
            if (atspi::isPasswordRole(it.role)) continue;  // never export password inputs
            const std::string dedup = it.role + '\n' + it.label + '\n' + it.within + '\n' + it.shortcut;
            if (!seenControls.insert(dedup).second) continue;
            if (it.title) ++titleCount;
            else ++controlCount;
            if (int(controls.a.size()) >= in.maxControls) continue;

            json::Value cv;
            cv.kind = json::Value::Object;
            cv.o.emplace_back("label", jStr(it.label));
            cv.o.emplace_back("role", jStr(it.role));
            addStrIf(cv, "description", it.description);
            addStrIf(cv, "keys", it.shortcut);
            addStrIf(cv, "within", it.within);
            if (it.popup) cv.o.emplace_back("popup", jBool(true));
            if (it.title) cv.o.emplace_back("title", jBool(true));
            if (it.hasBounds) {
                json::Value b;
                b.kind = json::Value::Array;
                b.a.push_back(jNum(it.x));
                b.a.push_back(jNum(it.y));
                b.a.push_back(jNum(it.w));
                b.a.push_back(jNum(it.h));
                cv.o.emplace_back("bounds", std::move(b));
            }
            if (it.hasValue) {
                json::Value val;
                val.kind = json::Value::Object;
                val.o.emplace_back("current", jNum(it.val));
                val.o.emplace_back("min", jNum(it.valMin));
                val.o.emplace_back("max", jNum(it.valMax));
                if (it.valStep != 0) val.o.emplace_back("step", jNum(it.valStep));
                cv.o.emplace_back("value", std::move(val));
            }
            if (!it.valueText.empty()) {
                std::string t = it.valueText;
                if (t.size() > 120) t.resize(120);
                cv.o.emplace_back("text", jStr(t));
            }
            json::Value states;
            states.kind = json::Value::Array;
            if (!it.enabled) states.a.push_back(jStr("disabled"));
            if (it.checked) states.a.push_back(jStr("checked"));
            if (it.selected) states.a.push_back(jStr("selected"));
            if (it.expanded) states.a.push_back(jStr("expanded"));
            if (it.pressed) states.a.push_back(jStr("pressed"));
            if (it.editable) states.a.push_back(jStr("editable"));
            if (it.focused) states.a.push_back(jStr("focused"));
            if (!states.a.empty()) cv.o.emplace_back("states", std::move(states));

            if (!it.actions.empty()) {
                json::Value acts;
                acts.kind = json::Value::Array;
                for (const std::string &a : it.actions) acts.a.push_back(jStr(a));
                cv.o.emplace_back("actions", std::move(acts));
            }
            controls.a.push_back(std::move(cv));
        }
    }

    // Previously scanned trusted shortcuts (e.g., VS Code / Electron).
    json::Value shortcuts;
    shortcuts.kind = json::Value::Array;
    if (in.config && !in.config->shortcuts.empty()) {
        for (const AppMenuShortcutItem &sc : in.config->shortcuts) {
            if (sc.label.empty() || sc.keys.empty()) continue;
            json::Value sv;
            sv.kind = json::Value::Object;
            sv.o.emplace_back("label", jStr(sc.label));
            addStrIf(sv, "path", sc.path);
            sv.o.emplace_back("keys", jStr(sc.keys));
            shortcuts.a.push_back(std::move(sv));
        }
    }

    // Source summary.
    json::Value sources;
    sources.kind = json::Value::Object;
    sources.o.emplace_back("dbusmenu", jNum(dbusCount));
    sources.o.emplace_back("menubar", jNum(barCount));
    sources.o.emplace_back("titles", jNum(titleCount));
    sources.o.emplace_back("controls", jNum(controlCount));
    sources.o.emplace_back("shortcuts", jNum(shortcuts.a.size()));
    root.o.emplace_back("sources", std::move(sources));

    root.o.emplace_back("controls", std::move(controls));
    root.o.emplace_back("menus", std::move(menus));
    if (!shortcuts.a.empty()) root.o.emplace_back("shortcuts", std::move(shortcuts));

    // Compact instructions for the LLM generating an AppMenuConfig JSON.
    json::Value hint;
    hint.kind = json::Value::Object;
    hint.o.emplace_back("format", jStr("stillwater.app-menu-config/v1"));
    hint.o.emplace_back("goal", jStr("Return only JSON with version=1, app_id, class, generated=true, search, and menus (compact curated File, Edit, View, 1-2 domain menus, Help). Omit raw noisy controls like digits 0-9; keep items grounded in snapshot controls, menus, or shortcuts."));
    hint.o.emplace_back("ops", jStr("press | open | shell | scroll | keys"));
    hint.o.emplace_back("safety", jStr("read | navigate | edit | confirm"));
    root.o.emplace_back("target_schema", std::move(hint));

    return json::dump(root) + '\n';
}

bool saveAppMenuSnapshot(const std::string &path, const AppMenuSnapshotInput &in) {
    if (path.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << buildAppMenuSnapshotJson(in);
        f.close();
        if (!f) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::error_code gone;
        std::filesystem::remove(tmp, gone);
        return false;
    }
    return true;
}

}  // namespace stillwater::svc
