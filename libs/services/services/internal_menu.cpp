#include "services/internal_menu.hpp"

#include <cctype>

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

std::string lowerStr(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

// Single-line JSON dump (no embedded newlines) so it travels safely on myshell-wm.sock.
std::string dumpCompact(const json::Value &v) {
    switch (v.kind) {
    case json::Value::Null: return "null";
    case json::Value::Bool: return v.b ? "true" : "false";
    case json::Value::Number: return json::number(v.n);
    case json::Value::String: return json::quote(v.s);
    case json::Value::Array: {
        std::string o = "[";
        for (size_t i = 0; i < v.a.size(); ++i) {
            if (i) o += ',';
            o += dumpCompact(v.a[i]);
        }
        return o + ']';
    }
    case json::Value::Object: {
        std::string o = "{";
        for (size_t i = 0; i < v.o.size(); ++i) {
            if (i) o += ',';
            o += json::quote(v.o[i].first) + ':' + dumpCompact(v.o[i].second);
        }
        return o + '}';
    }
    }
    return "null";
}

}  // namespace

std::string dumpInternalMenuState(const InternalMenuState &st) {
    json::Value root;
    root.kind = json::Value::Object;
    if (st.pid) root.o.emplace_back("pid", jNum(st.pid));
    if (!st.app.empty()) root.o.emplace_back("app", jStr(st.app));
    if (!st.context.empty()) root.o.emplace_back("context", jStr(st.context));
    if (!st.title.empty()) root.o.emplace_back("title", jStr(st.title));
    if (st.filter.supported || !st.filter.value.empty()) {
        json::Value f;
        f.kind = json::Value::Object;
        f.o.emplace_back("supported", jBool(st.filter.supported));
        if (!st.filter.value.empty()) f.o.emplace_back("value", jStr(st.filter.value));
        if (!st.filter.placeholder.empty()) f.o.emplace_back("placeholder", jStr(st.filter.placeholder));
        root.o.emplace_back("filter", std::move(f));
    }
    json::Value menus;
    menus.kind = json::Value::Array;
    for (const InternalMenuGroup &g : st.menus) {
        json::Value gv;
        gv.kind = json::Value::Object;
        gv.o.emplace_back("title", jStr(g.title));
        json::Value items;
        items.kind = json::Value::Array;
        for (const InternalMenuAction &a : g.items) {
            json::Value iv;
            iv.kind = json::Value::Object;
            if (a.separator) {
                iv.o.emplace_back("type", jStr("separator"));
            } else {
                iv.o.emplace_back("id", jStr(a.id));
                iv.o.emplace_back("label", jStr(a.label));
                if (!a.icon.empty()) iv.o.emplace_back("icon", jStr(a.icon));
                if (!a.shortcut.empty()) iv.o.emplace_back("shortcut", jStr(a.shortcut));
                if (!a.enabled) iv.o.emplace_back("enabled", jBool(false));
                if (a.destructive) iv.o.emplace_back("destructive", jBool(true));
                if (a.toggleState >= 0) iv.o.emplace_back("checked", jNum(a.toggleState));
            }
            items.a.push_back(std::move(iv));
        }
        gv.o.emplace_back("items", std::move(items));
        menus.a.push_back(std::move(gv));
    }
    root.o.emplace_back("menus", std::move(menus));
    return dumpCompact(root);
}

bool parseInternalMenuState(std::string_view jsonText, InternalMenuState &out) {
    const json::Value root = json::parse(jsonText);
    if (!root.isObject()) return false;
    InternalMenuState st;
    st.pid = uint32_t(root.num("pid", 0));
    st.app = root.str("app");
    st.context = root.str("context");
    st.title = root.str("title");
    if (const json::Value *f = root.get("filter"); f && f->isObject()) {
        if (const json::Value *sup = f->get("supported"); sup && sup->kind == json::Value::Bool) st.filter.supported = sup->b;
        st.filter.value = f->str("value");
        st.filter.placeholder = f->str("placeholder");
    }
    if (const json::Value *menus = root.get("menus"); menus && menus->isArray()) {
        for (const json::Value &mv : menus->a) {
            if (!mv.isObject()) continue;
            InternalMenuGroup g;
            g.title = mv.str("title");
            if (g.title.empty()) continue;
            if (const json::Value *items = mv.get("items"); items && items->isArray()) {
                for (const json::Value &iv : items->a) {
                    if (!iv.isObject()) continue;
                    InternalMenuAction a;
                    if (iv.str("type") == "separator") {
                        a.separator = true;
                        g.items.push_back(std::move(a));
                        continue;
                    }
                    a.id = iv.str("id");
                    a.label = iv.str("label");
                    if (a.label.empty()) continue;
                    a.icon = iv.str("icon");
                    a.shortcut = iv.str("shortcut");
                    if (const json::Value *en = iv.get("enabled"); en && en->kind == json::Value::Bool) a.enabled = en->b;
                    if (const json::Value *ds = iv.get("destructive"); ds && ds->kind == json::Value::Bool) a.destructive = ds->b;
                    if (const json::Value *ck = iv.get("checked"); ck && ck->kind == json::Value::Number) a.toggleState = ck->n >= 0 ? (ck->n != 0 ? 1 : 0) : -1;
                    g.items.push_back(std::move(a));
                }
            }
            if (!g.items.empty()) st.menus.push_back(std::move(g));
        }
    }
    out = std::move(st);
    return true;
}

MenuTree buildInternalMenuTree(const InternalMenuState &st, std::vector<std::string> &actionIds) {
    MenuTree tree;
    actionIds.clear();
    int nextId = kInternalMenuFirstId;
    const auto alloc = [&](const std::string &action) {
        const int id = nextId++;
        actionIds.push_back(action);
        return id;
    };
    for (const InternalMenuGroup &g : st.menus) {
        if (g.title.empty() || g.items.empty()) continue;
        MenuItem top;
        top.id = alloc("");
        top.label = g.title;
        top.submenu = true;
        for (const InternalMenuAction &a : g.items) {
            MenuItem mi;
            if (a.separator) {
                mi.id = -1;
                mi.type = "separator";
            } else {
                mi.id = alloc(a.id);
                mi.label = a.label;
                mi.icon = a.icon;
                mi.shortcut = a.shortcut;
                mi.enabled = a.enabled;
                if (a.toggleState >= 0) {
                    mi.toggleType = "checkmark";
                    mi.toggleState = a.toggleState;
                }
            }
            top.items.push_back(std::move(mi));
        }
        tree.menus.push_back(std::move(top));
    }
    tree.available = !tree.menus.empty();
    return tree;
}

bool isInternalMenuApp(std::string_view appId) {
    const std::string id = lowerStr(appId);
    return id.find("files-neo") != std::string::npos || id.find("stillwater-settings") != std::string::npos ||
           id.find("myshell-settings") != std::string::npos || id == "dev.stillwater.settings" ||
           id == "dev.stillwater.files";
}

}  // namespace stillwater::svc
