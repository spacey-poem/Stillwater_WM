#include "plugins/package.hpp"

#include "plugins/image.hpp"
#include "util/appimage.hpp"

#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::plugins {

namespace fs = std::filesystem;

std::string iconFile(const std::string &packageDir, const std::string &icon) {
    std::string rel;
    if (icon.rfind("assets/", 0) == 0) rel = icon.substr(7);
    else if (icon.rfind("asset:", 0) == 0) rel = icon.substr(6);
    else return {};
    if (packageDir.empty() || rel.empty() || rel.size() >= 256 || rel.front() == '/' || rel.find("..") != std::string::npos ||
        rel.find('\0') != std::string::npos)
        return {};
    std::error_code ec;
    const auto root = std::filesystem::weakly_canonical(std::filesystem::path(packageDir) / "assets", ec);
    if (ec) return {};
    const auto file = std::filesystem::weakly_canonical(root / rel, ec);
    if (ec) return {};
    const std::string r = root.string() + "/", f = file.string();
    if (f.compare(0, r.size(), r) != 0 || !std::filesystem::is_regular_file(file, ec)) return {};
    const auto bytes = std::filesystem::file_size(file, ec);
    if (ec || bytes == 0 || bytes > (1u << 20)) return {};
    return f;
}

using JV = json::Value;

