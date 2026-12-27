#include "services/app_menu.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>

namespace stillwater::svc {

namespace {

constexpr int kFirstId = 1 << 29;  // dbusmenu's ids are small numbers; one that isn't is stepped over
constexpr int kMaxOpenDepth = 6;

std::string lowered(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool oneOf(std::string_view s, std::initializer_list<std::string_view> list) { return std::find(list.begin(), list.end(), s) != list.end(); }

// `phrase` at the start of `s`, as whole words: "new" is in "new window", not in "newton".
bool startsWith(std::string_view s, std::string_view phrase) {
    return s.substr(0, phrase.size()) == phrase && (s.size() == phrase.size() || !std::isalnum(static_cast<unsigned char>(s[phrase.size()])));
}

bool startsWithAny(std::string_view s, std::initializer_list<std::string_view> list) {
    return std::any_of(list.begin(), list.end(), [&](std::string_view p) { return startsWith(s, p); });
}

bool hasContent(const MenuItem &m) { return m.type != "separator" && m.visible && !m.label.empty(); }

void labelsOf(const std::vector<MenuItem> &items, std::set<std::string> &out) {
    for (const MenuItem &m : items) {
        if (!hasContent(m)) continue;
        if (m.submenu) labelsOf(m.items, out);
        else out.insert(plainLabel(m.label));
    }
}

void idsOf(const std::vector<MenuItem> &items, std::map<int, bool> &out) {
    for (const MenuItem &m : items) {
        out[m.id] = true;
        idsOf(m.items, out);
    }
}

AppMenuHow atspiHow(AppMenuHow::Kind kind, const AtspiItem &item = {}) {
    AppMenuHow h;
    h.kind = kind;
    h.item = item;
    return h;
}

MenuItem note(int id, const char *label) {
    MenuItem m;
    m.id = id;
    m.label = label;
    m.enabled = false;
    return m;
}

MenuItem separator() {
    MenuItem m;
    m.id = -1;
    m.type = "separator";
    return m;
}

void trimMenuSeparators(std::vector<MenuItem> &items) {
    std::vector<MenuItem> out;
    out.reserve(items.size());
    for (MenuItem &m : items) {
        if (m.type == "separator" && (out.empty() || out.back().type == "separator")) continue;
        out.push_back(std::move(m));
    }
    while (!out.empty() && out.back().type == "separator") out.pop_back();
    items = std::move(out);
}

// Live candidate resolved from dbusmenu / AT-SPI menuBar / AT-SPI controls.
struct LiveTarget {
    std::string source;  // "dbusmenu", "menubar", "control", "title"
    std::string role;
    std::string label;
    std::string keys;
    std::string within;
    std::string path;
    bool enabled = true;
    int toggleState = -1;
    std::string toggleType;
    bool submenu = false;
    int dbusId = 0;
    AtspiItem atspiItem;
};

void collectLiveDbus(const std::vector<MenuItem> &items, const std::string &path, std::vector<LiveTarget> &out) {
    for (const MenuItem &m : items) {
        if (!hasContent(m)) continue;
        const std::string next = path.empty() ? m.label : path + " > " + m.label;
        if (m.submenu && !m.items.empty()) {
            collectLiveDbus(m.items, next, out);
        } else {
            LiveTarget t;
            t.source = "dbusmenu";
            t.role = "menu item";
            t.label = m.label;
            t.keys = m.shortcut;
            t.path = next;
            t.enabled = m.enabled;
            t.toggleState = m.toggleState;
            t.toggleType = m.toggleType;
            t.submenu = m.submenu;
            t.dbusId = m.id;
            out.push_back(std::move(t));
        }
    }
}

void collectLiveBar(const std::vector<AtspiMenuNode> &nodes, const std::string &path, std::vector<LiveTarget> &out) {
    for (const AtspiMenuNode &n : nodes) {
        if (n.separator || n.item.label.empty()) continue;
        const std::string next = path.empty() ? n.item.label : path + " > " + n.item.label;
        if (!n.items.empty()) {
            collectLiveBar(n.items, next, out);
        } else {
            LiveTarget t;
            t.source = "menubar";
            t.role = n.item.role;
            t.label = n.item.label;
            t.keys = n.item.shortcut;
            t.within = n.item.within;
            t.path = next;
            t.enabled = n.enabled;
            t.toggleState = n.toggle;
            if (n.toggle >= 0) t.toggleType = n.item.role.find("radio") != std::string::npos ? "radio" : "checkmark";
            t.atspiItem = n.item;
            out.push_back(std::move(t));
        }
    }
}

void collectLiveAll(const AppMenuSources &from, std::vector<LiveTarget> &out) {
    if (from.dbus && from.dbus->available) collectLiveDbus(from.dbus->menus, "", out);
    if (from.atspi) {
        collectLiveBar(from.atspi->menuBar, "", out);
        for (const AtspiItem &it : from.atspi->items) {
            if (it.label.empty()) continue;
            LiveTarget t;
            t.source = it.title ? "title" : "control";
            t.role = it.role;
            t.label = it.label;
            t.keys = it.shortcut;
            t.within = it.within;
            t.path = it.label;
            t.submenu = it.popup || it.title;
            t.atspiItem = it;
            out.push_back(std::move(t));
        }
    }
}

const LiveTarget *matchLive(const AppMenuMatcher &m, const std::vector<LiveTarget> &targets) {
    const LiveTarget *best = nullptr;
    int bestScore = 0;
    for (const LiveTarget &t : targets) {
        const int s = appMenuMatchScore(m, t.source, t.role, t.label, t.keys, t.within, t.path);
        if (s > bestScore) {
            bestScore = s;
            best = &t;
        }
    }
    return best;
}

AppMenuIndexItem makeIndexItem(int id, const std::string &label, const std::string &path, const std::string &shortcut,
                               const std::string &role, const std::string &within, const std::string &source,
                               bool curated, bool enabled, bool submenu, int toggleState) {
    AppMenuIndexItem idx;
    idx.id = id;
    idx.label = label;
    idx.path = path;
    idx.shortcut = shortcut;
    idx.role = role;
    idx.within = within;
    idx.source = source;
    idx.curated = curated;
    idx.enabled = enabled;
    idx.submenu = submenu;
    idx.toggleState = toggleState;
    idx.foldLabel = plainLabel(label);
    idx.foldPath = lowered(path);
    idx.foldKeys = lowered(shortcut);
    return idx;
}

}  // namespace

std::string plainLabel(std::string_view label) {
    std::string s = lowered(label);
    for (const std::string_view dots : {"…", "..."})
        if (s.size() > dots.size() && s.compare(s.size() - dots.size(), dots.size(), dots) == 0) s.resize(s.size() - dots.size());
    return s;
}

const char *menuHomeTitle(MenuHome h) {
    switch (h) {
    case MenuHome::App: return "Menu";
    case MenuHome::File: return "File";
    case MenuHome::Edit: return "Edit";
    case MenuHome::View: return "View";
    case MenuHome::Go: return "Go";
    case MenuHome::Tabs: return "Tabs";
    case MenuHome::Help: return "Help";
    case MenuHome::Controls: break;
    }
    return "Controls";
}

MenuHome menuHomeOf(std::string_view role, std::string_view label, std::string_view keys) {
    if (role == "page tab") return MenuHome::Tabs;
    const std::string k = lowered(keys);
    if (oneOf(k, {"ctrl+n", "ctrl+shift+n", "ctrl+o", "ctrl+s", "ctrl+shift+s", "ctrl+p", "ctrl+q"})) return MenuHome::File;
    if (oneOf(k, {"ctrl+z", "ctrl+shift+z", "ctrl+y", "ctrl+x", "ctrl+c", "ctrl+v", "ctrl+a", "ctrl+f", "ctrl+h"})) return MenuHome::Edit;
    if (oneOf(k, {"ctrl++", "ctrl+-", "ctrl+0", "ctrl+plus", "ctrl+minus", "f11"})) return MenuHome::View;
    if (oneOf(k, {"alt+left", "alt+right", "alt+up", "alt+home"})) return MenuHome::Go;
    if (oneOf(k, {"f1", "ctrl+?"})) return MenuHome::Help;

    const std::string l = plainLabel(label);
    // The button behind which an app without a menu bar keeps its menu.
    if (oneOf(l, {"menu", "main menu", "open menu", "application menu", "open application menu", "app menu", "primary menu"})) return MenuHome::App;
    if (startsWithAny(l, {"new", "open", "save", "print", "export", "import", "share", "close", "recent", "quit", "exit"})) return MenuHome::File;
    if (startsWithAny(l, {"undo", "redo", "cut", "copy", "paste", "delete", "select", "find", "replace", "search", "rename", "duplicate"}))
        return MenuHome::Edit;
    if (startsWithAny(l, {"zoom", "full screen", "fullscreen", "show", "hide", "view", "sidebar", "toggle sidebar", "sort", "list view", "grid view", "layout"}))
        return MenuHome::View;
    if (startsWithAny(l, {"back", "forward", "go", "home", "reload", "refresh", "next", "previous", "up"})) return MenuHome::Go;
    if (startsWithAny(l, {"help", "about", "keyboard shortcuts"})) return MenuHome::Help;
    return MenuHome::Controls;
}

void AppMenu::reset() {
    tree_ = own_ = {};
    index_.clear();
    curated_ = false;
    ids_.clear();
    hows_.clear();
    dbusIds_.clear();
    next_ = 0;
}

int AppMenu::idOf(const std::string &key, const AppMenuHow &how) {
    const auto at = ids_.find(key);
    int id = at != ids_.end() && !dbusIds_.count(at->second) ? at->second : 0;
    if (!id) {
        while (dbusIds_.count(kFirstId + next_)) ++next_;
        id = ids_[key] = kFirstId + next_++;
    }
    hows_[id] = how;
    return id;
}

// A menu bar's entry that was read without opening it.
MenuItem AppMenu::barItem(const AtspiMenuNode &n) {
    if (n.separator) return separator();
    MenuItem m;
    m.label = n.item.label;
    m.shortcut = n.item.shortcut;
    m.enabled = n.enabled;
    m.submenu = !n.items.empty();
    if (n.toggle >= 0) m.toggleType = n.item.role.find("radio") != std::string::npos ? "radio" : "checkmark", m.toggleState = n.toggle;
    AppMenuHow how;
    if (!m.submenu) how = atspiHow(AppMenuHow::Press, n.item);
    m.id = idOf("bar " + n.item.key(), how);
    for (const AtspiMenuNode &k : n.items) m.items.push_back(barItem(k));
    return m;
}

MenuItem AppMenu::item(const AtspiItem &it, const AppMenuSources &from, int depth) {
    const AtspiOutcome::Kind known = from.learned ? from.learned(it) : AtspiOutcome::None;
    MenuItem m;
    m.label = it.label;
    m.shortcut = it.shortcut;
    const std::string key = it.key();
    if ((!it.popup && known != AtspiOutcome::Menu) || !from.canOpen || depth >= kMaxOpenDepth) {
        if (known == AtspiOutcome::Dialog && plainLabel(it.label) == lowered(it.label)) m.label += "…";
        m.id = idOf(key, atspiHow(AppMenuHow::Press, it));
        return m;
    }
    m.submenu = true;
    m.id = idOf(key, atspiHow(AppMenuHow::Open, it));
    const AtspiLevel *l = from.atspi ? from.atspi->level(key) : nullptr;
    if (l && l->state == AtspiLevel::Menu) {
        for (const AtspiItem &k : l->items) m.items.push_back(item(k, from, depth + 1));
    } else if (l && l->state == AtspiLevel::Unreadable) {
        MenuItem stay;
        stay.label = "Continue in " + (from.appName.empty() ? std::string("the app") : from.appName);
        stay.id = idOf("stay " + key, atspiHow(AppMenuHow::Leave));
        m.items.push_back(std::move(stay));
    } else {
        m.items.push_back(note(idOf("wait " + key, {}), l && l->state == AtspiLevel::Nothing ? "Nothing opened" : "Opening…"));
    }
    return m;
}

void AppMenu::buildCurated(const AppMenuConfig &cfg, const AppMenuSources &from, const MenuTree &, MenuTree &tree) {
    std::vector<LiveTarget> targets;
    collectLiveAll(from, targets);

    const std::function<bool(const AppMenuEntryDef &, const std::string &, MenuItem &)> resolve =
        [&](const AppMenuEntryDef &def, const std::string &prefix, MenuItem &out) -> bool {
        if (def.kind == AppMenuEntryDef::Separator) {
            out = separator();
            return true;
        }
        const std::string entryKey = prefix + '/' + def.label;
        if (def.kind == AppMenuEntryDef::Macro) {
            if (def.steps.empty()) return false;
            for (const AppMenuStep &st : def.steps) {
                if (st.op == AppMenuStep::Shell || st.op == AppMenuStep::Scroll || st.op == AppMenuStep::Keys) continue;
                if (!matchLive(st.match, targets)) return false;
            }
            AppMenuHow h;
            h.kind = AppMenuHow::Macro;
            h.steps = def.steps;
            h.safety = def.safety;
            out.label = def.label;
            out.id = idOf("macro " + entryKey, h);
            return true;
        }
        if (def.kind == AppMenuEntryDef::Submenu && !def.openNative) {
            std::vector<MenuItem> kids;
            for (const AppMenuEntryDef &k : def.items) {
                MenuItem km;
                if (resolve(k, entryKey, km)) kids.push_back(std::move(km));
            }
            trimMenuSeparators(kids);
            if (kids.empty()) return false;
            out.label = def.label;
            out.submenu = true;
            out.id = idOf("sub " + entryKey, {});
            out.items = std::move(kids);
            return true;
        }
        const LiveTarget *t = matchLive(def.match, targets);
        if (!t) {
            // For lazy-filled apps (e.g. VS Code / Electron), resolve closed-menu entries from the
            // scanned shortcut map when shortcuts are marked trusted.
            if (cfg.shortcutsTrusted && !cfg.shortcuts.empty() && !def.openNative) {
                const AppMenuShortcutItem *bestSc = nullptr;
                int bestScScore = 0;
                for (const AppMenuShortcutItem &sc : cfg.shortcuts) {
                    const int s = appMenuMatchScore(def.match, "shortcut", sc.role, sc.label, sc.keys, "", sc.path);
                    if (s > bestScScore) {
                        bestScScore = s;
                        bestSc = &sc;
                    }
                }
                if (bestSc) {
                    AppMenuHow h;
                    h.kind = AppMenuHow::Keys;
                    h.keys = bestSc->keys;
                    out.label = def.label.empty() ? bestSc->label : def.label;
                    out.shortcut = bestSc->keys;
                    out.id = idOf("sc " + entryKey + ' ' + bestSc->keys, h);
                    return true;
                }
            }
            return false;
        }
        if (def.openNative && t->source != "dbusmenu" && from.canOpen) {
            AtspiItem opens = t->atspiItem;
            opens.popup = true;
            out = item(opens, from, 0);
            out.label = def.label;
            return true;
        }
        out.label = def.label.empty() ? t->label : def.label;
        out.shortcut = t->keys;
        out.enabled = t->enabled;
        out.toggleState = t->toggleState;
        out.toggleType = t->toggleType;
        if (t->source == "dbusmenu") {
            AppMenuHow h;
            h.kind = AppMenuHow::Dbus;
            h.dbusId = t->dbusId;
            out.id = idOf("cur " + entryKey + " dbus:" + std::to_string(t->dbusId), h);
        } else if (t->submenu && from.canOpen && t->source != "menubar") {
            out = item(t->atspiItem, from, 0);
            if (!def.label.empty()) out.label = def.label;
        } else {
            AppMenuHow h;
            h.kind = AppMenuHow::Press;
            h.item = t->atspiItem;
            out.id = idOf("cur " + entryKey + ' ' + t->atspiItem.key(), h);
        }
        return true;
    };

    for (const AppMenuGroupDef &g : cfg.menus) {
        std::vector<MenuItem> items;
        for (const AppMenuEntryDef &e : g.items) {
            MenuItem m;
            if (resolve(e, g.title, m)) items.push_back(std::move(m));
        }
        trimMenuSeparators(items);
        if (items.empty()) continue;
        MenuItem top;
        top.label = g.title;
        top.submenu = true;
        top.id = idOf("home " + g.title, {});
        top.items = std::move(items);
        tree.menus.push_back(std::move(top));
        tree.available = true;
    }
}

void AppMenu::buildIndex(const AppMenuSources &from, const MenuTree &own, const MenuTree &tree) {
    std::vector<AppMenuIndexItem> idx;
    std::set<int> seenIds;
    std::set<std::string> seenTargetKeys;  // avoids listing a curated alias twice alongside its native entry

    const bool includeNative = !from.config || from.config->search.includeNativeMenus;
    const bool includeUnlisted = !from.config || from.config->search.includeUnlisted;

    // 1. Curated / top-level tree items first (boosted in search).
    const std::function<void(const std::vector<MenuItem> &, const std::string &)> walkTree =
        [&](const std::vector<MenuItem> &items, const std::string &path) {
            for (const MenuItem &m : items) {
                if (!hasContent(m)) continue;
                const std::string next = path.empty() ? m.label : path + " › " + m.label;
                if (m.submenu && !m.items.empty()) {
                    walkTree(m.items, next);
                    continue;
                }
                const AppMenuHow h = how(m.id);
                if (h.kind == AppMenuHow::None) continue;
                std::string tkey;
                if (h.kind == AppMenuHow::Dbus && h.dbusId) tkey = "dbus:" + std::to_string(h.dbusId);
                else if (h.kind == AppMenuHow::Keys) tkey = "sc:" + plainLabel(m.label) + '|' + lowered(h.keys);
                else if (!h.item.path.empty()) tkey = h.item.key();
                if (!tkey.empty() && !seenTargetKeys.insert(tkey).second) continue;
                if (seenIds.insert(m.id).second) {
                    const char *src = "curated";
                    const char *role = "menu item";
                    if (h.kind == AppMenuHow::Macro) src = "macro", role = "macro";
                    else if (h.kind == AppMenuHow::Shell) src = "shell", role = "shell";
                    else if (h.kind == AppMenuHow::Keys) src = "shortcut", role = "shortcut";
                    else if (h.kind == AppMenuHow::Dbus) src = "dbusmenu";
                    else if (h.kind == AppMenuHow::Press || h.kind == AppMenuHow::Open) role = h.item.role.empty() ? "control" : h.item.role.c_str();
                    idx.push_back(makeIndexItem(m.id, m.label, path, m.shortcut, role, h.item.within, src, curated_, m.enabled, m.submenu, m.toggleState));
                }
            }
        };
    walkTree(tree.menus, "");

    // 2. Native menus (all dbusmenu / menuBar entries, so huge bars like Calc's remain searchable).
    if (includeNative && own.available) {
        const std::function<void(const std::vector<MenuItem> &, const std::string &)> walkOwn =
            [&](const std::vector<MenuItem> &items, const std::string &path) {
                for (const MenuItem &m : items) {
                    if (!hasContent(m)) continue;
                    const std::string next = path.empty() ? m.label : path + " › " + m.label;
                    if (m.submenu && !m.items.empty()) {
                        walkOwn(m.items, next);
                        continue;
                    }
                    const AppMenuHow h = how(m.id);
                    if (h.kind == AppMenuHow::None) continue;
                    const std::string tkey = h.kind == AppMenuHow::Dbus ? "dbus:" + std::to_string(h.dbusId ? h.dbusId : m.id) : h.item.key();
                    if (!seenIds.count(m.id) && seenTargetKeys.insert(tkey).second) {
                        seenIds.insert(m.id);
                        const char *src = h.kind == AppMenuHow::Dbus ? "dbusmenu" : "menubar";
                        const std::string role = h.item.role.empty() ? "menu item" : h.item.role;
                        idx.push_back(makeIndexItem(m.id, m.label, path, m.shortcut, role, h.item.within, src, false, m.enabled, m.submenu, m.toggleState));
                    }
                }
            };
        walkOwn(own.menus, "");
    }

    // 3. Remaining AT-SPI controls (toolbar buttons, tabs, popup titles) not already listed.
    if (includeUnlisted && from.atspi) {
        for (const AtspiItem &it : from.atspi->items) {
            if (it.label.empty()) continue;
            const std::string tkey = it.key();
            if (!seenTargetKeys.insert(tkey).second) continue;
            const bool isOpen = (it.popup || it.title) && from.canOpen;
            AppMenuHow h = atspiHow(isOpen ? AppMenuHow::Open : AppMenuHow::Press, it);
            const int id = idOf((isOpen ? "idx-open " : "idx ") + tkey, h);
            if (!seenIds.insert(id).second) continue;
            const std::string path = it.title ? "Menu Bar" : (it.within.empty() ? "Controls" : it.within);
            idx.push_back(makeIndexItem(id, it.label, path, it.shortcut, it.role, it.within, it.title ? "title" : "control", false, true, isOpen, -1));
        }
    }

    // 4. Scanned shortcut map entries (always searchable even when native menus are closed).
    if (from.config && from.config->shortcutsTrusted && !from.config->shortcuts.empty()) {
        for (const AppMenuShortcutItem &sc : from.config->shortcuts) {
            if (sc.label.empty() || sc.keys.empty()) continue;
            const std::string tkey = "sc:" + plainLabel(sc.label) + '|' + lowered(sc.keys);
            if (!seenTargetKeys.insert(tkey).second) continue;
            AppMenuHow h;
            h.kind = AppMenuHow::Keys;
            h.keys = sc.keys;
            const int id = idOf("map " + sc.path + '/' + sc.label + ' ' + sc.keys, h);
            if (!seenIds.insert(id).second) continue;
            idx.push_back(makeIndexItem(id, sc.label, sc.path, sc.keys, sc.role.empty() ? "shortcut" : sc.role, "", "shortcut", false, true, false, -1));
        }
    }

    index_ = std::move(idx);
}

bool AppMenu::build(const AppMenuSources &from) {
    const MenuTree prevTree = tree_;
    const MenuTree prevOwn = own_;
    const std::vector<AppMenuIndexItem> prevIndex = index_;
    const bool prevCurated = curated_;

    MenuTree tree, own;
    hows_.clear();
    dbusIds_.clear();
    curated_ = false;

    const bool dbus = from.dbus && from.dbus->available && std::any_of(from.dbus->menus.begin(), from.dbus->menus.end(), hasContent);
    if (dbus) {
        idsOf(from.dbus->menus, dbusIds_);
        own = *from.dbus;
    } else if (from.atspi) {
        for (const AtspiMenuNode &n : from.atspi->menuBar) own.menus.push_back(barItem(n));
        own.available = !own.menus.empty();
    }

    if (from.config && !from.config->empty()) {
        // Curated mode: compact File / Edit / View / class menu / Help with no Controls dump.
        curated_ = true;
        buildCurated(*from.config, from, own, tree);
    }

    if (!curated_) {
        tree = own;
        // Fallback: sort controls into File, Edit, View, ... (including Controls when no config is set).
        std::set<std::string> known;
        labelsOf(own.menus, known);
        constexpr std::array homes = {MenuHome::App, MenuHome::File, MenuHome::Edit, MenuHome::View, MenuHome::Go, MenuHome::Tabs, MenuHome::Controls, MenuHome::Help};
        std::map<MenuHome, std::vector<MenuItem>> sorted;
        std::map<MenuHome, std::string> last;  // the group the last entry was in, for the separators
        bool titles = false;
        if (from.atspi) {
            for (const AtspiItem &it : from.atspi->items) {
                if (it.title) {  // of a menu bar whose menus are only filled once they open
                    titles = true;
                    if (dbus) continue;
                    AtspiItem opens = it;
                    opens.popup = true;
                    tree.menus.push_back(item(opens, from, 0));
                    tree.available = true;
                }
            }
            const bool hasBar = own.available || titles;
            for (const AtspiItem &it : from.atspi->items) {
                if (it.title || known.count(plainLabel(it.label))) continue;
                MenuHome h = menuHomeOf(it.role, it.label, it.shortcut);
                if (hasBar && h != MenuHome::Tabs) h = MenuHome::Controls;  // the app has its own File
                std::vector<MenuItem> &menu = sorted[h];
                MenuItem m = item(it, from, 0);
                // "Close" twice: which one is said by what is around it.
                if (!it.within.empty()) m.label += " (" + it.within + ")";
                const std::string group = it.within.substr(0, it.within.find(" #"));
                if (!menu.empty() && last[h] != group && menu.size() > 1 && h == MenuHome::Controls) menu.push_back(separator());
                last[h] = group;
                menu.push_back(std::move(m));
            }
        }
        for (const MenuHome h : homes) {
            std::vector<MenuItem> &items = sorted[h];
            if (items.empty()) continue;
            if (h == MenuHome::App && items.size() == 1 && items[0].submenu) {  // the menu button is the menu
                items[0].label = menuHomeTitle(h);
                tree.menus.push_back(std::move(items[0]));
            } else {
                MenuItem m;
                m.label = menuHomeTitle(h);
                m.submenu = true;
                m.id = idOf(std::string("home ") + m.label, {});
                m.items = std::move(items);
                tree.menus.push_back(std::move(m));
            }
            tree.available = true;
        }
    }

    buildIndex(from, own, tree);

    const bool changed = (tree != prevTree) || (own != prevOwn) || (index_ != prevIndex) || (curated_ != prevCurated);
    tree_ = std::move(tree);
    own_ = std::move(own);
    return changed;
}

std::vector<AppMenuIndexItem> AppMenu::search(std::string_view query, size_t limit) const {
    const std::string q = plainLabel(query);
    if (q.empty()) {
        std::vector<AppMenuIndexItem> out;
        out.reserve(limit ? std::min(limit, index_.size()) : index_.size());
        for (const AppMenuIndexItem &it : index_) {
            if (it.curated || out.size() < 25) out.push_back(it);
            if (limit && out.size() >= limit) break;
        }
        return out;
    }

    struct Hit {
        int score;
        size_t pos;
    };
    std::vector<Hit> hits;
    hits.reserve(32);
    for (size_t i = 0; i < index_.size(); ++i) {
        const AppMenuIndexItem &it = index_[i];
        int score = 0;
        if (it.foldLabel == q) score = 200;
        else if (startsWith(it.foldLabel, q)) score = 140;
        else if (it.foldLabel.find(q) != std::string::npos) score = 90;
        else if (!it.foldKeys.empty() && it.foldKeys == q) score = 160;
        else if (!it.foldKeys.empty() && it.foldKeys.find(q) != std::string::npos) score = 60;
        else if (it.foldPath.find(q) != std::string::npos) score = 40;
        if (score == 0) continue;
        if (it.curated) score += 25;
        if (!it.enabled) score -= 20;
        hits.push_back({score, i});
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        if (a.score != b.score) return a.score > b.score;
        return a.pos < b.pos;
    });
    std::vector<AppMenuIndexItem> out;
    const size_t n = limit ? std::min(limit, hits.size()) : hits.size();
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(index_[hits[i].pos]);
    return out;
}

AppMenuHow AppMenu::how(int id) const {
    const auto it = hows_.find(id);
    if (it != hows_.end()) return it->second;
    if (dbusIds_.count(id)) {
        AppMenuHow h;
        h.kind = AppMenuHow::Dbus;
        h.dbusId = id;
        return h;
    }
    return {};
}

std::string AppMenu::text() const {
    std::string out;
    const std::function<void(const std::vector<MenuItem> &, const std::string &)> walk = [&](const std::vector<MenuItem> &items, const std::string &path) {
        for (const MenuItem &m : items) {
            if (!hasContent(m)) continue;
            const std::string at = path.empty() ? m.label : path + " > " + m.label;
            const AppMenuHow h = how(m.id);
            out += "[" + std::to_string(m.id) + "] " + at;
            if (!m.shortcut.empty()) out += "  " + m.shortcut;
            if (m.toggleState >= 0) out += m.toggleState ? "  (on)" : "  (off)";
            if (!m.enabled) out += "  (disabled)";
            if (h.kind == AppMenuHow::Dbus) out += "  <- dbusmenu";
            else if (h.kind == AppMenuHow::Press) out += "  <- press";
            else if (h.kind == AppMenuHow::Open) out += "  <- opens";
            else if (h.kind == AppMenuHow::Macro) out += "  <- macro";
            else if (h.kind == AppMenuHow::Shell) out += "  <- shell";
            else if (h.kind == AppMenuHow::Keys) out += "  <- keys";
            out += '\n';
            walk(m.items, at);
        }
    };
    walk(tree_.menus, "");
    return out;
}

}  // namespace stillwater::svc
