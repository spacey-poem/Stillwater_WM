#include "services/app_menu_config.hpp"

#include "services/app_menu.hpp"
#include "services/app_menu_keys.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

std::string lowerStr(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool containsWord(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || needle.size() > haystack.size()) return false;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
        const bool leftOk = pos == 0 || !std::isalnum(static_cast<unsigned char>(haystack[pos - 1]));
        const size_t end = pos + needle.size();
        const bool rightOk = end == haystack.size() || !std::isalnum(static_cast<unsigned char>(haystack[end]));
        if (leftOk && rightOk) return true;
        pos = end;
    }
    return false;
}

int64_t stampOf(const std::string &path) {
    if (path.empty()) return 0;
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000ll + st.st_mtim.tv_nsec;
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ---- built-in starter JSON templates (same format as data/app-menus/classes/*.json) ----

constexpr const char *kBrowserTemplate = R"json({
  "version": 1,
  "class": "browser",
  "search": { "include_native_menus": true, "include_unlisted": true },
  "menus": [
    {
      "title": "File",
      "items": [
        { "label": "New Tab", "match": { "keys": "Ctrl+T", "alt": ["New Tab"] } },
        { "label": "New Window", "match": { "keys": "Ctrl+N", "alt": ["New Window"] } },
        { "label": "New Incognito Window", "match": { "keys": "Ctrl+Shift+N", "alt": ["New Incognito Window", "New Private Window"] } },
        { "label": "Reopen Closed Tab", "match": { "keys": "Ctrl+Shift+T", "alt": ["Reopen closed tab", "Restore closed tab"] } },
        { "type": "separator" },
        { "label": "Save Page", "match": { "keys": "Ctrl+S", "alt": ["Save page as", "Save Page", "Save as"] } },
        { "label": "Print", "match": { "keys": "Ctrl+P", "alt": ["Print"] } },
        { "type": "separator" },
        { "label": "Downloads", "match": { "keys": "Ctrl+J", "alt": ["Downloads"] } },
        { "label": "Bookmarks", "match": { "keys": "Ctrl+Shift+O", "alt": ["Bookmarks", "Bookmark Manager"] } },
        { "label": "History", "match": { "keys": "Ctrl+H", "alt": ["History"] } }
      ]
    },
    {
      "title": "Edit",
      "items": [
        { "label": "Undo", "match": { "keys": "Ctrl+Z", "alt": ["Undo"] } },
        { "label": "Redo", "match": { "keys": "Ctrl+Y", "alt": ["Redo"] } },
        { "type": "separator" },
        { "label": "Cut", "match": { "keys": "Ctrl+X", "alt": ["Cut"] } },
        { "label": "Copy", "match": { "keys": "Ctrl+C", "alt": ["Copy"] } },
        { "label": "Paste", "match": { "keys": "Ctrl+V", "alt": ["Paste"] } },
        { "type": "separator" },
        { "label": "Find", "match": { "keys": "Ctrl+F", "alt": ["Find", "Find in page"] } },
        { "label": "Settings", "match": { "keys": "Ctrl+,", "alt": ["Settings", "Preferences"] } }
      ]
    },
    {
      "title": "View",
      "items": [
        { "label": "Reload", "match": { "keys": "Ctrl+R", "alt": ["Reload", "Refresh"] } },
        { "type": "separator" },
        { "label": "Zoom In", "match": { "keys": "Ctrl++", "alt": ["Zoom in"] } },
        { "label": "Zoom Out", "match": { "keys": "Ctrl+-", "alt": ["Zoom out"] } },
        { "label": "Reset Zoom", "match": { "keys": "Ctrl+0", "alt": ["Actual size", "Reset zoom"] } },
        { "type": "separator" },
        { "label": "Full Screen", "match": { "keys": "F11", "alt": ["Full screen", "Fullscreen"] } },
        { "label": "Developer Tools", "match": { "keys": "Ctrl+Shift+I", "alt": ["Developer tools", "Web Developer Tools", "Inspect"] } }
      ]
    },
    {
      "title": "Tabs",
      "items": [
        { "label": "New Tab", "match": { "keys": "Ctrl+T", "alt": ["New Tab"] } },
        { "label": "Close Tab", "match": { "keys": "Ctrl+W", "alt": ["Close tab", "Close"] } },
        { "label": "Reopen Closed Tab", "match": { "keys": "Ctrl+Shift+T", "alt": ["Reopen closed tab"] } },
        { "label": "Search Tabs", "match": { "keys": "Ctrl+Shift+A", "alt": ["Tab search", "Search tabs"] } }
      ]
    },
    {
      "title": "Help",
      "items": [
        { "label": "Help", "match": { "keys": "F1", "alt": ["Help", "Help Center"] } },
        { "label": "About", "match": { "alt": ["About Google Chrome", "About Chromium", "About Firefox", "About"] } }
      ]
    }
  ]
})json";

constexpr const char *kFileManagerTemplate = R"json({
  "version": 1,
  "class": "file-manager",
  "search": { "include_native_menus": true, "include_unlisted": true },
  "menus": [
    {
      "title": "File",
      "items": [
        { "label": "New Folder", "match": { "keys": "Ctrl+Shift+N", "alt": ["New Folder", "Create Folder"] } },
        { "label": "New Tab", "match": { "keys": "Ctrl+T", "alt": ["New Tab"] } },
        { "label": "New Window", "match": { "keys": "Ctrl+N", "alt": ["New Window"] } },
        { "type": "separator" },
        { "label": "Open", "match": { "alt": ["Open"] } },
        { "label": "Rename", "match": { "keys": "F2", "alt": ["Rename"] } },
        { "label": "Move to Trash", "match": { "alt": ["Move to Trash", "Delete"] } },
        { "type": "separator" },
        { "label": "Properties", "match": { "keys": "Alt+Return", "alt": ["Properties"] } }
      ]
    },
    {
      "title": "Edit",
      "items": [
        { "label": "Undo", "match": { "keys": "Ctrl+Z", "alt": ["Undo"] } },
        { "type": "separator" },
        { "label": "Cut", "match": { "keys": "Ctrl+X", "alt": ["Cut"] } },
        { "label": "Copy", "match": { "keys": "Ctrl+C", "alt": ["Copy"] } },
        { "label": "Paste", "match": { "keys": "Ctrl+V", "alt": ["Paste"] } },
        { "label": "Select All", "match": { "keys": "Ctrl+A", "alt": ["Select All"] } },
        { "type": "separator" },
        { "label": "Search", "match": { "keys": "Ctrl+F", "alt": ["Search", "Find", "Filter"] } },
        { "label": "Preferences", "match": { "keys": "Ctrl+,", "alt": ["Preferences", "Settings"] } }
      ]
    },
    {
      "title": "View",
      "items": [
        { "label": "View Options", "match": { "alt": ["View Options", "Sort"] } },
        { "label": "List View", "match": { "alt": ["List View", "List"] } },
        { "label": "Grid View", "match": { "alt": ["Grid View", "Icons", "Grid"] } },
        { "type": "separator" },
        { "label": "Show Hidden Files", "match": { "keys": "Ctrl+H", "alt": ["Show Hidden Files", "Hidden Files"] } },
        { "label": "Zoom In", "match": { "keys": "Ctrl++", "alt": ["Zoom In"] } },
        { "label": "Zoom Out", "match": { "keys": "Ctrl+-", "alt": ["Zoom Out"] } },
        { "label": "Reset Zoom", "match": { "keys": "Ctrl+0", "alt": ["Reset Zoom", "Normal Size"] } }
      ]
    },
    {
      "title": "Go",
      "items": [
        { "label": "Back", "match": { "keys": "Alt+Left", "alt": ["Back", "Previous"] } },
        { "label": "Forward", "match": { "keys": "Alt+Right", "alt": ["Forward", "Next"] } },
        { "label": "Up", "match": { "keys": "Alt+Up", "alt": ["Up", "Parent Folder"] } },
        { "label": "Home", "match": { "keys": "Alt+Home", "alt": ["Home"] } },
        { "label": "Reload", "match": { "keys": "Ctrl+R", "alt": ["Reload", "Refresh"] } }
      ]
    },
    {
      "title": "Help",
      "items": [
        { "label": "Main Menu", "kind": "macro", "safety": "navigate", "steps": [ { "op": "open", "match": { "role": "button", "alt": ["Main Menu", "Open Menu", "Menu"] } } ] },
        { "label": "Keyboard Shortcuts", "match": { "alt": ["Keyboard Shortcuts"] } },
        { "label": "About", "match": { "alt": ["About Files", "About Nautilus", "About Dolphin", "About"] } }
      ]
    }
  ]
})json";

constexpr const char *kOfficeTemplate = R"json({
  "version": 1,
  "class": "office",
  "search": { "include_native_menus": true, "include_unlisted": true },
  "menus": [
    {
      "title": "File",
      "items": [
        { "label": "New", "match": { "keys": "Ctrl+N", "alt": ["Spreadsheet", "Text Document", "New"] } },
        { "label": "Open", "match": { "keys": "Ctrl+O", "alt": ["Open"] } },
        { "type": "separator" },
        { "label": "Save", "match": { "keys": "Ctrl+S", "alt": ["Save"] } },
        { "label": "Save As", "match": { "keys": "Ctrl+Shift+S", "alt": ["Save As"] } },
        { "label": "Export as PDF", "match": { "alt": ["Export as PDF", "Export Directly as PDF", "Export PDF"] } },
        { "type": "separator" },
        { "label": "Print Preview", "match": { "alt": ["Print Preview"] } },
        { "label": "Print", "match": { "keys": "Ctrl+P", "alt": ["Print"] } }
      ]
    },
    {
      "title": "Edit",
      "items": [
        { "label": "Undo", "match": { "keys": "Ctrl+Z", "alt": ["Undo"] } },
        { "label": "Redo", "match": { "keys": "Ctrl+Y", "alt": ["Redo"] } },
        { "type": "separator" },
        { "label": "Cut", "match": { "keys": "Ctrl+X", "alt": ["Cut"] } },
        { "label": "Copy", "match": { "keys": "Ctrl+C", "alt": ["Copy"] } },
        { "label": "Paste", "match": { "keys": "Ctrl+V", "alt": ["Paste"] } },
        { "label": "Paste Special", "match": { "alt": ["Paste Special"] } },
        { "type": "separator" },
        { "label": "Find and Replace", "match": { "keys": "Ctrl+H", "alt": ["Find and Replace", "Find & Replace", "Find"] } }
      ]
    },
    {
      "title": "View",
      "items": [
        { "label": "Freeze Rows and Columns", "match": { "alt": ["Freeze Rows and Columns", "Freeze Cells", "Freeze Panes"] } },
        { "label": "Show Formulas", "match": { "alt": ["Show Formula", "Show Formulas"] } },
        { "label": "Formula Bar", "match": { "alt": ["Formula Bar"] } },
        { "type": "separator" },
        { "label": "Zoom", "match": { "alt": ["Zoom", "Zoom & View Layout"] } },
        { "label": "Full Screen", "match": { "keys": "F11", "alt": ["Full Screen", "Fullscreen"] } }
      ]
    },
    {
      "title": "Data",
      "items": [
        { "label": "AutoFilter", "match": { "alt": ["AutoFilter", "Filter"] } },
        { "label": "Sort Ascending", "match": { "alt": ["Sort Ascending"] } },
        { "label": "Sort Descending", "match": { "alt": ["Sort Descending"] } },
        { "label": "Sort", "match": { "alt": ["Sort"] } },
        { "type": "separator" },
        { "label": "Pivot Table", "match": { "alt": ["Pivot Table", "Insert Pivot Table"] } },
        { "label": "Chart", "match": { "alt": ["Chart", "Insert Chart"] } },
        { "label": "Function", "match": { "alt": ["Function", "Insert Function"] } }
      ]
    },
    {
      "title": "Help",
      "items": [
        { "label": "Help", "match": { "keys": "F1", "alt": ["LibreOffice Help", "Help"] } },
        { "label": "About", "match": { "alt": ["About LibreOffice", "About"] } }
      ]
    }
  ]
})json";

constexpr const char *kGenericTemplate = R"json({
  "version": 1,
  "class": "generic",
  "search": { "include_native_menus": true, "include_unlisted": true },
  "menus": [
    {
      "title": "File",
      "items": [
        { "label": "New", "match": { "keys": "Ctrl+N", "alt": ["New", "New Tab", "New Window"] } },
        { "label": "Open", "match": { "keys": "Ctrl+O", "alt": ["Open"] } },
        { "label": "Save", "match": { "keys": "Ctrl+S", "alt": ["Save"] } },
        { "label": "Save As", "match": { "keys": "Ctrl+Shift+S", "alt": ["Save As"] } },
        { "label": "Export", "match": { "alt": ["Export", "Export as PDF"] } },
        { "label": "Print", "match": { "keys": "Ctrl+P", "alt": ["Print"] } }
      ]
    },
    {
      "title": "Edit",
      "items": [
        { "label": "Undo", "match": { "keys": "Ctrl+Z", "alt": ["Undo"] } },
        { "label": "Redo", "match": { "keys": "Ctrl+Y", "alt": ["Redo"] } },
        { "type": "separator" },
        { "label": "Cut", "match": { "keys": "Ctrl+X", "alt": ["Cut"] } },
        { "label": "Copy", "match": { "keys": "Ctrl+C", "alt": ["Copy"] } },
        { "label": "Paste", "match": { "keys": "Ctrl+V", "alt": ["Paste"] } },
        { "label": "Select All", "match": { "keys": "Ctrl+A", "alt": ["Select All"] } },
        { "type": "separator" },
        { "label": "Find", "match": { "keys": "Ctrl+F", "alt": ["Find", "Search"] } },
        { "label": "Preferences", "match": { "keys": "Ctrl+,", "alt": ["Preferences", "Settings"] } }
      ]
    },
    {
      "title": "View",
      "items": [
        { "label": "Zoom In", "match": { "keys": "Ctrl++", "alt": ["Zoom In"] } },
        { "label": "Zoom Out", "match": { "keys": "Ctrl+-", "alt": ["Zoom Out"] } },
        { "label": "Reset Zoom", "match": { "keys": "Ctrl+0", "alt": ["Reset Zoom", "Actual Size"] } },
        { "label": "Full Screen", "match": { "keys": "F11", "alt": ["Full Screen", "Fullscreen"] } }
      ]
    },
    {
      "title": "Help",
      "items": [
        { "label": "Keyboard Shortcuts", "match": { "alt": ["Keyboard Shortcuts"] } },
        { "label": "Help", "match": { "keys": "F1", "alt": ["Help"] } },
        { "label": "About", "match": { "alt": ["About"] } }
      ]
    }
  ]
})json";

// ---- JSON conversion helpers ----

AppMenuMatcher parseMatcher(const json::Value &v) {
    AppMenuMatcher m;
    if (!v.isObject()) return m;
    m.source = lowerStr(v.str("source"));
    m.role = lowerStr(v.str("role"));
    m.keys = v.str("keys");
    m.within = v.str("within");
    m.path = v.str("path");
    if (const json::Value *a = v.get("alt"); a && a->isArray()) {
        for (const json::Value &item : a->a)
            if (item.kind == json::Value::String && !item.s.empty()) m.alt.push_back(item.s);
    }
    return m;
}

json::Value dumpMatcher(const AppMenuMatcher &m) {
    json::Value v;
    v.kind = json::Value::Object;
    auto addStr = [&](const char *k, const std::string &s) {
        if (s.empty()) return;
        json::Value sv;
        sv.kind = json::Value::String;
        sv.s = s;
        v.o.emplace_back(k, std::move(sv));
    };
    addStr("source", m.source);
    addStr("role", m.role);
    addStr("keys", m.keys);
    addStr("within", m.within);
    addStr("path", m.path);
    if (!m.alt.empty()) {
        json::Value arr;
        arr.kind = json::Value::Array;
        for (const std::string &a : m.alt) {
            json::Value sv;
            sv.kind = json::Value::String;
            sv.s = a;
            arr.a.push_back(std::move(sv));
        }
        v.o.emplace_back("alt", std::move(arr));
    }
    return v;
}

AppMenuStep parseStep(const json::Value &v) {
    AppMenuStep st;
    if (!v.isObject()) {
        st.op = AppMenuStep::Unknown;
        return st;
    }
    parseAppMenuStepOp(v.str("op"), st.op);
    if (const json::Value *m = v.get("match")) st.match = parseMatcher(*m);
    st.action = v.str("action");
    return st;
}

json::Value dumpStep(const AppMenuStep &st) {
    json::Value v;
    v.kind = json::Value::Object;
    json::Value op;
    op.kind = json::Value::String;
    op.s = appMenuStepOpName(st.op);
    v.o.emplace_back("op", std::move(op));
    if (!st.match.empty()) v.o.emplace_back("match", dumpMatcher(st.match));
    if (!st.action.empty()) {
        json::Value ac;
        ac.kind = json::Value::String;
        ac.s = st.action;
        v.o.emplace_back("action", std::move(ac));
    }
    return v;
}

AppMenuEntryDef parseEntry(const json::Value &v) {
    AppMenuEntryDef e;
    if (v.kind == json::Value::String && (v.s == "-" || v.s == "separator")) {
        e.kind = AppMenuEntryDef::Separator;
        return e;
    }
    if (!v.isObject()) return e;
    const std::string type = lowerStr(v.str("type"));
    const std::string kind = lowerStr(v.str("kind"));
    if (type == "separator" || kind == "separator") {
        e.kind = AppMenuEntryDef::Separator;
        return e;
    }
    e.label = v.str("label");
    if (const json::Value *m = v.get("match")) e.match = parseMatcher(*m);
    if (const json::Value *on = v.get("open_native"); on && on->kind == json::Value::Bool) e.openNative = on->b;
    if (const json::Value *sf = v.get("safety"); sf && sf->kind == json::Value::String) parseAppMenuSafety(sf->s, e.safety);
    if (const json::Value *steps = v.get("steps"); steps && steps->isArray()) {
        e.kind = AppMenuEntryDef::Macro;
        for (const json::Value &sv : steps->a) e.steps.push_back(parseStep(sv));
    } else if (kind == "macro") {
        e.kind = AppMenuEntryDef::Macro;
    } else if (const json::Value *kids = v.get("items"); kids && kids->isArray()) {
        e.kind = AppMenuEntryDef::Submenu;
        for (const json::Value &kv : kids->a) e.items.push_back(parseEntry(kv));
    } else if (kind == "submenu" || e.openNative) {
        e.kind = AppMenuEntryDef::Submenu;
    } else {
        e.kind = AppMenuEntryDef::Item;
    }
    return e;
}

json::Value dumpEntry(const AppMenuEntryDef &e) {
    json::Value v;
    v.kind = json::Value::Object;
    auto addStr = [&](const char *k, const std::string &s) {
        json::Value sv;
        sv.kind = json::Value::String;
        sv.s = s;
        v.o.emplace_back(k, std::move(sv));
    };
    if (e.kind == AppMenuEntryDef::Separator) {
        addStr("type", "separator");
        return v;
    }
    addStr("label", e.label);
    if (e.kind == AppMenuEntryDef::Macro) {
        addStr("kind", "macro");
        if (e.safety != AppMenuSafety::Navigate) addStr("safety", appMenuSafetyName(e.safety));
        json::Value steps;
        steps.kind = json::Value::Array;
        for (const AppMenuStep &st : e.steps) steps.a.push_back(dumpStep(st));
        v.o.emplace_back("steps", std::move(steps));
        return v;
    }
    if (!e.match.empty()) v.o.emplace_back("match", dumpMatcher(e.match));
    if (e.openNative) {
        json::Value bv;
        bv.kind = json::Value::Bool;
        bv.b = true;
        v.o.emplace_back("open_native", std::move(bv));
    }
    if (e.kind == AppMenuEntryDef::Submenu && !e.items.empty()) {
        json::Value arr;
        arr.kind = json::Value::Array;
        for (const AppMenuEntryDef &k : e.items) arr.a.push_back(dumpEntry(k));
        v.o.emplace_back("items", std::move(arr));
    }
    return v;
}

// ---- candidate collection for default config generation ----

struct Candidate {
    std::string source;  // "dbusmenu", "menubar", "control", "title"
    std::string role;
    std::string label;
    std::string keys;
    std::string within;
    std::string path;
    bool submenu = false;
};

void collectDbus(const std::vector<MenuItem> &items, const std::string &path, std::vector<Candidate> &out) {
    for (const MenuItem &m : items) {
        if (m.type == "separator" || !m.visible || m.label.empty()) continue;
        const std::string next = path.empty() ? m.label : path + " > " + m.label;
        if (m.submenu && !m.items.empty()) collectDbus(m.items, next, out);
        else out.push_back({"dbusmenu", "menu item", m.label, m.shortcut, "", next, m.submenu});
    }
}

void collectBar(const std::vector<AtspiMenuNode> &nodes, const std::string &path, std::vector<Candidate> &out) {
    for (const AtspiMenuNode &n : nodes) {
        if (n.separator || n.item.label.empty()) continue;
        const std::string next = path.empty() ? n.item.label : path + " > " + n.item.label;
        if (!n.items.empty()) collectBar(n.items, next, out);
        else out.push_back({"menubar", n.item.role, n.item.label, n.item.shortcut, n.item.within, next, false});
    }
}

void collectCandidates(const MenuTree *dbus, const AtspiTree *atspi, std::vector<Candidate> &out) {
    if (dbus && dbus->available) collectDbus(dbus->menus, "", out);
    if (atspi) {
        collectBar(atspi->menuBar, "", out);
        for (const AtspiItem &it : atspi->items) {
            if (it.label.empty()) continue;
            out.push_back({it.title ? "title" : "control", it.role, it.label, it.shortcut, it.within, it.label, it.popup || it.title});
        }
    }
}

const Candidate *bestCandidate(const AppMenuMatcher &m, const std::vector<Candidate> &cands) {
    const Candidate *best = nullptr;
    int bestScore = 0;
    for (const Candidate &c : cands) {
        const int s = appMenuMatchScore(m, c.source, c.role, c.label, c.keys, c.within, c.path);
        if (s > bestScore) {
            bestScore = s;
            best = &c;
        }
    }
    return best;
}

bool resolveEntry(const AppMenuEntryDef &def, const std::vector<Candidate> &cands, AppMenuEntryDef &out) {
    if (def.kind == AppMenuEntryDef::Separator) {
        out = def;
        return true;
    }
    if (def.kind == AppMenuEntryDef::Macro) {
        if (def.steps.empty()) return false;
        AppMenuEntryDef resolved = def;
        for (AppMenuStep &st : resolved.steps) {
            if (st.op == AppMenuStep::Shell || st.op == AppMenuStep::Scroll || st.op == AppMenuStep::Keys) continue;
            const Candidate *c = bestCandidate(st.match, cands);
            if (!c) return false;
            st.match.source = c->source;
            st.match.role = c->role;
            if (!c->path.empty()) st.match.path = c->path;
            if (!c->within.empty()) st.match.within = c->within;
            if (st.match.keys.empty() && !c->keys.empty()) st.match.keys = c->keys;
        }
        out = std::move(resolved);
        return true;
    }
    if (def.kind == AppMenuEntryDef::Submenu && !def.openNative) {
        AppMenuEntryDef resolved = def;
        resolved.items.clear();
        for (const AppMenuEntryDef &kid : def.items) {
            AppMenuEntryDef rk;
            if (resolveEntry(kid, cands, rk)) resolved.items.push_back(std::move(rk));
        }
        bool hasReal = false;
        for (const AppMenuEntryDef &k : resolved.items)
            if (k.kind != AppMenuEntryDef::Separator) hasReal = true;
        if (!hasReal) return false;
        out = std::move(resolved);
        return true;
    }
    const Candidate *c = bestCandidate(def.match, cands);
    if (!c) return false;
    out = def;
    out.match.source = c->source;
    out.match.role = c->role;
    if (!c->path.empty()) out.match.path = c->path;
    if (!c->within.empty()) out.match.within = c->within;
    if (out.match.keys.empty() && !c->keys.empty()) out.match.keys = c->keys;
    return true;
}

void trimSeparators(std::vector<AppMenuEntryDef> &items) {
    std::vector<AppMenuEntryDef> clean;
    clean.reserve(items.size());
    for (AppMenuEntryDef &it : items) {
        if (it.kind == AppMenuEntryDef::Separator) {
            if (clean.empty() || clean.back().kind == AppMenuEntryDef::Separator) continue;
        }
        clean.push_back(std::move(it));
    }
    while (!clean.empty() && clean.back().kind == AppMenuEntryDef::Separator) clean.pop_back();
    items = std::move(clean);
}

}  // namespace

const char *appMenuSafetyName(AppMenuSafety s) {
    switch (s) {
    case AppMenuSafety::Read: return "read";
    case AppMenuSafety::Navigate: return "navigate";
    case AppMenuSafety::Edit: return "edit";
    case AppMenuSafety::Confirm: return "confirm";
    }
    return "navigate";
}

bool parseAppMenuSafety(std::string_view text, AppMenuSafety &out) {
    const std::string t = lowerStr(text);
    if (t == "read") return out = AppMenuSafety::Read, true;
    if (t == "navigate" || t.empty()) return out = AppMenuSafety::Navigate, true;
    if (t == "edit") return out = AppMenuSafety::Edit, true;
    if (t == "confirm") return out = AppMenuSafety::Confirm, true;
    return false;
}

const char *appMenuStepOpName(AppMenuStep::Op op) {
    switch (op) {
    case AppMenuStep::Press: return "press";
    case AppMenuStep::Open: return "open";
    case AppMenuStep::Shell: return "shell";
    case AppMenuStep::Scroll: return "scroll";
    case AppMenuStep::Keys: return "keys";
    case AppMenuStep::Unknown: break;
    }
    return "unknown";
}

bool parseAppMenuStepOp(std::string_view text, AppMenuStep::Op &out) {
    const std::string t = lowerStr(text);
    if (t == "press") return out = AppMenuStep::Press, true;
    if (t == "open") return out = AppMenuStep::Open, true;
    if (t == "shell") return out = AppMenuStep::Shell, true;
    if (t == "scroll") return out = AppMenuStep::Scroll, true;
    if (t == "keys" || t == "shortcut") return out = AppMenuStep::Keys, true;
    out = AppMenuStep::Unknown;
    return false;
}

std::string normalizeAppMenuId(std::string_view appId) {
    std::string id = lowerStr(appId);
    constexpr std::string_view kDesktop = ".desktop";
    if (id.size() > kDesktop.size() && id.compare(id.size() - kDesktop.size(), kDesktop.size(), kDesktop) == 0)
        id.resize(id.size() - kDesktop.size());
    std::string out;
    out.reserve(id.size());
    for (unsigned char c : id) {
        if (std::isalnum(c) || c == '.' || c == '-' || c == '_') out += char(c);
        else if (c == ' ' || c == '/') out += '_';
    }
    while (out.find("..") != std::string::npos) out.replace(out.find(".."), 2, ".");
    while (!out.empty() && (out.front() == '.' || out.front() == '_')) out.erase(out.begin());
    return out;
}

bool parseAppMenuConfig(std::string_view jsonText, AppMenuConfig &out, std::string *error) {
    const json::Value root = json::parse(jsonText);
    if (!root.isObject()) {
        if (error) *error = "root must be a JSON object";
        return false;
    }
    AppMenuConfig cfg;
    cfg.version = int(root.num("version", 1));
    cfg.appId = root.str("app_id");
    cfg.appClass = lowerStr(root.str("class", "generic"));
    if (const json::Value *g = root.get("generated"); g && g->kind == json::Value::Bool) cfg.generated = g->b;
    cfg.generatedBy = lowerStr(root.str("generated_by"));
    if (const json::Value *st = root.get("shortcuts_trusted"); st && st->kind == json::Value::Bool) cfg.shortcutsTrusted = st->b;
    if (const json::Value *s = root.get("search"); s && s->isObject()) {
        if (const json::Value *n = s->get("include_native_menus"); n && n->kind == json::Value::Bool) cfg.search.includeNativeMenus = n->b;
        if (const json::Value *u = s->get("include_unlisted"); u && u->kind == json::Value::Bool) cfg.search.includeUnlisted = u->b;
        cfg.search.maxResults = std::max(0, int(s->num("max_results", 0)));
    }
    if (const json::Value *menus = root.get("menus"); menus && menus->isArray()) {
        for (const json::Value &mv : menus->a) {
            if (!mv.isObject()) continue;
            AppMenuGroupDef g;
            g.title = mv.str("title");
            if (g.title.empty()) continue;
            if (const json::Value *items = mv.get("items"); items && items->isArray()) {
                for (const json::Value &iv : items->a) g.items.push_back(parseEntry(iv));
            }
            cfg.menus.push_back(std::move(g));
        }
    }
    if (const json::Value *scs = root.get("shortcuts"); scs && scs->isArray()) {
        for (const json::Value &sv : scs->a) {
            if (!sv.isObject()) continue;
            AppMenuShortcutItem it;
            it.label = sv.str("label");
            it.path = sv.str("path");
            it.keys = sv.str("keys");
            it.role = sv.str("role", "menu item");
            if (!it.label.empty() && !it.keys.empty()) cfg.shortcuts.push_back(std::move(it));
        }
    }
    out = std::move(cfg);
    return true;
}

std::string dumpAppMenuConfig(const AppMenuConfig &cfg) {
    json::Value root;
    root.kind = json::Value::Object;
    auto addStr = [&](json::Value &obj, const char *k, const std::string &s) {
        if (s.empty()) return;
        json::Value sv;
        sv.kind = json::Value::String;
        sv.s = s;
        obj.o.emplace_back(k, std::move(sv));
    };
    json::Value ver;
    ver.kind = json::Value::Number;
    ver.n = cfg.version;
    root.o.emplace_back("version", std::move(ver));
    addStr(root, "app_id", cfg.appId);
    addStr(root, "class", cfg.appClass);
    json::Value gen;
    gen.kind = json::Value::Bool;
    gen.b = cfg.generated;
    root.o.emplace_back("generated", std::move(gen));
    addStr(root, "generated_by", cfg.generatedBy);
    if (cfg.shortcutsTrusted) {
        json::Value st;
        st.kind = json::Value::Bool;
        st.b = true;
        root.o.emplace_back("shortcuts_trusted", std::move(st));
    }

    json::Value search;
    search.kind = json::Value::Object;
    json::Value sn;
    sn.kind = json::Value::Bool;
    sn.b = cfg.search.includeNativeMenus;
    search.o.emplace_back("include_native_menus", std::move(sn));
    json::Value su;
    su.kind = json::Value::Bool;
    su.b = cfg.search.includeUnlisted;
    search.o.emplace_back("include_unlisted", std::move(su));
    if (cfg.search.maxResults > 0) {
        json::Value mr;
        mr.kind = json::Value::Number;
        mr.n = cfg.search.maxResults;
        search.o.emplace_back("max_results", std::move(mr));
    }
    root.o.emplace_back("search", std::move(search));

    json::Value menus;
    menus.kind = json::Value::Array;
    for (const AppMenuGroupDef &g : cfg.menus) {
        json::Value gv;
        gv.kind = json::Value::Object;
        addStr(gv, "title", g.title);
        json::Value items;
        items.kind = json::Value::Array;
        for (const AppMenuEntryDef &e : g.items) items.a.push_back(dumpEntry(e));
        gv.o.emplace_back("items", std::move(items));
        menus.a.push_back(std::move(gv));
    }
    root.o.emplace_back("menus", std::move(menus));
    if (!cfg.shortcuts.empty()) {
        json::Value scs;
        scs.kind = json::Value::Array;
        for (const AppMenuShortcutItem &sc : cfg.shortcuts) {
            json::Value sv;
            sv.kind = json::Value::Object;
            addStr(sv, "label", sc.label);
            addStr(sv, "path", sc.path);
            addStr(sv, "keys", sc.keys);
            if (!sc.role.empty() && sc.role != "menu item") addStr(sv, "role", sc.role);
            scs.a.push_back(std::move(sv));
        }
        root.o.emplace_back("shortcuts", std::move(scs));
    }
    return json::dump(root) + '\n';
}

bool loadAppMenuConfig(const std::string &path, AppMenuConfig &out) {
    const std::string text = readFile(path);
    if (text.empty()) return false;
    return parseAppMenuConfig(text, out);
}

bool saveAppMenuConfig(const std::string &path, const AppMenuConfig &cfg) {
    if (path.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << dumpAppMenuConfig(cfg);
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

std::string classifyAppMenu(std::string_view appId, std::string_view desktopCategories,
                            const MenuTree *dbus, const AtspiTree *atspi) {
    const std::string id = normalizeAppMenuId(appId);
    const auto hasId = [&](std::initializer_list<std::string_view> list) {
        for (std::string_view s : list)
            if (id.find(s) != std::string::npos) return true;
        return false;
    };
    if (hasId({"chrome", "chromium", "firefox", "brave", "vivaldi", "edge", "epiphany", "zen-browser"})) return "browser";
    if (hasId({"nautilus", "dolphin", "thunar", "nemo", "pcmanfm", "files-neo"})) return "file-manager";
    if (hasId({"libreoffice", "soffice", "calc", "writer", "impress", "onlyoffice", "wps"})) return "office";

    const std::string cats = lowerStr(desktopCategories);
    if (containsWord(cats, "webbrowser")) return "browser";
    if (containsWord(cats, "filemanager")) return "file-manager";
    if (containsWord(cats, "spreadsheet") || containsWord(cats, "wordprocessor") || containsWord(cats, "presentation") ||
        containsWord(cats, "office"))
        return "office";

    // Light heuristic fallback from exposed controls.
    std::vector<Candidate> cands;
    collectCandidates(dbus, atspi, cands);
    bool hasTabs = false, hasReload = false, hasSheetHint = false, hasFolderHint = false;
    for (const Candidate &c : cands) {
        const std::string l = plainLabel(c.label);
        if (c.role == "page tab") hasTabs = true;
        if (l == "reload" || l == "refresh") hasReload = true;
        if (l.find("freeze") != std::string::npos || l.find("formula") != std::string::npos || l == "autofilter") hasSheetHint = true;
        if (l == "new folder" || l == "list view" || l == "grid view" || l == "show hidden files") hasFolderHint = true;
    }
    if (hasTabs && hasReload) return "browser";
    if (hasSheetHint) return "office";
    if (hasFolderHint) return "file-manager";
    return "generic";
}

AppMenuConfig builtInAppMenuTemplate(std::string_view appClass) {
    const std::string c = lowerStr(appClass);
    const char *src = kGenericTemplate;
    if (c == "browser") src = kBrowserTemplate;
    else if (c == "file-manager") src = kFileManagerTemplate;
    else if (c == "office") src = kOfficeTemplate;
    AppMenuConfig cfg;
    parseAppMenuConfig(src, cfg);
    return cfg;
}

bool appMenuSourcesHaveContent(const MenuTree *dbus, const AtspiTree *atspi) {
    if (dbus && dbus->available && !dbus->menus.empty()) return true;
    if (atspi && (!atspi->menuBar.empty() || !atspi->items.empty())) return true;
    return false;
}

int appMenuMatchScore(const AppMenuMatcher &m, std::string_view source, std::string_view role,
                      std::string_view label, std::string_view keys, std::string_view within,
                      std::string_view path) {
    if (m.empty()) return 0;
    if (!m.source.empty()) {
        if (m.source == "atspi") {
            if (source == "dbusmenu") return 0;
        } else if (m.source != source) {
            return 0;
        }
    }
    if (!m.role.empty() && lowerStr(role).find(m.role) == std::string::npos) return 0;
    if (!m.within.empty() && lowerStr(within).find(lowerStr(m.within)) == std::string::npos) return 0;

    int score = 0;
    const std::string plain = plainLabel(label);
    const std::string pathLower = lowerStr(path);
    const std::string wantPath = lowerStr(m.path);
    if (!wantPath.empty() && pathLower == wantPath) score += 120;

    // Shortcut match is locale-independent, so it ranks high when present.
    if (!m.keys.empty() && !keys.empty() && lowerStr(m.keys) == lowerStr(keys)) score += 90;

    // Label / synonym match.
    int labelScore = 0;
    for (const std::string &a : m.alt) {
        const std::string pa = plainLabel(a);
        if (pa.empty()) continue;
        if (plain == pa) labelScore = std::max(labelScore, 100);
        else if (containsWord(plain, pa)) labelScore = std::max(labelScore, 50);
    }
    // If label alternatives are specified, require either a label match or an exact path/shortcut match.
    if (!m.alt.empty() && labelScore == 0 && score == 0) return 0;
    score += labelScore;

    if (score == 0 && m.alt.empty() && m.keys.empty() && m.path.empty()) return 0;
    if (source == "dbusmenu") score += 6;
    else if (source == "menubar") score += 5;
    else if (source == "title") score += 3;
    return score;
}

AppMenuConfig generateDefaultAppMenuConfig(std::string_view appId, std::string_view appClass,
                                           const MenuTree *dbus, const AtspiTree *atspi,
                                           const AppMenuConfig &tmpl) {
    AppMenuConfig cfg;
    cfg.version = tmpl.version > 0 ? tmpl.version : 1;
    cfg.appId = normalizeAppMenuId(appId);
    cfg.appClass = appClass.empty() ? tmpl.appClass : lowerStr(appClass);
    cfg.generated = true;
    cfg.generatedBy = "template";
    cfg.search = tmpl.search;

    std::vector<Candidate> cands;
    collectCandidates(dbus, atspi, cands);

    for (const AppMenuGroupDef &g : tmpl.menus) {
        AppMenuGroupDef out;
        out.title = g.title;
        for (const AppMenuEntryDef &e : g.items) {
            AppMenuEntryDef resolved;
            if (resolveEntry(e, cands, resolved)) out.items.push_back(std::move(resolved));
        }
        trimSeparators(out.items);
        if (!out.items.empty()) cfg.menus.push_back(std::move(out));
    }
    return cfg;
}

std::string extractJsonObject(std::string_view text) {
    // Strip ```json ... ``` or ``` ... ``` fences if present.
    if (const size_t fence = text.find("```"); fence != std::string_view::npos) {
        const size_t lineEnd = text.find('\n', fence);
        const size_t close = lineEnd == std::string_view::npos ? std::string_view::npos : text.find("```", lineEnd + 1);
        if (lineEnd != std::string_view::npos && close != std::string_view::npos) {
            text = text.substr(lineEnd + 1, close - (lineEnd + 1));
        }
    }
    const size_t open = text.find('{');
    const size_t close = text.rfind('}');
    if (open == std::string_view::npos || close == std::string_view::npos || close <= open) return {};
    return std::string(text.substr(open, close - open + 1));
}

namespace {
bool isKnownShellAction(std::string_view a) {
    return a == "window.new" || a == "window.minimize" || a == "window.close" || a == "window.quit" ||
           a == "overview.toggle" || a == "settings.open" || a == "capture.hide" || a == "capture.show" ||
           a == "media.toggle" || a == "media.play-pause" || a == "media.next" || a == "media.previous" ||
           a == "tabs.new" || a == "appmenu.scan" || a == "appmenu.scan.deep" || a == "appmenu.learn";
}

bool isKnownScrollAction(std::string_view a) {
    return a == "up" || a == "down" || a == "left" || a == "right" || a == "top" || a == "bottom";
}
}  // namespace

AppMenuValidationStats validateAppMenuConfig(AppMenuConfig &cfg, std::string_view appId,
                                             const MenuTree *dbus, const AtspiTree *atspi,
                                             const std::vector<AppMenuShortcutItem> &fallbackShortcuts,
                                             int maxMenus, int maxItemsPerMenu) {
    AppMenuValidationStats stats;
    cfg.version = 1;
    if (!appId.empty()) cfg.appId = normalizeAppMenuId(appId);
    if (cfg.appClass.empty()) cfg.appClass = classifyAppMenu(cfg.appId, "", dbus, atspi);

    // Collect live candidates plus trusted shortcuts (from cfg or existing file).
    std::vector<Candidate> cands;
    collectCandidates(dbus, atspi, cands);
    const auto &scList = cfg.shortcuts.empty() ? fallbackShortcuts : cfg.shortcuts;
    for (const AppMenuShortcutItem &sc : scList) {
        if (sc.label.empty() || sc.keys.empty()) continue;
        if (parseShortcutSequence(sc.keys).empty()) continue;
        cands.push_back({"shortcut", sc.role.empty() ? "menu item" : sc.role, sc.label, sc.keys, "", sc.path, false});
    }

    const std::function<bool(AppMenuEntryDef &)> validateEntry = [&](AppMenuEntryDef &e) -> bool {
        if (e.kind == AppMenuEntryDef::Separator) return true;
        if (e.label.empty()) {
            ++stats.droppedItems;
            return false;
        }
        if (e.kind == AppMenuEntryDef::Macro) {
            if (e.steps.empty()) {
                ++stats.droppedItems;
                return false;
            }
            for (AppMenuStep &st : e.steps) {
                switch (st.op) {
                case AppMenuStep::Shell:
                    if (!isKnownShellAction(st.action)) {
                        ++stats.droppedItems;
                        return false;
                    }
                    break;
                case AppMenuStep::Scroll:
                    if (!isKnownScrollAction(st.action)) {
                        ++stats.droppedItems;
                        return false;
                    }
                    break;
                case AppMenuStep::Keys: {
                    const std::string canon = canonicalShortcut(st.action);
                    if (canon.empty()) {
                        ++stats.droppedInvalidKeys;
                        ++stats.droppedItems;
                        return false;
                    }
                    st.action = canon;
                    break;
                }
                case AppMenuStep::Press:
                case AppMenuStep::Open: {
                    if (st.match.empty()) {
                        ++stats.droppedItems;
                        return false;
                    }
                    const Candidate *c = bestCandidate(st.match, cands);
                    if (!c) {
                        ++stats.droppedItems;
                        return false;
                    }
                    st.match.source = c->source;
                    st.match.role = c->role;
                    if (!c->path.empty()) st.match.path = c->path;
                    if (!c->within.empty()) st.match.within = c->within;
                    break;
                }
                case AppMenuStep::Unknown:
                    ++stats.droppedItems;
                    return false;
                }
            }
            return true;
        }
        if (e.kind == AppMenuEntryDef::Submenu && !e.openNative) {
            std::vector<AppMenuEntryDef> kept;
            int realCount = 0;
            for (AppMenuEntryDef &kid : e.items) {
                if (kid.kind != AppMenuEntryDef::Separator && realCount >= maxItemsPerMenu) {
                    ++stats.droppedItems;
                    continue;
                }
                if (validateEntry(kid)) {
                    if (kid.kind != AppMenuEntryDef::Separator) ++realCount;
                    kept.push_back(std::move(kid));
                }
            }
            trimSeparators(kept);
            if (realCount == 0) {
                ++stats.droppedItems;
                return false;
            }
            e.items = std::move(kept);
            return true;
        }
        // Item or open_native submenu: must resolve to a live control/menu/shortcut.
        if (e.match.empty()) e.match.alt.push_back(e.label);
        const Candidate *c = bestCandidate(e.match, cands);
        if (!c) {
            ++stats.droppedItems;
            return false;
        }
        e.match.source = c->source;
        e.match.role = c->role;
        if (!c->path.empty()) e.match.path = c->path;
        if (!c->within.empty()) e.match.within = c->within;
        if (e.match.keys.empty() && !c->keys.empty()) e.match.keys = c->keys;
        return true;
    };

    // Sanitize shortcuts array if present.
    std::vector<AppMenuShortcutItem> cleanSc;
    for (AppMenuShortcutItem &sc : cfg.shortcuts) {
        const std::string canon = canonicalShortcut(sc.keys);
        if (sc.label.empty() || canon.empty()) {
            ++stats.droppedInvalidKeys;
            continue;
        }
        sc.keys = canon;
        cleanSc.push_back(std::move(sc));
    }
    cfg.shortcuts = std::move(cleanSc);

    std::vector<AppMenuGroupDef> keptMenus;
    for (AppMenuGroupDef &g : cfg.menus) {
        if (int(keptMenus.size()) >= maxMenus) {
            ++stats.droppedMenus;
            continue;
        }
        std::vector<AppMenuEntryDef> keptItems;
        int realItems = 0;
        for (AppMenuEntryDef &e : g.items) {
            if (e.kind != AppMenuEntryDef::Separator && realItems >= maxItemsPerMenu) {
                ++stats.droppedItems;
                continue;
            }
            if (validateEntry(e)) {
                if (e.kind != AppMenuEntryDef::Separator) ++realItems;
                keptItems.push_back(std::move(e));
            }
        }
        trimSeparators(keptItems);
        if (realItems == 0) {
            ++stats.droppedMenus;
            continue;
        }
        g.items = std::move(keptItems);
        stats.keptItems += realItems;
        keptMenus.push_back(std::move(g));
    }
    cfg.menus = std::move(keptMenus);
    stats.keptMenus = int(cfg.menus.size());
    return stats;
}

// ---- AppMenuStore ----

void AppMenuStore::setConfigDir(std::string dir) {
    if (configDir_ == dir) return;
    configDir_ = std::move(dir);
    apps_.clear();
}

void AppMenuStore::setClassDir(std::string dir) {
    if (classDir_ == dir) return;
    classDir_ = std::move(dir);
    classes_.clear();
}

std::string AppMenuStore::pathForApp(std::string_view appId) const {
    const std::string id = normalizeAppMenuId(appId);
    if (configDir_.empty() || id.empty()) return {};
    return configDir_ + '/' + id + ".json";
}

std::string AppMenuStore::pathForClass(std::string_view appClass) const {
    const std::string c = normalizeAppMenuId(appClass);
    if (classDir_.empty() || c.empty()) return {};
    return classDir_ + '/' + c + ".json";
}

std::shared_ptr<const AppMenuConfig> AppMenuStore::classTemplate(std::string_view appClass) {
    const std::string key = appClass.empty() ? std::string("generic") : lowerStr(appClass);
    const std::string path = pathForClass(key);
    const int64_t st = stampOf(path);
    auto &entry = classes_[key];
    if (entry.stamp == st && entry.cfg) return entry.cfg;
    entry.stamp = st;
    if (st > 0) {
        auto parsed = std::make_shared<AppMenuConfig>();
        if (loadAppMenuConfig(path, *parsed)) {
            entry.cfg = parsed;
            return entry.cfg;
        }
    }
    entry.cfg = std::make_shared<AppMenuConfig>(builtInAppMenuTemplate(key));
    return entry.cfg;
}

std::shared_ptr<const AppMenuConfig> AppMenuStore::get(std::string_view appId, std::string_view desktopCategories,
                                                       const MenuTree *dbus, const AtspiTree *atspi,
                                                       bool allowGenerate, bool *didGenerate) {
    if (didGenerate) *didGenerate = false;
    const std::string key = normalizeAppMenuId(appId);
    if (key.empty()) return nullptr;

    const std::string path = pathForApp(key);
    const int64_t st = stampOf(path);
    auto &entry = apps_[key];
    if (st > 0) {
        if (entry.stamp == st && entry.cfg) return entry.cfg;
        entry.stamp = st;
        auto parsed = std::make_shared<AppMenuConfig>();
        if (loadAppMenuConfig(path, *parsed)) {
            entry.cfg = parsed;
            return entry.cfg;
        }
        return nullptr;
    }

    // Absent on disk: lazily generate once sources have content.
    if (!allowGenerate || !appMenuSourcesHaveContent(dbus, atspi)) return nullptr;
    const std::string cls = classifyAppMenu(key, desktopCategories, dbus, atspi);
    const std::shared_ptr<const AppMenuConfig> tmpl = classTemplate(cls);
    AppMenuConfig gen = generateDefaultAppMenuConfig(key, cls, dbus, atspi, *tmpl);
    if (gen.empty()) return nullptr;
    if (!path.empty()) saveAppMenuConfig(path, gen);
    if (didGenerate) *didGenerate = true;
    entry.stamp = stampOf(path);
    entry.cfg = std::make_shared<AppMenuConfig>(std::move(gen));
    return entry.cfg;
}

bool AppMenuStore::resetApp(std::string_view appId) {
    const std::string key = normalizeAppMenuId(appId);
    if (key.empty()) return false;
    apps_.erase(key);
    const std::string path = pathForApp(key);
    if (path.empty()) return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec);
}

void AppMenuStore::clearCache() {
    apps_.clear();
    classes_.clear();
}

}  // namespace stillwater::svc