namespace {

constexpr const char *kPermNames[] = {"wm.read", "wm.manage", "wm.rules", "notify", "launch", "files", "net", "media", "mounts"};

bool lowerAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

const JV *member(const JV &o, std::string_view key, JV::Kind kind) {
    const JV *v = o.get(key);
    return v && v->kind == kind ? v : nullptr;
}

bool boolOf(const JV &o, std::string_view key, bool fallback) {
    const JV *v = member(o, key, JV::Bool);
    return v ? v->b : fallback;
}

// A [w, h] pair of positive numbers.
bool pairOf(const JV &o, std::string_view key, float &a, float &b) {
    const JV *v = member(o, key, JV::Array);
    if (!v || v->a.size() != 2 || v->a[0].kind != JV::Number || v->a[1].kind != JV::Number) return false;
    if (!(v->a[0].n > 0) || !(v->a[1].n > 0)) return false;
    a = float(v->a[0].n);
    b = float(v->a[1].n);
    return true;
}

// An asset path inside the package: "assets/..." with no "..", or a kit glyph name.
bool validIcon(const std::string &s) {
    if (s.empty()) return true;
    if (s.rfind("assets/", 0) == 0) return s.find("..") == std::string::npos && s.size() < 256;
    return validLocalId(s);
}

// A safe relative path inside the package (for language catalogs, fonts, dictionaries, keymaps).
bool validRelPath(const std::string &s) {
    if (s.empty() || s.size() >= 256 || s.front() == '/') return false;
    for (unsigned char c : s)
        if (c < 0x20 || c == '\\' || c == 0x7f) return false;
    size_t at = 0;
    while (at <= s.size()) {
        const size_t end = std::min(s.find('/', at), s.size());
        const std::string_view part(s.data() + at, end - at);
        if (part.empty() || part == "." || part == "..") return false;
        at = end + 1;
    }
    return true;
}

bool validLocaleTag(std::string_view s) {
    if (s.size() < 2 || s.size() > 32) return false;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

// A window's "frame": a shorthand ("none", "sheet", "titlebar", "sidebar", "sidebar-bottom"), or
// { "style": <shorthand>, "top": bool, "left": true | { "width", "folded", "fold", "opaque",
// "pages": [ { "id", "title", "icon" } ] }, "right": true | { "width", "opaque" }, "bottom": true |
// { "height" } } (an object has a glass top bar unless "top": false).
void parseFrame(const JV &f, AppWindowDecl &w, std::vector<std::string> &warnings) {
    FrameDecl d;
    const std::string where = "window '" + w.id + "' frame: ";
    auto shorthand = [&](const std::string &s) {
        if (s == "none") return true;
        if (s == "sheet") return d.sheet = d.top = true;
        if (s == "titlebar") return d.top = true;
        if (s == "sidebar") return d.top = d.left = true;
        if (s == "sidebar-bottom") return d.top = d.left = d.bottom = true;
        warnings.push_back(where + "style must be none, sheet, titlebar, sidebar or sidebar-bottom");
        return false;
    };
    if (f.kind == JV::String) {
        if (shorthand(f.s)) w.frame = std::move(d);
        return;
    }
    if (!f.isObject()) {
        warnings.push_back(where + "a style name or an object");
        return;
    }
    d.top = true;
    if (const JV *st = member(f, "style", JV::String); st && !shorthand(st->s)) return;
    d.top = boolOf(f, "top", d.top);
    auto pane = [&](const char *key, bool &on) -> const JV * {
        const JV *v = f.get(key);
        if (!v) return nullptr;
        if (v->kind == JV::Bool) on = v->b;
        else if (v->isObject()) on = true;
        else warnings.push_back(where + "\"" + key + "\" must be true, false or an object");
        return v->isObject() ? v : nullptr;
    };
    if (const JV *l = pane("left", d.left)) {
        d.leftFold = boolOf(*l, "fold", true);
        d.leftWidth = float(std::clamp(l->num("width", d.leftWidth), d.leftFold ? 160.0 : 48.0, 360.0));
        d.leftFolded = d.leftFold && boolOf(*l, "folded", false);
        d.leftOpaque = boolOf(*l, "opaque", false);
        if (const JV *ps = member(*l, "pages", JV::Array)) {
            std::set<std::string> seen;
            for (const JV &pe : ps->a) {
                if (!pe.isObject()) continue;
                FramePage pg{pe.str("id"), pe.str("title"), pe.str("icon", "circle")};
                if (!validLocalId(pg.id) || !seen.insert(pg.id).second) {
                    warnings.push_back(where + "page '" + pg.id + "': a missing, bad or repeated id");
                    continue;
                }
                if (pg.title.empty()) pg.title = pg.id;
                if (pg.title.size() > 64) pg.title.resize(64);
                if (!validLocalId(pg.icon)) pg.icon = "circle", warnings.push_back(where + "page '" + pg.id + "': the icon must be a glyph name");
                if (d.pages.size() >= 12) {
                    warnings.push_back(where + "at most 12 pages");
                    break;
                }
                d.pages.push_back(std::move(pg));
            }
        }
    }
    if (const JV *r = pane("right", d.right)) {
        d.rightWidth = float(std::clamp(r->num("width", d.rightWidth), 160.0, 400.0));
        d.rightOpaque = boolOf(*r, "opaque", false);
    }
    if (const JV *b = pane("bottom", d.bottom)) d.bottomHeight = float(std::clamp(b->num("height", d.bottomHeight), 48.0, 200.0));
    if (d.sheet) d.left = d.right = d.bottom = false, d.pages.clear();
    w.frame = std::move(d);
}

bool parseValue(const JV &j, Value::Kind kind, Value &out) {
    out = {};
    out.kind = kind;
    switch (kind) {
    case Value::Boolean:
        if (j.kind != JV::Bool) return false;
        out.b = j.b;
        return true;
    case Value::Integer:
        if (j.kind != JV::Number || j.n != std::floor(j.n) || std::fabs(j.n) > 9e15) return false;
        out.i = int64_t(j.n);
        return true;
    case Value::Number:
        if (j.kind != JV::Number || !std::isfinite(j.n)) return false;
        out.n = j.n;
        return true;
    case Value::Text:
    case Value::Choice:
        if (j.kind != JV::String) return false;
        out.s = j.s;
        return true;
    }
    return false;
}

JV toJson(const Value &v) {
    JV j;
    switch (v.kind) {
    case Value::Boolean: j.kind = JV::Bool, j.b = v.b; break;
    case Value::Integer: j.kind = JV::Number, j.n = double(v.i); break;
    case Value::Number: j.kind = JV::Number, j.n = v.n; break;
    case Value::Text:
    case Value::Choice: j.kind = JV::String, j.s = v.s; break;
    }
    return j;
}

void parseSettings(const JV &arr, Manifest &m) {
    std::set<std::string> seen;
    for (const JV &e : arr.a) {
        if (!e.isObject()) continue;
        SettingDecl d;
        d.key = e.str("key");
        d.title = e.str("title", d.key);
        d.unit = e.str("unit");
        const std::string type = e.str("type");
        if (type == "boolean") d.type = Value::Boolean;
        else if (type == "integer") d.type = Value::Integer;
        else if (type == "number") d.type = Value::Number;
        else if (type == "text") d.type = Value::Text;
        else if (type == "choice") d.type = Value::Choice;
        else {
            m.warnings.push_back("setting '" + d.key + "': unknown type '" + type + "'");
            continue;
        }
        if (!validLocalId(d.key) || !seen.insert(d.key).second) {
            m.warnings.push_back("setting '" + d.key + "': bad or repeated key");
            continue;
        }
        if (const JV *v = member(e, "min", JV::Number)) d.min = v->n;
        if (const JV *v = member(e, "max", JV::Number)) d.max = v->n;
        if (const JV *c = member(e, "choices", JV::Array)) {
            for (const JV &p : c->a) {
                if (p.isArray() && p.a.size() == 2 && p.a[0].kind == JV::String && p.a[1].kind == JV::String)
                    d.choices.emplace_back(p.a[0].s, p.a[1].s);
                else if (p.kind == JV::String)
                    d.choices.emplace_back(p.s, p.s);
            }
        }
        if (d.type == Value::Choice && d.choices.empty()) {
            m.warnings.push_back("setting '" + d.key + "': a choice with no choices");
            continue;
        }
        const JV *def = e.get("default");
        if (!def || !parseValue(*def, d.type, d.def)) {
            // A missing default is the type's zero (the first choice).
            d.def = {};
            d.def.kind = d.type;
            if (d.type == Value::Choice) d.def.s = d.choices.front().first;
            if (def) m.warnings.push_back("setting '" + d.key + "': default of the wrong type");
        }
        m.settings.push_back(std::move(d));
    }
}

void parseContributes(const JV &c, Manifest &m) {
    auto ids = [&](const char *what, const std::string &id, std::set<std::string> &seen) {
        if (validLocalId(id) && seen.insert(id).second) return true;
        m.warnings.push_back(std::string(what) + " '" + id + "': bad or repeated id");
        return false;
    };
    std::set<std::string> seenBar, seenDesk, seenStyle, seenCmd, seenPage, seenApp;
    if (const JV *a = member(c, "barWidgets", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            BarWidgetDecl d;
            d.id = e.str("id");
            if (!ids("bar widget", d.id, seenBar)) continue;
            d.title = e.str("title", d.id);
            d.icon = e.str("icon", "widgets");
            if (!validIcon(d.icon)) d.icon = "widgets", m.warnings.push_back("bar widget '" + d.id + "': bad icon");
            if (const JV *p = e.get("popout"); p && p->isObject()) {
                d.popoutW = std::clamp(float(p->num("width", 360)), 160.f, 960.f);
                d.popoutH = std::clamp(float(p->num("height", 440)), 80.f, 960.f);
                d.autoClose = boolOf(*p, "autoClose", false);
            } else if (p && p->kind == JV::Bool && !p->b) {
                d.hasPopout = false;
            }
            d.opens = e.str("opens");
            if (!d.opens.empty()) d.hasPopout = false;
            d.shareWithBars = boolOf(e, "shareWithBars", false);
            d.slot = e.str("slot", "status");
            if (d.slot != "status" && d.slot != "shortcut") d.slot = "status", m.warnings.push_back("bar widget '" + d.id + "': slot is status or shortcut");
            if (d.slot == "shortcut" && d.opens.empty()) d.slot = "status", m.warnings.push_back("bar widget '" + d.id + "': only an opener can be a shortcut");
            m.barWidgets.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "desktopWidgets", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            DesktopWidgetDecl d;
            d.id = e.str("id");
            if (!ids("desktop widget", d.id, seenDesk)) continue;
            d.title = e.str("title", d.id);
            d.icon = e.str("icon", "widgets");
            if (!validIcon(d.icon)) d.icon = "widgets";
            float w = 0, h = 0;
            if (pairOf(e, "cells", w, h)) d.cellsW = std::clamp(int(w), 1, 12), d.cellsH = std::clamp(int(h), 1, 12);
            if (pairOf(e, "minCells", w, h)) d.minW = std::clamp(int(w), 1, 12), d.minH = std::clamp(int(h), 1, 12);
            d.minW = std::min(d.minW, d.cellsW);
            d.minH = std::min(d.minH, d.cellsH);
            m.desktopWidgets.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "barStyles", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            BarStyleDecl d;
            d.id = e.str("id");
            if (!ids("bar style", d.id, seenStyle)) continue;
            d.title = e.str("title", d.id);
            d.description = e.str("description");
            d.edge = e.str("edge", "top");
            if (d.edge != "top" && d.edge != "bottom" && d.edge != "left" && d.edge != "right") d.edge = "top";
            d.frame = e.str("frame", "island");
            if (d.frame != "island" && d.frame != "fused") d.frame = "island";
            d.horizontalWorkspaces = boolOf(e, "horizontalWorkspaces", d.edge == "top" || d.edge == "bottom");
            d.mirrorable = (d.edge == "left" || d.edge == "right") && boolOf(e, "mirrorable", false);
            d.thickness = std::clamp(float(e.num("thickness", 32)), 16.f, 160.f);
            if (const JV *h = e.get("sealed"); h && (h->isObject() || h->kind == JV::Bool)) {
                d.sealed = h->kind != JV::Bool || h->b;
                if (h->isObject()) {
                    auto hint = [&](const char *k, float lo, float hi) { return h->get(k) ? std::clamp(float(h->num(k, lo)), lo, hi) : -1.f; };
                    d.hints.iconSize = hint("iconSize", 16, 48);
                    d.hints.spacing = hint("spacing", 0, 16);
                    d.hints.radius = hint("radius", 0, 32);
                    d.hints.padding = hint("padding", 0, 32);
                    d.hints.indicator = h->str("indicator", "dot");
                    if (d.hints.indicator != "dot" && d.hints.indicator != "line" && d.hints.indicator != "none") d.hints.indicator = "dot";
                    d.hints.layout = boolOf(*h, "layout", false);
                    if (const JV *fr = h->get("frames"); fr && fr->isArray())
                        for (const JV &f : fr->a) {
                            const std::string k = f.kind == JV::String ? f.s : std::string();
                            if (k == "launcher") d.hints.frameLauncher = true;
                            else if (k == "popout") d.hints.framePopout = true;
                            else if (k == "card") d.hints.frameCard = true;
                            else m.warnings.push_back("bar style '" + d.id + "': frames are launcher, popout, card");
                        }
                    if (const JV *pack = h->get("statusIcons"); pack && pack->isObject()) {
                        auto glyphName = [](const std::string &n) {
                            if (n.empty() || n.size() > 64) return false;
                            for (char ch : n)
                                if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_')) return false;
                            return true;
                        };
                        for (const auto &[name, v] : pack->o) {
                            if (d.hints.statusIcons.size() >= 256 || !glyphName(name)) continue;
                            BarStyleDecl::SealedHints::Pair two;
                            if (v.kind == JV::String) two.light = two.dark = v.s;
                            else if (v.isObject()) two.light = v.str("light"), two.dark = v.str("dark", two.light);
                            if (two.light.empty()) two.light = two.dark;
                            if (!two.light.empty()) d.hints.statusIcons[name] = std::move(two);
                        }
                    }
                }
            }
            m.barStyles.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "commands", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            CommandDecl d;
            d.id = e.str("id");
            if (!ids("command", d.id, seenCmd)) continue;
            d.title = e.str("title", d.id);
            d.keys = e.str("keys");
            m.commands.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "windowRules", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            RuleDecl r;
            if (const JV *mt = e.get("match"); mt && mt->isObject()) {
                if (const JV *v = member(*mt, "appId", JV::String)) r.appId = v->s;
                if (const JV *v = member(*mt, "title", JV::String)) r.title = v->s;
            }
            if (!r.appId && !r.title) {
                m.warnings.push_back("window rule: a match needs appId or title");
                continue;
            }
            if (const JV *v = member(e, "workspace", JV::Number); v && v->n >= 0 && v->n < 64) r.workspace = uint32_t(v->n);
            if (const JV *v = member(e, "output", JV::String)) r.output = v->s;
            if (const JV *v = member(e, "floating", JV::Bool)) r.floating = v->b;
            if (const JV *v = member(e, "maximized", JV::Bool)) r.maximized = v->b;
            float w = 0, h = 0;
            if (pairOf(e, "size", w, h)) r.size = {std::min(w, 8192.f), std::min(h, 8192.f)};
            m.windowRules.push_back(std::move(r));
        }
    }
    if (const JV *a = member(c, "apps", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            AppDecl d;
            d.id = e.str("id");
            if (!ids("app", d.id, seenApp)) continue;
            d.title = e.str("title", d.id);
            d.icon = e.str("icon", "apps");
            if (!validIcon(d.icon)) d.icon = "apps", m.warnings.push_back("app '" + d.id + "': bad icon");
            std::set<std::string> seenWin;
            if (const JV *ws = member(e, "windows", JV::Array)) {
                for (const JV &we : ws->a) {
                    if (!we.isObject()) continue;
                    AppWindowDecl w;
                    w.id = we.str("id");
                    if (!ids("window", w.id, seenWin)) continue;
                    w.title = we.str("title", d.title);
                    w.kind = we.str("kind", "popout");
                    if (w.kind != "popout" && w.kind != "window") {
                        m.warnings.push_back("window '" + w.id + "': kind must be popout or window");
                        w.kind = "popout";
                    }
                    float ww, hh;
                    if (pairOf(we, "size", ww, hh)) w.width = std::clamp(ww, 160.f, 4096.f), w.height = std::clamp(hh, 120.f, 4096.f);
                    if (pairOf(we, "minSize", ww, hh)) w.minWidth = std::clamp(ww, 120.f, w.width), w.minHeight = std::clamp(hh, 80.f, w.height);
                    w.minWidth = std::min(w.minWidth, w.width);
                    w.minHeight = std::min(w.minHeight, w.height);
                    w.resizable = boolOf(we, "resizable", true);
                    w.layer = we.str("layer", "normal");
                    if (w.layer != "normal" && w.layer != "pip") {
                        m.warnings.push_back("window '" + w.id + "': layer must be normal or pip");
                        w.layer = "normal";
                    }
                    w.place = we.str("place", "opener");
                    if (w.place != "opener" && w.place != "last") {
                        m.warnings.push_back("window '" + w.id + "': place must be opener or last");
                        w.place = "opener";
                    }
                    if (const JV *f = we.get("frame")) parseFrame(*f, w, m.warnings);
                    if (!d.windows.empty() && (w.layer != "normal" || w.place != "opener"))
                        m.warnings.push_back("window '" + w.id + "': layer and place apply to an app's first window only");
                    d.windows.push_back(std::move(w));
                }
            }
            if (d.windows.empty()) {
                m.warnings.push_back("app '" + d.id + "': no windows");
                continue;
            }
            m.apps.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "fileActions", JV::Array)) {
        std::set<std::string> seenAct;
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            FileActionDecl d;
            d.id = e.str("id");
            if (!ids("file action", d.id, seenAct)) continue;
            d.title = e.str("title", d.id).substr(0, 60);
            d.titleMany = e.str("titleMany").substr(0, 60);
            d.icon = e.str("icon", "open_in_new");
            if (!validIcon(d.icon)) d.icon = "open_in_new", m.warnings.push_back("file action '" + d.id + "': bad icon");
            d.app = e.str("app");
            if (const JV *t = member(e, "types", JV::Array))
                for (const JV &te : t->a) {
                    const bool ok = te.kind == JV::String && !te.s.empty() && te.s.size() <= 100 &&
                                    (te.s[0] == '.' || te.s.find('/') != std::string::npos) && te.s != "*/*" && te.s != "*";
                    if (ok) d.types.push_back(te.s);
                    else m.warnings.push_back("file action '" + d.id + "': bad type (\"image/*\", \"image/png\" or \".png\"; not everything)");
                }
            if (d.types.empty()) {
                m.warnings.push_back("file action '" + d.id + "': no types");
                continue;
            }
            d.multiple = boolOf(e, "multiple", true);
            d.max = uint32_t(std::clamp(e.num("max", 64), 1.0, 256.0));
            if (!d.multiple) d.max = 1;
            m.fileActions.push_back(std::move(d));
        }
    }
    if (const JV *p = c.get("palette"); p && p->isObject()) {
        PaletteDecl d;
        d.group = p->str("group");
        d.abbr = p->str("abbr");
        bool abbrOk = d.abbr.size() <= 8 && d.abbr.size() != 1;
        for (char ch : d.abbr) abbrOk &= (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
        if (!abbrOk) m.warnings.push_back("palette: abbr must be 2 to 8 of [a-z0-9]"), d.abbr.clear();
        if (d.group.size() > 40) d.group.resize(40);
        m.palette = std::move(d);
    }
    if (const JV *a = member(c, "settingsPages", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            PageDecl d;
            d.id = e.str("id");
            if (!ids("settings page", d.id, seenPage)) continue;
            d.group = e.str("group", "plugins");
            d.title = e.str("title", m.name);
            d.icon = e.str("icon", "extension");
            if (!validIcon(d.icon)) d.icon = "extension";
            d.from = e.str("from", "schema");
            if (d.from != "schema" && d.from != "settings.wasm") {
                m.warnings.push_back("settings page '" + d.id + "': from must be schema or settings.wasm");
                continue;
            }
            m.settingsPages.push_back(std::move(d));
        }
    }
    if (const JV *a = member(c, "languages", JV::Array)) {
        std::set<std::string> seenLocale, seenInput;
        auto parseInput = [&](const JV &ie, const std::string &locale, std::vector<LanguageInputDecl> &out) {
            if (!ie.isObject()) return;
            LanguageInputDecl in;
            in.id = ie.str("id");
            if (!validLocalId(in.id) || !seenInput.insert(in.id).second) {
                m.warnings.push_back("language '" + locale + "' input '" + in.id + "': bad or repeated id");
                return;
            }
            in.title = ie.str("title", in.id).substr(0, 80);
            in.badge = ie.str("badge").substr(0, 12);
            if (const JV *xk = ie.get("xkb"); xk && xk->isObject()) {
                in.xkb.layout = xk->str("layout").substr(0, 64);
                in.xkb.variant = xk->str("variant").substr(0, 64);
                in.xkb.options = xk->str("options").substr(0, 128);
                if (const std::string km = xk->str("keymap"); !km.empty()) {
                    if (validRelPath(km)) in.xkb.keymap = km;
                    else m.warnings.push_back("input '" + in.id + "': bad xkb.keymap path '" + km + "'");
                }
            }
            if (const JV *im = ie.get("ime"); im && im->isObject()) {
                in.imeKind = im->str("kind", "none");
                if (in.imeKind != "none" && in.imeKind != "wasm" && in.imeKind != "fcitx5" && in.imeKind != "ibus") {
                    m.warnings.push_back("input '" + in.id + "': unknown ime.kind '" + in.imeKind + "'");
                    in.imeKind = "none";
                }
                if (in.imeKind == "wasm") in.imePart = im->str("part");
            }
            if (const JV *ac = ie.get("autocorrect"); ac && ac->isObject()) {
                auto takeRel = [&](const char *field, std::string &dst) {
                    const std::string v = ac->str(field);
                    if (v.empty()) return;
                    if (validRelPath(v)) dst = v;
                    else m.warnings.push_back("input '" + in.id + "': bad autocorrect." + std::string(field) + " path");
                };
                takeRel("freq", in.autocorrect.freq);
                takeRel("aff", in.autocorrect.aff);
                takeRel("dic", in.autocorrect.dic);
                takeRel("fixes", in.autocorrect.fixes);
                takeRel("keyboard", in.autocorrect.keyboard);
                in.autocorrect.wordChars = ac->str("wordChars").substr(0, 256);
                if (const JV *hs = member(*ac, "hunspell", JV::Array); hs && hs->a.size() == 2) {
                    if (hs->a[0].kind == JV::String && validRelPath(hs->a[0].s)) in.autocorrect.aff = hs->a[0].s;
                    if (hs->a[1].kind == JV::String && validRelPath(hs->a[1].s)) in.autocorrect.dic = hs->a[1].s;
                }
                if (const JV *ed = member(*ac, "extraDicts", JV::Array)) {
                    for (const JV &item : ed->a) {
                        if (item.kind != JV::String) continue;
                        if (validRelPath(item.s)) in.autocorrect.extraDicts.push_back(item.s);
                        else m.warnings.push_back("input '" + in.id + "': bad extraDicts path");
                    }
                }
            }
            out.push_back(std::move(in));
        };
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            LanguageDecl ld;
            ld.locale = e.str("locale");
            if (!validLocaleTag(ld.locale) || !seenLocale.insert(ld.locale).second) {
                m.warnings.push_back("language '" + ld.locale + "': bad or repeated locale tag");
                continue;
            }
            ld.nativeName = e.str("nativeName", ld.locale).substr(0, 80);
            ld.direction = e.str("direction", "ltr");
            if (ld.direction != "ltr" && ld.direction != "rtl") {
                m.warnings.push_back("language '" + ld.locale + "': direction must be ltr or rtl");
                ld.direction = "ltr";
            }
            if (const JV *ui = e.get("ui"); ui && ui->isObject()) {
                LanguageUiDecl u;
                if (const std::string cat = ui->str("catalog"); !cat.empty()) {
                    if (validRelPath(cat)) u.catalog = cat;
                    else m.warnings.push_back("language '" + ld.locale + "': bad ui.catalog path");
                }
                if (const JV *fs = member(*ui, "fonts", JV::Array)) {
                    for (const JV &fe : fs->a) {
                        if (fe.kind != JV::String) continue;
                        if (validRelPath(fe.s)) u.fonts.push_back(fe.s);
                        else m.warnings.push_back("language '" + ld.locale + "': bad ui.fonts path");
                    }
                }
                if (u.any()) ld.ui = std::move(u);
            }
            if (const JV *single = e.get("input"); single && single->isObject()) parseInput(*single, ld.locale, ld.inputs);
            if (const JV *many = member(e, "inputs", JV::Array))
                for (const JV &ie : many->a) parseInput(ie, ld.locale, ld.inputs);
            if ((!ld.ui || !ld.ui->any()) && ld.inputs.empty()) {
                m.warnings.push_back("language '" + ld.locale + "': contributes neither ui nor input");
                continue;
            }
            m.languages.push_back(std::move(ld));
        }
    }
}

// The package's own file name: one path component, ends in .wasm.
bool validPart(const std::string &s) {
    return !s.empty() && s.size() < 128 && s.find('/') == std::string::npos && s != "." && s != ".." && s.size() > 5 &&
           s.compare(s.size() - 5, 5, ".wasm") == 0;
}

}  // namespace

uint32_t permFromName(std::string_view name) {
    for (uint32_t i = 0; i < std::size(kPermNames); ++i)
        if (name == kPermNames[i]) return 1u << i;
    return 0;
}

std::vector<std::string> permNames(uint32_t perms) {
    std::vector<std::string> out;
    for (uint32_t i = 0; i < std::size(kPermNames); ++i)
        if (perms & (1u << i)) out.emplace_back(kPermNames[i]);
    return out;
}

// ---- net (docs/plugins.md "Access") ----

namespace {

bool hostChar(char c) { return lowerAlnum(c) || c == '-' || c == '.'; }

bool endsWith(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

}  // namespace

AddressKind addressKind(std::string_view ip) {
    const std::string s(ip);
    unsigned char a[16];
    if (inet_pton(AF_INET, s.c_str(), a) == 1) {
        if (a[0] == 127 || a[0] == 0 || (a[0] == 169 && a[1] == 254)) return AddressKind::Machine;
        if (a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 100 && (a[1] & 0xc0) == 64))
            return AddressKind::Network;
        return AddressKind::Public;
    }
    if (inet_pton(AF_INET6, s.c_str(), a) == 1) {
        static const unsigned char loop[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        static const unsigned char none[16] = {};
        if (std::equal(a, a + 16, loop) || std::equal(a, a + 16, none)) return AddressKind::Machine;
        if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) return AddressKind::Machine;  // fe80::/10 link local
        if ((a[0] & 0xfe) == 0xfc) return AddressKind::Network;                   // fc00::/7 unique local
        static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (std::equal(a, a + 12, mapped)) {  // ::ffff:a.b.c.d: the IPv4 address's kind
            char v4[INET_ADDRSTRLEN];
            if (inet_ntop(AF_INET, a + 12, v4, sizeof v4)) return addressKind(v4);
        }
    }
    return AddressKind::Public;
}

bool addressIsLocal(std::string_view ip) { return addressKind(ip) != AddressKind::Public; }

bool netAddressAllowed(const NetRule &r, AddressKind k, std::string &why) {
    switch (k) {
    case AddressKind::Public:
        if (!r.https && !r.local) return why = "plain http:// to an internet address", false;
        return true;
    case AddressKind::Network:
        if (r.local || r.lan) return true;
        return why = "a local-network address: the plugin must list it as \"lan:" + r.text + "\" to reach it there", false;
    case AddressKind::Machine:
        if (r.local) return true;
        return why = "this computer or a link-local address: refused", false;
    }
    return false;
}

std::string netRuleLabel(const NetRule &r) {
    if (!r.lan) return r.text;
    return r.text.substr(4) + " (may be on your network)";
}

bool hostIsLocal(std::string_view host) {
    if (host == "localhost" || endsWith(host, ".localhost")) return true;
    for (std::string_view tail : {".local", ".lan", ".home.arpa", ".internal"})
        if (endsWith(host, tail)) return true;
    return addressIsLocal(host);
}

bool parseNetRule(std::string_view text, NetRule &out, std::string &why) {
    out = {};
    out.text = std::string(text);
    std::string_view t = text;
    if (t.size() > 260) return why = "too long", false;
    if (t.substr(0, 4) == "lan:") t.remove_prefix(4), out.lan = true;
    if (t.substr(0, 8) == "https://") t.remove_prefix(8);
    else if (t.substr(0, 7) == "http://") t.remove_prefix(7), out.https = false;
    else if (t.find("://") != std::string_view::npos) return why = "only https:// or http://", false;
    if (t.substr(0, 2) == "*.") t.remove_prefix(2), out.wildcard = true;
    std::string_view host = t, port;
    if (!t.empty() && t[0] == '[') {  // [IPv6]:port
        const size_t close = t.find(']');
        if (close == std::string_view::npos) return why = "an unclosed [", false;
        host = t.substr(1, close - 1);
        std::string_view rest = t.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return why = "a host, then :port", false;
            port = rest.substr(1);
        }
        unsigned char a[16];
        if (inet_pton(AF_INET6, std::string(host).c_str(), a) != 1) return why = "not an IPv6 address", false;
        if (out.wildcard) return why = "*. before an address", false;
    } else {
        if (const size_t colon = t.find(':'); colon != std::string_view::npos) host = t.substr(0, colon), port = t.substr(colon + 1);
        if (host.empty() || host.size() > 253) return why = "no host", false;
        for (char c : host)
            if (!hostChar(c)) return why = "a host is lower-case letters, digits, '-' and '.'", false;
        if (host.front() == '.' || host.back() == '.' || host.find("..") != std::string_view::npos) return why = "not a host name", false;
        if (out.wildcard && host.find('.') == std::string_view::npos) return why = "*. needs a domain with a dot (*.example.com)", false;
    }
    if (!port.empty()) {
        if (port.size() > 5 || !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }))
            return why = "not a port", false;
        const int p = std::stoi(std::string(port));
        if (p <= 0 || p > 65535) return why = "not a port", false;
        out.port = uint16_t(p);
    }
    out.host = std::string(host);
    out.local = !out.wildcard && hostIsLocal(out.host);
    if (out.wildcard)
        for (std::string_view tail : {"local", "lan", "home.arpa", "internal", "localhost"})
            if (out.host == tail || endsWith(out.host, "." + std::string(tail))) out.local = true;
    if (!out.https && !out.local && !out.lan)
        return why = "plain http:// only for local hosts (localhost, *.local, *.lan, a private address, or lan:)", false;
    if (out.lan && out.local) out.lan = false;  // already local by its name: lan: adds nothing
    return true;
}

const NetRule *netAllowed(const std::vector<NetRule> &rules, std::string_view scheme, std::string_view host, uint16_t port) {
    const bool https = scheme == "https";
    if (!https && scheme != "http") return nullptr;
    const NetRule *found = nullptr;
    for (const NetRule &r : rules) {
        if (r.https != https) continue;
        if ((r.port ? r.port : (https ? 443 : 80)) != port) continue;
        if (!(r.wildcard ? (host.size() > r.host.size() + 1 && endsWith(host, "." + r.host)) : host == r.host)) continue;
        if (r.lan) return &r;
        if (!found) found = &r;
    }
    return found;
}

bool validLocalId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char c) { return lowerAlnum(c) || c == '-' || c == '_'; });
}

bool validPackageId(std::string_view id) {
    if (id.size() < 3 || id.size() > 128) return false;
    int labels = 0;
    size_t start = 0;
    while (start <= id.size()) {
        size_t dot = id.find('.', start);
        if (dot == std::string_view::npos) dot = id.size();
        const std::string_view label = id.substr(start, dot - start);
        if (label.empty() || label.front() == '-' || label.back() == '-') return false;
        if (!std::all_of(label.begin(), label.end(), [](char c) { return lowerAlnum(c) || c == '-'; })) return false;
        ++labels;
        start = dot + 1;
    }
    return labels >= 2;
}

const SettingDecl *Manifest::setting(std::string_view key) const {
    for (const auto &s : settings)
        if (s.key == key) return &s;
    return nullptr;
}
const BarWidgetDecl *Manifest::barWidget(std::string_view wid) const {
    for (const auto &w : barWidgets)
        if (w.id == wid) return &w;
    return nullptr;
}
const DesktopWidgetDecl *Manifest::desktopWidget(std::string_view wid) const {
    for (const auto &w : desktopWidgets)
        if (w.id == wid) return &w;
    return nullptr;
}
const FolderDecl *Manifest::folder(std::string_view id) const {
    for (const auto &f : folders)
        if (f.id == id) return &f;
    return nullptr;
}

const FileActionDecl *Manifest::fileAction(std::string_view id) const {
    for (const auto &f : fileActions)
        if (f.id == id) return &f;
    return nullptr;
}

const LanguageDecl *Manifest::language(std::string_view locale) const {
    for (const auto &l : languages)
        if (l.locale == locale) return &l;
    return nullptr;
}

std::pair<const LanguageDecl *, const LanguageInputDecl *> Manifest::inputSource(std::string_view inputId) const {
    for (const auto &l : languages)
        for (const auto &in : l.inputs)
            if (in.id == inputId) return {&l, &in};
    return {nullptr, nullptr};
}

bool fileTypeMatches(std::string_view name, const std::vector<std::string> &types) {
    if (types.empty()) return true;
    const auto dot = name.rfind('.');
    std::string ext(dot == std::string_view::npos ? std::string_view() : name.substr(dot + 1));
    for (char &ch : ext) ch = char(std::tolower((unsigned char)ch));
    static const std::map<std::string, std::string> kMime = {
        {"png", "image/png"},   {"jpg", "image/jpeg"},  {"jpeg", "image/jpeg"}, {"webp", "image/webp"}, {"gif", "image/gif"},
        {"bmp", "image/bmp"},   {"tif", "image/tiff"},  {"tiff", "image/tiff"}, {"svg", "image/svg+xml"}, {"avif", "image/avif"},
        {"heic", "image/heic"}, {"ico", "image/x-icon"}, {"qoi", "image/qoi"},
        {"mp3", "audio/mpeg"},  {"flac", "audio/flac"}, {"ogg", "audio/ogg"},  {"opus", "audio/opus"}, {"wav", "audio/wav"},
        {"m4a", "audio/mp4"},   {"mp4", "video/mp4"},   {"mkv", "video/x-matroska"}, {"webm", "video/webm"},
        {"txt", "text/plain"},  {"md", "text/markdown"}, {"json", "application/json"}, {"pdf", "application/pdf"},
    };
    const auto it = kMime.find(ext);
    const std::string mime = it == kMime.end() ? "" : it->second;
    for (std::string t : types) {
        for (char &ch : t) ch = char(std::tolower((unsigned char)ch));
        if (t.empty()) continue;
        if (t[0] == '.') {
            if (!ext.empty() && t.substr(1) == ext) return true;
        } else if (t == "*/*" || t == "*") {
            return true;
        } else if (t.size() > 2 && t.compare(t.size() - 2, 2, "/*") == 0) {
            if (!mime.empty() && mime.compare(0, t.size() - 1, t, 0, t.size() - 1) == 0) return true;
        } else if (t == mime) {
            return true;
        }
    }
    return false;
}

const AppDecl *Manifest::app(std::string_view aid) const {
    for (const auto &a : apps)
        if (a.id == aid) return &a;
    return nullptr;
}
const AppWindowDecl *AppDecl::window(std::string_view wid) const {
    for (const auto &w : windows)
        if (w.id == wid) return &w;
    return nullptr;
}

const CommandDecl *Manifest::command(std::string_view cid) const {
    for (const auto &c : commands)
        if (c.id == cid) return &c;
    return nullptr;
}

bool parseManifest(std::string_view text, Manifest &m, std::string &err) {
    m = {};
    const JV root = json::parse(text);
    if (!root.isObject()) return err = "manifest.json is not a JSON object", false;
    m.id = root.str("id");
    if (!validPackageId(m.id)) return err = "bad id '" + m.id + "' (reverse-DNS, lower case)", false;
    m.name = root.str("name", m.id);
    m.version = root.str("version", "0.0.0");
    m.sdk = root.str("sdk");
    m.author = root.str("author");
    m.description = root.str("description");
    if (!m.sdk.empty() && m.sdk != "^1.0" && m.sdk != "1" && m.sdk.rfind("^1.", 0) != 0 && m.sdk.rfind("1.", 0) != 0)
        return err = "needs SDK " + m.sdk + "; this host has 1.0", false;
    if (const JV *p = root.get("parts"); p && p->isObject()) {
        m.shellPart = p->str("shell");
        m.settingsPart = p->str("settings");
        m.appPart = p->str("app");
        m.imePart = p->str("ime");
        m.filesPart = p->str("files");
        if (!m.appPart.empty() && !validPart(m.appPart)) return err = "parts.app must be a .wasm file in the package", false;
        if (!m.shellPart.empty() && !validPart(m.shellPart)) return err = "parts.shell must be a .wasm file in the package", false;
        if (!m.settingsPart.empty() && !validPart(m.settingsPart)) return err = "parts.settings must be a .wasm file in the package", false;
        if (!m.imePart.empty() && !validPart(m.imePart)) return err = "parts.ime must be a .wasm file in the package", false;
        if (!m.filesPart.empty() && !validPart(m.filesPart)) return err = "parts.files must be a .wasm file in the package", false;
    }
    if (const JV *a = member(root, "permissions", JV::Array)) {
        for (const JV &e : a->a) {
            const uint32_t bit = e.kind == JV::String ? permFromName(e.s) : 0;
            if (bit) m.permissions |= bit;
            else m.warnings.push_back("unknown permission " + (e.kind == JV::String ? "'" + e.s + "'" : std::string("(not a string)")));
        }
    }
    if (const JV *a = member(root, "folders", JV::Array)) {
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            FolderDecl d;
            d.id = e.str("id");
            if (!validLocalId(d.id) || m.folder(d.id)) {
                m.warnings.push_back("folder: bad or repeated id '" + d.id + "'");
                continue;
            }
            if (d.id == "app") {  // the app's own storage (docs/storage.md): the host's, never granted
                m.warnings.push_back("folder: 'app' is reserved (the app's own storage needs no declaration)");
                continue;
            }
            d.title = e.str("title", d.id);
            if (d.title.size() > 80) d.title.resize(80);
            const std::string access = e.str("access", "read");
            if (access != "read" && access != "read-write") m.warnings.push_back("folder '" + d.id + "': access is \"read\" or \"read-write\"");
            d.write = access == "read-write";
            d.suggest = e.str("suggest");
            static const char *kXdg[] = {"DESKTOP", "DOCUMENTS", "DOWNLOAD", "MUSIC", "PICTURES", "PUBLICSHARE", "TEMPLATES", "VIDEOS"};
            if (!d.suggest.empty() && std::find_if(std::begin(kXdg), std::end(kXdg), [&](const char *k) { return d.suggest == k; }) == std::end(kXdg)) {
                m.warnings.push_back("folder '" + d.id + "': suggest is an XDG user directory (MUSIC, PICTURES, ...)");
                d.suggest.clear();
            }
            m.folders.push_back(std::move(d));
        }
        if (!m.folders.empty() && !(m.permissions & PermFiles)) m.warnings.push_back("folders without the files permission: never granted");
    }
    if (const JV *a = member(root, "net", JV::Array)) {
        for (const JV &e : a->a) {
            NetRule r;
            std::string why;
            if (e.kind != JV::String) {
                m.warnings.push_back("net: an entry is not a string");
            } else if (!parseNetRule(e.s, r, why)) {
                m.warnings.push_back("net: '" + e.s + "': " + why);
            } else if (m.net.size() >= 32) {
                m.warnings.push_back("net: more than 32 hosts; '" + e.s + "' ignored");
            } else if (std::none_of(m.net.begin(), m.net.end(), [&](const NetRule &o) { return o.text == r.text; })) {
                m.net.push_back(std::move(r));
            }
        }
        if (!m.net.empty() && !(m.permissions & PermNet)) m.warnings.push_back("net hosts without the net permission: never reached");
    }
    if (const JV *a = member(root, "events", JV::Array)) {
        for (const JV &e : a->a) {
            if (e.kind != JV::String) continue;
            if (e.s == "windows") m.events |= EventWindows;
            else if (e.s == "focus") m.events |= EventFocus;
            else if (e.s == "workspace") m.events |= EventWorkspace;
            else m.warnings.push_back("unknown event '" + e.s + "'");
        }
    }
    if (const JV *c = root.get("contributes"); c && c->isObject()) parseContributes(*c, m);
    if (const JV *s = member(root, "settings", JV::Array)) parseSettings(*s, m);
    m.enabledByDefault = boolOf(root, "enabledByDefault", false);
    if (m.palette && m.palette->group.empty()) m.palette->group = m.name.empty() ? m.id : m.name;
    if (const JV *l = root.get("limits"); l && l->isObject()) {
        m.memoryMiB = uint32_t(std::clamp(l->num("memoryMiB", 0), 0.0, 4096.0));
        m.callMs = uint32_t(std::clamp(l->num("callMs", 0), 0.0, 10000.0));
    }
    // What only shell.wasm can do needs it; a schema-only plugin (settings, rules) needs no code.
    // A bar button that opens an app is drawn from the manifest: it needs no shell.wasm.
    bool codeWidgets = false;
    for (auto it = m.barWidgets.begin(); it != m.barWidgets.end();) {
        if (!it->opens.empty() && !m.app(it->opens)) {
            m.warnings.push_back("bar widget '" + it->id + "': opens '" + it->opens + "', which isn't an app here");
            it = m.barWidgets.erase(it);
            continue;
        }
        codeWidgets |= it->opens.empty();
        ++it;
    }
    if (!m.apps.empty() && m.appPart.empty()) return err = "contributes apps but has no parts.app", false;
    for (auto it = m.fileActions.begin(); it != m.fileActions.end();) {
        if (!m.app(it->app)) {
            m.warnings.push_back("file action '" + it->id + "': app '" + it->app + "' isn't an app here");
            it = m.fileActions.erase(it);
        } else {
            ++it;
        }
    }
    const bool needsShell = codeWidgets || !m.desktopWidgets.empty() || !m.barStyles.empty() || !m.commands.empty() || m.palette;
    if (needsShell && m.shellPart.empty()) return err = "contributes widgets, styles, commands or a palette group but has no parts.shell", false;
    for (const auto &p : m.settingsPages)
        if (p.from == "settings.wasm" && m.settingsPart.empty()) return err = "settings page '" + p.id + "' needs parts.settings", false;
    for (const auto &l : m.languages)
        for (const auto &in : l.inputs)
            if (in.imeKind == "wasm") {
                const std::string &part = in.imePart.empty() ? m.imePart : in.imePart;
                if (part.empty()) return err = "input '" + in.id + "' uses a wasm IME but has no parts.ime", false;
                if (!validPart(part)) return err = "input '" + in.id + "' ime.part must be a .wasm file in the package", false;
            }
    return true;
}

namespace {
std::string join(const std::string &a, const char *b) { return a.empty() ? std::string() : a + b; }
}  // namespace

namespace {
#ifdef MYSHELL_DEV_OVERRIDES
void splitInto(std::vector<std::string> &out, const char *env) {
    if (const char *extra = std::getenv(env)) {
        std::string list = extra;
        for (size_t at = 0; at <= list.size();) {
            const size_t end = std::min(list.find(':', at), list.size());
            if (end > at) out.push_back(list.substr(at, end - at));
            at = end + 1;
        }
    }
}
#endif
}  // namespace

namespace {
// Every root with its kind (0 the person's, 1 system, 2 preinstalled), in discover()'s order: the
// person's, then the developer's (environment) ones, then the installed system and preinstalled ones.
struct Root {
    std::string path;
    int kind;
};
std::vector<Root> allRoots() {
    std::vector<Root> roots;
    if (const std::string d = join(account::dataHome(), "/stillwater/plugins"); !d.empty()) roots.push_back({d, 0});
#ifdef MYSHELL_DEV_OVERRIDES
    // Extra roots first (the headless probes): colon-separated. Developer builds only: such a
    // package may be enabled, its permissions granted, without asking (adoptDefaults).
    std::vector<std::string> extra;
    splitInto(extra, "STILLWATER_SYSTEM_PLUGINS");
    for (auto &r : extra) roots.push_back({std::move(r), 1});
    extra.clear();
    splitInto(extra, "STILLWATER_PREINSTALLED_PLUGINS");
    for (auto &r : extra) roots.push_back({std::move(r), 2});
#endif
    roots.push_back({"/usr/local/share/stillwater/plugins", 1});
    roots.push_back({"/usr/share/stillwater/plugins", 1});
    roots.push_back({"/usr/local/share/stillwater/preinstalled", 2});
    roots.push_back({"/usr/share/stillwater/preinstalled", 2});
    return roots;
}
std::vector<std::string> rootsOf(int kind) {
    std::vector<std::string> out;
    for (auto &r : allRoots())
        if (r.kind == kind) out.push_back(std::move(r.path));
    return out;
}
}  // namespace

std::vector<std::string> systemRoots() { return rootsOf(1); }
std::vector<std::string> preinstalledRoots() { return rootsOf(2); }

// No network, files, mounts, media, launches (an app id is a choice the person sees), notifications,
// window changes or rules (the runtime refuses each without its bit), no open-url (the interface layer
// refuses it), no other part (an app process or a files part has exits of its own). Its storage and
// settings are its own: plugin folders refuse hidden paths (tools/app-host/folders.cpp).
bool offlineBar(const Package &pkg) {
    const Manifest &m = pkg.manifest;
    if (pkg.system || !pkg.error.empty() || m.shellPart.empty() || !m.appPart.empty() || !m.filesPart.empty() ||
        !m.imePart.empty() || !m.settingsPart.empty())
        return false;
    if (m.permissions & ~uint32_t(PermWmRead)) return false;
    for (const auto &d : m.barStyles)
        if (d.hints.layout) return true;
    return false;
}

std::vector<std::string> packageRoots() {
    std::vector<std::string> out;
    for (auto &r : allRoots()) out.push_back(std::move(r.path));
    return out;
}

std::string preinstalledDir(const std::string &id, std::string *publisher, std::string *version) {
    if (!validPackageId(id)) return {};
    std::error_code ec;
    for (const std::string &r : preinstalledRoots()) {
        const fs::path d = fs::path(r) / id;
        if (fs::is_symlink(d, ec) || !fs::exists(d / "manifest.json", ec)) continue;
        std::string key, err, text;
        if (publisher && !image::folderSigner(d.string(), key, err)) key.clear();  // a broken signature: no updates
        if (publisher) *publisher = key;
        if (version) {
            Manifest m;
            if (readFile((d / "manifest.json").string(), text, 256 * 1024) && parseManifest(text, m, err)) *version = m.version;
        }
        return fs::weakly_canonical(d, ec).string();
    }
    return {};
}

namespace {

// The person's package images (plugins/image.hpp), after their own folders: one per id (the newest
// version), each with its unpacked view as its folder.
void addImages(std::vector<Package> &out, std::set<std::string> &seen) {
    struct Found {
        Package pkg;
        image::Index idx;
    };
    std::map<std::string, Found> best;
    EnabledList list;
    list.load();
    const auto sysRoots = systemRoots();
    std::vector<Package> broken;
    for (const std::string &folder : image::folders()) {
        std::error_code ec;
        std::vector<fs::path> files;
        for (const auto &e : fs::directory_iterator(folder, ec)) {
            std::error_code e2;
            const std::string name = e.path().filename().string();
            if (!name.empty() && name[0] != '.' && image::kindOf(name) != image::Kind::None && e.is_regular_file(e2)) files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        for (const fs::path &f : files) {
            Found found;
            Package &p = found.pkg;
            p.image = fs::weakly_canonical(f, ec).string();
            std::string text, err;
            if (!image::readIndex(p.image, found.idx, err) || !image::readMember(p.image, found.idx, "manifest.json", text, 256 * 1024, err) ||
                !parseManifest(text, p.manifest, err)) {
                p.manifest = {};
                p.manifest.id = p.manifest.name = f.filename().string();
                p.error = err;
                broken.push_back(std::move(p));
                continue;
            }
            if (image::kindOf(p.image) == image::Kind::App && p.manifest.appPart.empty())
                p.error = "an application package (.swapp) has no app part";
            if (image::kindOf(p.image) == image::Kind::Lang && p.manifest.languages.empty())
                p.error = "a language package (.swlang) has no contributes.languages";
            for (const std::string *part : {&p.manifest.shellPart, &p.manifest.settingsPart, &p.manifest.appPart, &p.manifest.imePart, &p.manifest.filesPart})
                if (p.error.empty() && !part->empty() && !found.idx.find(*part)) p.error = "the manifest's part " + *part + " isn't in the image";
            const std::string id = p.manifest.id;
            // The system's own packages keep their names.
            if (std::any_of(sysRoots.begin(), sysRoots.end(), [&](const std::string &r) { return fs::exists(r + "/" + id + "/manifest.json", ec); })) continue;
            // A preinstalled package's: only its author's signed update, newer than what was shipped.
            std::string shippedKey, shippedVersion;
            const std::string shipped = preinstalledDir(id, &shippedKey, &shippedVersion);
            const std::string own = shipped.empty() ? list.publisher(id) : shippedKey;
            if (p.error.empty() && !image::signer(p.image, found.idx, p.publisher, err)) p.error = err;
            if (!shipped.empty()) {
                if (!p.error.empty() || shippedKey.empty() || p.publisher != shippedKey ||
                    appimage::compareVersions(p.manifest.version, shippedVersion) <= 0)
                    continue;  // not an update of it: the shipped one runs
                p.preinstalled = true;
                p.shipped = shipped;
                p.shippedVersion = shippedVersion;
            } else if (p.error.empty() && !own.empty() && p.publisher != own)
                p.error = p.publisher.empty() ? "it isn't signed, and the one installed before was" : "it is signed by someone else than the one installed before";
            auto it = best.find(id);
            // One that can't run never hides one that can.
            if (it != best.end() && it->second.pkg.error.empty() != p.error.empty()) {
                if (p.error.empty()) it->second = std::move(found);
                continue;
            }
            if (it == best.end() || appimage::compareVersions(p.manifest.version, it->second.pkg.manifest.version) > 0)
                best[id] = std::move(found);
        }
    }
    std::vector<std::string> views;
    for (auto &[id, found] : best) {
        if (seen.count(id)) continue;  // the person's own folder of that id (a developer's) wins
        seen.insert(id);
        Package &p = found.pkg;
        if (p.error.empty()) {
            std::string err;
            p.dir = image::unpacked(p.image, found.idx, id, err);
            if (p.dir.empty()) p.error = "can't unpack it: " + err;
            else views.push_back(p.dir);
        }
        out.push_back(std::move(p));
    }
    for (Package &p : broken)
        if (seen.insert(p.manifest.id).second) out.push_back(std::move(p));
    image::prune(views);
}

}  // namespace

std::vector<Package> discover() {
    std::vector<Package> out;
    std::set<std::string> seen;
    const auto roots = allRoots();
    for (size_t r = 0; r < roots.size(); ++r) {
        if (r == 1) addImages(out, seen);
        std::error_code ec;
        std::vector<fs::path> dirs;
        for (const auto &e : fs::directory_iterator(roots[r].path, ec)) {
            std::error_code e2;
            if (e.is_directory(e2) && !e.is_symlink(e2)) dirs.push_back(e.path());
        }
        std::sort(dirs.begin(), dirs.end());
        for (const fs::path &d : dirs) {
            const std::string name = d.filename().string();
            if (!validPackageId(name) || seen.count(name)) continue;
            // An installed folder with no manifest at all (left empty by an install that moved the
            // package elsewhere) names nothing: it must not hide the package of that id further on.
            if (roots[r].kind != 0 && !fs::exists(d / "manifest.json", ec)) continue;
            seen.insert(name);
            Package p;
            p.dir = fs::weakly_canonical(d, ec).string();
            p.system = roots[r].kind == 1;
            p.preinstalled = roots[r].kind == 2;
            if (p.preinstalled) p.shipped = p.dir;
            std::string text, err;
            if (!readFile((d / "manifest.json").string(), text, 256 * 1024)) {
                p.manifest.id = name;
                p.error = "no readable manifest.json";
            } else if (!parseManifest(text, p.manifest, err)) {
                p.manifest.id = name;
                p.error = err;
            } else if (p.manifest.id != name) {
                p.error = "the folder is named " + name + " but the manifest's id is " + p.manifest.id;
                p.manifest.id = name;
            }
            if (!p.system && p.error.empty() && !image::folderSigner(p.dir, p.publisher, err)) p.error = err;
            if (p.preinstalled) p.shippedVersion = p.manifest.version;
            out.push_back(std::move(p));
        }
    }
    if (roots.size() <= 1) addImages(out, seen);
    return out;
}

std::string dataDir(const std::string &id) { return join(account::dataHome(), "/stillwater/plugin-data/") + id; }
std::string settingsPath(const std::string &id) { return join(account::configHome(), "/stillwater/plugins/") + id + ".json"; }
std::string enabledPath() { return join(account::configHome(), "/stillwater/plugins.json"); }
std::string statusPath() { return join(account::stateHome(), "/stillwater/plugin-status.json"); }
std::string placesPath() { return join(account::stateHome(), "/stillwater/app-places.conf"); }

std::map<std::string, PluginStatus> readStatus() {
    std::map<std::string, PluginStatus> out;
    std::string text;
    if (!readFile(statusPath(), text)) return out;
    const JV root = json::parse(text);
    if (!root.isObject()) return out;
    for (const auto &[id, v] : root.o) {
        if (!v.isObject() || !validPackageId(id)) continue;
        PluginStatus s;
        s.state = v.str("state");
        s.error = v.str("error");
        s.loadMs = uint64_t(std::max(0.0, v.num("loadMs")));
        if (const JV *l = member(v, "log", JV::Array))
            for (const JV &e : l->a)
                if (e.kind == JV::String) s.log.push_back(e.s);
        if (const JV *k = member(v, "keys", JV::Object))
            for (const auto &[cmd, e] : k->o)
                if (e.kind == JV::String) s.keys.emplace_back(cmd, e.s);
        out[id] = std::move(s);
    }
    return out;
}

bool writeStatus(const std::map<std::string, PluginStatus> &all) {
    auto str = [](const std::string &s) {
        JV v;
        v.kind = JV::String;
        v.s = s;
        return v;
    };
    JV root;
    root.kind = JV::Object;
    for (const auto &[id, s] : all) {
        JV e;
        e.kind = JV::Object;
        e.o.emplace_back("state", str(s.state));
        if (!s.error.empty()) e.o.emplace_back("error", str(s.error));
        JV ms;
        ms.kind = JV::Number;
        ms.n = double(s.loadMs);
        e.o.emplace_back("loadMs", ms);
        JV log;
        log.kind = JV::Array;
        for (const std::string &l : s.log) log.a.push_back(str(l));
        e.o.emplace_back("log", std::move(log));
        JV keys;
        keys.kind = JV::Object;
        for (const auto &[cmd, k] : s.keys) keys.o.emplace_back(cmd, str(k));
        e.o.emplace_back("keys", std::move(keys));
        root.o.emplace_back(id, std::move(e));
    }
    return writeFileAtomic(statusPath(), json::dump(root) + "\n");
}

uint64_t dataSize(const std::string &id) {
    std::error_code ec;
    uint64_t total = 0;
    const fs::path d(dataDir(id));
    if (!fs::is_directory(d, ec)) return 0;
    for (auto it = fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_regular_file(ec)) total += it->file_size(ec);
    return total;
}

bool readFile(const std::string &path, std::string &out, size_t maxBytes) {
    out.clear();
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[8192];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        if (out.size() + n > maxBytes) {
            std::fclose(f);
            return false;
        }
        out.append(buf, n);
    }
    std::fclose(f);
    return true;
}

bool writeFileAtomic(const std::string &path, std::string_view data) {
    if (path.empty()) return false;
    const fs::path p(path);
    std::error_code ec;
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
        ::chmod(p.parent_path().c_str(), 0700);
    }
    const std::string tmp = path + ".tmp";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        const ssize_t w = ::write(fd, data.data() + off, data.size() - off);
        if (w <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            return false;
        }
        off += size_t(w);
    }
    ::fsync(fd);
    ::close(fd);
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

// ---- EnabledList ----

void EnabledList::load() {
    granted_.clear();
    folders_.clear();
    hosts_.clear();
    actions_.clear();
    publishers_.clear();
    std::string text;
    if (!readFile(enabledPath(), text)) return;
    const JV root = json::parse(text);
    if (const JV *pub = root.isObject() ? member(root, "publishers", JV::Object) : nullptr)
        for (const auto &[id, v] : pub->o)
            if (validPackageId(id) && v.kind == JV::String && !v.s.empty()) publishers_[id] = v.s;  // a damaged key: nobody's
    const JV *en = root.isObject() ? member(root, "enabled", JV::Object) : nullptr;
    if (!en) return;
    for (const auto &[id, v] : en->o) {
        if (!validPackageId(id) || !v.isObject()) continue;
        uint32_t perms = 0;
        if (const JV *a = member(v, "permissions", JV::Array))
            for (const JV &e : a->a)
                if (e.kind == JV::String) perms |= permFromName(e.s);
        granted_[id] = perms;
        if (const JV *f = member(v, "folders", JV::Object))
            for (const auto &[fid, g] : f->o) {
                if (!validLocalId(fid) || !g.isObject()) continue;
                FolderGrant fg;
                fg.path = g.str("path");
                fg.write = g.str("access") == "read-write";
                if (!fg.path.empty() && fg.path[0] == '/') folders_[id][fid] = fg;
            }
        if (const JV *a = member(v, "net", JV::Array))
            for (const JV &e : a->a)
                if (e.kind == JV::String && e.s.size() <= 260) hosts_[id].push_back(e.s);
        if (const JV *a = member(v, "fileActions", JV::Array))
            for (const JV &e : a->a)
                if (e.kind == JV::String && validLocalId(e.s)) actions_[id].push_back(e.s);
    }
    seen_.clear();
    if (const JV *a = member(root, "seen", JV::Array))
        for (const JV &e : a->a)
            if (e.kind == JV::String && validPackageId(e.s)) seen_.push_back(e.s);
}

std::string EnabledList::publisher(const std::string &id) const {
    auto it = publishers_.find(id);
    return it == publishers_.end() ? std::string() : it->second;
}

bool EnabledList::adoptDefaults(const std::vector<Package> &pkgs) {
    bool changed = false;
    for (const Package &p : pkgs) {
        // A signed image that got here without the installer (put in its folder by hand, or before
        // there were signatures), and is on: its id is its publisher's from now.
        if (!p.image.empty() && p.error.empty() && !p.publisher.empty() && granted_.count(p.manifest.id) && !publishers_.count(p.manifest.id)) {
            publishers_[p.manifest.id] = p.publisher;
            changed = true;
        }
        if (!(p.system || p.preinstalled) || !p.error.empty() || !p.manifest.enabledByDefault) continue;
        const std::string &id = p.manifest.id;
        if (std::find(seen_.begin(), seen_.end(), id) != seen_.end()) continue;
        seen_.push_back(id);
        if (!granted_.count(id)) {
            enable(id, p.manifest.permissions, p.manifest.net);
            std::vector<std::string> acts;
            for (const auto &fa : p.manifest.fileActions) acts.push_back(fa.id);
            setFileActions(id, std::move(acts));
        }
        changed = true;
    }
    return changed;
}

bool EnabledList::save() const {
    JV root;
    root.kind = JV::Object;
    JV en;
    en.kind = JV::Object;
    for (const auto &[id, perms] : granted_) {
        JV entry;
        entry.kind = JV::Object;
        JV arr;
        arr.kind = JV::Array;
        for (const std::string &n : permNames(perms)) {
            JV s;
            s.kind = JV::String;
            s.s = n;
            arr.a.push_back(std::move(s));
        }
        entry.o.emplace_back("permissions", std::move(arr));
        if (auto f = folders_.find(id); f != folders_.end() && !f->second.empty()) {
            JV fo;
            fo.kind = JV::Object;
            for (const auto &[fid, g] : f->second) {
                JV go, path, access;
                go.kind = JV::Object;
                path.kind = access.kind = JV::String;
                path.s = g.path;
                access.s = g.write ? "read-write" : "read";
                go.o.emplace_back("path", std::move(path));
                go.o.emplace_back("access", std::move(access));
                fo.o.emplace_back(fid, std::move(go));
            }
            entry.o.emplace_back("folders", std::move(fo));
        }
        if (auto h = hosts_.find(id); h != hosts_.end() && !h->second.empty()) {
            JV ha;
            ha.kind = JV::Array;
            for (const std::string &t : h->second) {
                JV v;
                v.kind = JV::String;
                v.s = t;
                ha.a.push_back(std::move(v));
            }
            entry.o.emplace_back("net", std::move(ha));
        }
        if (auto f = actions_.find(id); f != actions_.end() && !f->second.empty()) {
            JV fa;
            fa.kind = JV::Array;
            for (const std::string &t : f->second) {
                JV v;
                v.kind = JV::String;
                v.s = t;
                fa.a.push_back(std::move(v));
            }
            entry.o.emplace_back("fileActions", std::move(fa));
        }
        en.o.emplace_back(id, std::move(entry));
    }
    root.o.emplace_back("enabled", std::move(en));
    if (!seen_.empty()) {
        JV arr;
        arr.kind = JV::Array;
        for (const std::string &id : seen_) {
            JV v;
            v.kind = JV::String;
            v.s = id;
            arr.a.push_back(std::move(v));
        }
        root.o.emplace_back("seen", std::move(arr));
    }
    if (!publishers_.empty()) {
        JV pub;
        pub.kind = JV::Object;
        for (const auto &[id, key] : publishers_) {
            JV v;
            v.kind = JV::String;
            v.s = key;
            pub.o.emplace_back(id, std::move(v));
        }
        root.o.emplace_back("publishers", std::move(pub));
    }
    return writeFileAtomic(enabledPath(), json::dump(root) + "\n");
}

bool EnabledList::fileActionOn(const std::string &id, const std::string &action) const {
    if (!granted_.count(id)) return false;
    const auto it = actions_.find(id);
    return it != actions_.end() && std::find(it->second.begin(), it->second.end(), action) != it->second.end();
}

void EnabledList::setFileActions(const std::string &id, std::vector<std::string> actions) {
    if (actions.empty()) actions_.erase(id);
    else actions_[id] = std::move(actions);
}

const FolderGrant *EnabledList::folder(const std::string &id, const std::string &folder) const {
    if (!enabled(id)) return nullptr;
    auto p = folders_.find(id);
    if (p == folders_.end()) return nullptr;
    auto f = p->second.find(folder);
    return f == p->second.end() ? nullptr : &f->second;
}

void EnabledList::setFolder(const std::string &id, const std::string &folder, const FolderGrant &g) {
    if (enabled(id) && validLocalId(folder) && !g.path.empty() && g.path[0] == '/') folders_[id][folder] = g;
}

void EnabledList::removeFolder(const std::string &id, const std::string &folder) {
    if (auto p = folders_.find(id); p != folders_.end()) p->second.erase(folder);
}

const std::map<std::string, FolderGrant> *EnabledList::folders(const std::string &id) const {
    auto p = folders_.find(id);
    return p == folders_.end() ? nullptr : &p->second;
}

void EnabledList::enable(const std::string &id, uint32_t perms, const std::vector<NetRule> &hosts) {
    granted_[id] = perms;
    auto &h = hosts_[id];
    h.clear();
    if (perms & PermNet)
        for (const NetRule &r : hosts) h.push_back(r.text);
}

std::vector<NetRule> EnabledList::hosts(const Manifest &m) const {
    std::vector<NetRule> out;
    if (!(granted(m.id) & PermNet)) return out;
    auto h = hosts_.find(m.id);
    if (h == hosts_.end()) return out;
    for (const NetRule &r : m.net)
        if (std::find(h->second.begin(), h->second.end(), r.text) != h->second.end()) out.push_back(r);
    return out;
}

uint32_t EnabledList::granted(const std::string &id) const {
    auto it = granted_.find(id);
    return it == granted_.end() ? 0 : it->second;
}

// ---- SettingsStore ----

SettingsStore::SettingsStore(const Manifest &m, std::string path) : m_(&m), path_(std::move(path)) {}

std::vector<std::string> SettingsStore::load() {
    std::map<std::string, Value> before = values_;
    values_.clear();
    std::string text;
    if (readFile(path_, text)) {
        const JV root = json::parse(text);
        if (root.isObject()) {
            for (const auto &[k, v] : root.o) {
                const SettingDecl *d = m_->setting(k);
                Value val;
                if (d && parseValue(v, d->type, val) && check(k, val, val).empty()) values_[d->key] = val;
            }
        }
    }
    // The keys whose value (stored or default) is different now.
    std::vector<std::string> changed;
    for (const SettingDecl &d : m_->settings) {
        auto a = before.find(d.key), b = values_.find(d.key);
        const Value &va = a == before.end() ? d.def : a->second, &vb = b == values_.end() ? d.def : b->second;
        if (!(va == vb)) changed.push_back(d.key);
    }
    return changed;
}

std::optional<Value> SettingsStore::get(std::string_view key) const {
    const SettingDecl *d = m_->setting(key);
    if (!d) return std::nullopt;
    auto it = values_.find(std::string(key));
    return it == values_.end() ? d->def : it->second;
}

std::string SettingsStore::check(std::string_view key, const Value &v, Value &out) const {
    const SettingDecl *d = m_->setting(key);
    if (!d) return "no setting '" + std::string(key) + "' is declared";
    // An integer for a number setting is fine.
    Value val = v;
    if (d->type == Value::Number && v.kind == Value::Integer) val.kind = Value::Number, val.n = double(v.i);
    if (val.kind != d->type) return "'" + std::string(key) + "' takes another type";
    if (val.kind == Value::Integer || val.kind == Value::Number) {
        const double x = val.kind == Value::Integer ? double(val.i) : val.n;
        if ((d->min && x < *d->min) || (d->max && x > *d->max)) return "'" + std::string(key) + "' is out of range";
    }
    if (val.kind == Value::Choice &&
        std::none_of(d->choices.begin(), d->choices.end(), [&](const auto &c) { return c.first == val.s; }))
        return "'" + val.s + "' is not one of the choices";
    if (val.kind == Value::Text && val.s.size() > 64 * 1024) return "text too long";
    out = val;
    return {};
}

std::string SettingsStore::set(std::string_view key, const Value &v, bool *changed) {
    if (changed) *changed = false;
    Value val;
    if (std::string err = check(key, v, val); !err.empty()) return err;
    if (get(key) == val) return {};
    values_[std::string(key)] = val;
    if (changed) *changed = true;
    return save() ? std::string() : "could not write " + path_;
}

bool SettingsStore::save() const {
    JV root;
    root.kind = JV::Object;
    for (const auto &[k, v] : values_) root.o.emplace_back(k, toJson(v));
    return writeFileAtomic(path_, json::dump(root) + "\n");
}


// What each permission lets a plugin do, in words (Settings' consent card, the installer).
const char *permTitle(uint32_t bit) {
    switch (bit) {
    case PermWmRead: return "See your windows";
    case PermWmManage: return "Move and change windows";
    case PermWmRules: return "Place new windows";
    case PermNotify: return "Show notifications";
    case PermLaunch: return "Open apps and links";
    case PermFiles: return "Folders you choose";
    case PermNet: return "Reach these websites";
    case PermMedia: return "Play audio";
    case PermMounts: return "Connect cloud storage";
    default: return "Unknown";
    }
}
const char *permDetail(uint32_t bit) {
    switch (bit) {
    case PermWmRead: return "Window titles and app names, which window has focus";
    case PermWmManage: return "Focus, close, float, move and resize windows";
    case PermWmRules: return "Where a new window opens, its size, floating";
    case PermNotify: return "Notifications under the plugin's name";
    case PermLaunch: return "Start apps and open links in your browser";
    case PermFiles: return "Only the folders you pick for it, when it asks";
    case PermNet: return "Only the hosts it lists";
    case PermMedia: return "Play music from its folders, shown in your media controls";
    case PermMounts: return "Sign in through your browser and show those accounts as folders in Files";
    default: return "";
    }
}
const char *permIcon(uint32_t bit) {
    switch (bit) {
    case PermWmRead: return "visibility";
    case PermWmManage: return "open_with";
    case PermWmRules: return "rule";
    case PermNotify: return "notifications";
    case PermLaunch: return "open_in_new";
    case PermFiles: return "folder";
    case PermNet: return "language";
    case PermMedia: return "music_note";
    case PermMounts: return "cloud";
    default: return "help";
    }
}
}  // namespace stillwater::plugins
