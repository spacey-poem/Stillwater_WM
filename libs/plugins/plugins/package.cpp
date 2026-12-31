#include "plugins/package.hpp"
#include "plugins/feeds.hpp"

#include "plugins/image.hpp"
#include "util/appimage.hpp"

#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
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

std::string styleText(const std::string &packageDir, const StyleDecl &d, std::string &err) {
    std::string text;
    const std::string path = iconFile(packageDir, d.file);
    if (path.empty() || !readFile(path, text, kMaxStyleBytes)) return err = d.file + " isn't in the package, or is too large", std::string();
    return text;
}

using JV = json::Value;

namespace {

constexpr const char *kPermNames[] = {"desktop.read", "wm.manage", "wm.rules", "notify", "launch", "files", "net", "media", "mounts", "feeds.read", "background",
                                     "system.read", "media.read", "calendar.read", "system.control", "apps.read", "apps.control", "notifications.read", "windows.animate", "menus.read", "menus.control",
                                     "sockets"};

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
// { "style": <shorthand>, "top": bool, "split": bool, "left": true | { "width", "folded", "fold", "opaque",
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
    d.split = boolOf(f, "split", false) && d.top && d.left && !d.leftOpaque && !d.sheet;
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
            d.motion = e.str("motion", "bar");
            if (d.motion != "bar" && d.motion != "host" && d.motion != "none") d.motion = "bar", m.warnings.push_back("bar widget '" + d.id + "': motion is bar, host or none");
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
    if (const JV *a = member(c, "styles", JV::Array)) {
        std::set<std::string> seen;
        for (const JV &e : a->a) {
            if (!e.isObject()) continue;
            StyleDecl d{e.str("id"), {}, e.str("description"), e.str("file")};
            if (!ids("style", d.id, seen)) continue;
            d.title = e.str("title", m.name.empty() ? d.id : m.name);
            if (d.file.rfind("assets/", 0) != 0 || d.file.size() < 13 || d.file.compare(d.file.size() - 5, 5, ".json") != 0 || d.file.find("..") != std::string::npos)
                m.warnings.push_back("style '" + d.id + "': file should be assets/<name>.json");
            else if (m.styles.size() >= 8) m.warnings.push_back("style '" + d.id + "': 8 at most");
            else m.styles.push_back(std::move(d));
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
            d.style = e.str("style");
            if (!d.style.empty() && !m.style(d.style)) d.style.clear(), m.warnings.push_back("bar style '" + d.id + "': its style isn't one of contributes.styles");
            d.edge = e.str("edge", "top");
            if (d.edge != "top" && d.edge != "bottom" && d.edge != "left" && d.edge != "right") d.edge = "top";
            d.frame = e.str("frame", "island");
            if (d.frame != "island" && d.frame != "fused") d.frame = "island";
            d.horizontalWorkspaces = boolOf(e, "horizontalWorkspaces", d.edge == "top" || d.edge == "bottom");
            d.mirrorable = (d.edge == "left" || d.edge == "right") && boolOf(e, "mirrorable", false);
            d.thickness = std::clamp(float(e.num("thickness", 32)), 16.f, 160.f);
            d.settingsPage = e.str("settingsPage");
            if (!d.settingsPage.empty() && (!validLocalId(d.settingsPage) || m.settingsPart.empty())) {
                m.warnings.push_back("bar style '" + d.id + "': settingsPage needs parts.settings and an id of a page it draws");
                d.settingsPage.clear();
            }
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
                    d.hints.drawsContent = d.hints.layout && boolOf(*h, "drawsContent", false);
                    if (h->get("strip")) {
                        if (d.hints.layout && d.edge == "bottom") d.hints.strip = int(std::clamp(h->num("strip", 0), 20.0, 48.0));
                        else m.warnings.push_back("bar style '" + d.id + "': strip needs layout and the bottom edge");
                    }
                    if (h->get("headroom")) {
                        if (d.hints.strip) d.hints.headroom = int(std::clamp(h->num("headroom", 0), 0.0, 96.0));
                        else m.warnings.push_back("bar style '" + d.id + "': headroom needs strip");
                    }
                    if (const JV *l = member(*h, "settings", JV::Array))
                        for (const JV &k : l->a)
                            if (k.kind == JV::String && d.hints.settings.size() < 4) d.hints.settings.push_back(k.s);
                    if (boolOf(*h, "floats", false)) {
                        if (d.hints.layout) d.hints.floats = true;
                        else m.warnings.push_back("bar style '" + d.id + "': floats needs layout");
                    }
                    if (boolOf(*h, "mediaButtons", false)) {
                        if (d.hints.drawsContent) d.hints.mediaButtons = true;
                        else m.warnings.push_back("bar style '" + d.id + "': mediaButtons needs drawsContent");
                    }
                    if (const JV *po = h->get("popouts"); po && po->isObject()) {
                        if (!d.hints.drawsContent) m.warnings.push_back("bar style '" + d.id + "': popouts need drawsContent");
                        else
                            for (const auto &[kind, v] : po->o) {
                                if (!popoutNeeds(kind) || !v.isObject()) {
                                    m.warnings.push_back("bar style '" + d.id + "': popouts are control, calendar, media, launcher, notifications, menu, app-menu");
                                    continue;
                                }
                                const uint32_t needs = popoutNeeds(kind);
                                if ((m.permissions & needs) != needs) {
                                    m.warnings.push_back("bar style '" + d.id + "': its " + kind + " popout needs " + [&] {
                                        std::string s;
                                        for (const auto &n : permNames(needs)) s += (s.empty() ? "" : ", ") + n;
                                        return s;
                                    }());
                                    continue;
                                }
                                if (kind == "app-menu") d.hints.menuGlideMs = uint32_t(std::clamp(v.num("glide", 0), 0.0, 600.0));
                                if (kind == "menu") {
                                    d.hints.menuHeader = std::clamp(float(v.num("header", 64)), 0.f, 200.f);
                                    d.hints.menuStrip = std::clamp(float(v.num("strip", 64)), 0.f, 200.f);
                                    d.hints.menuRow = std::clamp(float(v.num("row", 40)), 24.f, 80.f);
                                }
                                d.hints.popouts[kind] = {std::clamp(float(v.num("width", 380)), 200.f, 720.f), std::clamp(float(v.num("height", 480)), 120.f, 900.f)};
                            }
                    }
                    if (const JV *wm = h->get("windowMotion"); wm && wm->isObject()) {
                        if (!d.hints.drawsContent) m.warnings.push_back("bar style '" + d.id + "': windowMotion needs drawsContent");
                        else if (!(m.permissions & PermWindowsAnimate)) m.warnings.push_back("bar style '" + d.id + "': windowMotion needs windows.animate");
                        else {
                            auto ms = [&](const char *k) { return wm->get(k) ? uint32_t(std::clamp(wm->num(k, 0), 120.0, 900.0)) : 0u; };
                            d.hints.minimizeMs = ms("minimize"), d.hints.restoreMs = ms("restore");
                        }
                    }
                    if (const JV *pm = h->get("popoutMotion"); pm && pm->isObject()) {
                        if (!d.hints.drawsContent) m.warnings.push_back("bar style '" + d.id + "': popoutMotion needs drawsContent");
                        else {
                            auto ms = [&](const char *k) { return pm->get(k) ? uint32_t(std::clamp(pm->num(k, 0), 120.0, 900.0)) : 0u; };
                            d.hints.popoutOpenMs = ms("open"), d.hints.popoutCloseMs = ms("close");
                        }
                    }
                    if (const JV *fr = h->get("frames"); fr && fr->isArray())
                        for (const JV &f : fr->a) {
                            const std::string k = f.kind == JV::String ? f.s : std::string();
                            if (k == "launcher") d.hints.frameLauncher = true;
                            else if (k == "popout") d.hints.framePopout = true;
                            else if (k == "card") d.hints.frameCard = true;
                            else m.warnings.push_back("bar style '" + d.id + "': frames are launcher, popout, card");
                        }
                    if (const JV *a = h->get("appIcons")) {
                        const std::string file = a->kind == JV::String ? a->s : a->isObject() ? a->str("file") : "";
                        const std::string by = a->isObject() ? a->str("setting") : "";
                        if (file.rfind("assets/", 0) != 0) m.warnings.push_back("bar style '" + d.id + "': appIcons is a list in assets/");
                        else d.hints.appIcons = file, d.hints.appIconsSetting = by;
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
                    if (w.layer != "normal" && w.layer != "pip" && w.layer != "video") {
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
    if (const JV *s = member(c, "spatial", JV::Object)) {
        m.spatialPage = s->str("settingsPage");
        if (!m.spatialPage.empty() && !validLocalId(m.spatialPage)) m.spatialPage.clear(), m.warnings.push_back("spatial: settingsPage is a page's id");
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
                takeRel("rules", in.autocorrect.rules);
                if (const std::string kind = ac->str("kind", "builtin"); kind == "wasm") {
                    in.autocorrect.corrector = ac->str("part", "*");  // "*": parts.corrector
                    const JV *ctx = ac->get("context");
                    in.autocorrect.context = ctx && ctx->kind == JV::Bool && ctx->b;
                } else if (kind != "builtin") {
                    m.warnings.push_back("input '" + in.id + "': unknown autocorrect.kind '" + kind + "'");
                }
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
    if (name == "wm.read") return PermWmRead;  // its name before the observing scopes (docs/plugins.md)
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
const StyleDecl *Manifest::style(std::string_view sid) const {
    for (const auto &s : styles)
        if (s.id == sid) return &s;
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
std::string endpointLabel(const EndpointDecl &d) {
    if (d.address.empty()) return d.title + (d.find.empty() ? ": you give its address" : ": you pick it on your network or give its address") + (d.tls ? " (encrypted)" : "");
    const bool lan = d.address.rfind("lan:", 0) == 0;
    return d.address.substr(lan ? 4 : 0) + (lan ? " (may be on your network)" : "") + (d.tls ? " (encrypted)" : "");
}
const EndpointDecl *Manifest::endpoint(std::string_view id) const {
    for (const EndpointDecl &e : endpoints)
        if (e.id == id) return &e;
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
const AppWindowDecl *videoWindow(const std::vector<AppDecl> &apps) {
    for (const AppDecl &a : apps)
        if (!a.windows.empty() && a.windows.front().layer == "video") return &a.windows.front();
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

bool previewRole(std::string_view n) {
    static constexpr std::string_view roles[] = {
        "background", "onBackground", "surface", "onSurface", "surfaceVariant", "onSurfaceVariant",
        "surfaceContainerLowest", "surfaceContainerLow", "surfaceContainer", "surfaceContainerHigh", "surfaceContainerHighest",
        "primary", "onPrimary", "primaryContainer", "onPrimaryContainer", "secondary", "onSecondary", "secondaryContainer",
        "onSecondaryContainer", "tertiary", "onTertiary", "tertiaryContainer", "onTertiaryContainer", "error", "onError",
        "errorContainer", "onErrorContainer", "outline", "outlineVariant"};
    return std::find(std::begin(roles), std::end(roles), n) != std::end(roles);
}

namespace {

constexpr size_t kPreviewShapes = 48, kPreviewPath = 2048;

// Drawn by the host's own code: numbers within bounds, a path of SVG's letters and digits, names of roles.
void parsePreview(const JV &list, Manifest &m) {
    for (size_t i = 0; i < list.a.size(); ++i) {
        const auto bad = [&](const std::string &why) { m.warnings.push_back("preview: shape " + std::to_string(i + 1) + ": " + why); };
        if (m.preview.size() >= kPreviewShapes) {
            m.warnings.push_back("preview: more than " + std::to_string(kPreviewShapes) + " shapes");
            return;
        }
        const JV &e = list.a[i];
        if (!e.isObject()) { bad("not an object"); continue; }
        PreviewShape s;
        const auto numbers = [&](const char *key, size_t n) {
            const JV *v = member(e, key, JV::Array);
            if (!v || v->a.size() != n) return false;
            for (size_t k = 0; k < n; ++k) {
                if (v->a[k].kind != JV::Number || !(v->a[k].n >= -200 && v->a[k].n <= 300)) return false;
                s.at[k] = float(v->a[k].n);
            }
            return true;
        };
        if (e.get("box")) {
            if (!numbers("box", 4) || s.at[2] <= 0 || s.at[3] <= 0) { bad("box is [x, y, width, height]"); continue; }
        } else if (e.get("circle")) {
            if (!numbers("circle", 3) || s.at[2] <= 0) { bad("circle is [x, y, radius]"); continue; }
            const float r = s.at[2];
            s.at[0] -= r, s.at[1] -= r, s.at[2] = s.at[3] = 2 * r, s.round = -1;
        } else if (e.get("path")) {
            s.kind = PreviewShape::Path, s.text = e.str("path");
            const bool fine = !s.text.empty() && s.text.size() <= kPreviewPath &&
                              s.text.find_first_not_of("MmLlHhVvCcSsQqTtAaZz0123456789 .,+-e") == std::string::npos;
            if (!fine) { bad("path is SVG path data, at most " + std::to_string(kPreviewPath) + " bytes"); continue; }
        } else if (e.get("icon")) {
            s.kind = PreviewShape::Icon, s.text = e.str("icon");
            if (!validLocalId(s.text) || !numbers("at", 3) || s.at[2] <= 0) { bad("icon is a glyph's name, with \"at\": [x, y, size]"); continue; }
        } else {
            bad("needs box, circle, path or icon");
            continue;
        }
        if (const JV *two = member(e, "fill", JV::Array); two && two->a.size() == 2) {
            if (two->a[0].kind == JV::String) s.fill = two->a[0].s;
            if (two->a[1].kind == JV::String) s.fillTo = two->a[1].s;
            if (!previewRole(s.fillTo)) s.fill.clear();
        } else {
            s.fill = e.str("fill", "onSurface");
        }
        if (!previewRole(s.fill)) { bad("fill is a colour of the theme, or two (docs/plugins.md \"Icon and preview\")"); continue; }
        s.opacity = float(std::clamp(e.num("opacity", 1), 0.0, 1.0));
        s.stroke = float(std::clamp(e.num("stroke", 0), 0.0, 50.0));
        if (s.kind == PreviewShape::Box && s.round >= 0) s.round = e.str("round") == "full" ? -1.f : float(std::clamp(e.num("round", 1), 0.0, 3.0));
        m.preview.push_back(std::move(s));
    }
}

}  // namespace

namespace {
// An address fit to show and to ask: https, a public name, nothing that hides where it leads.
bool webUrl(const std::string &u) {
    constexpr std::string_view kScheme = "https://";
    if (u.size() > 1000 || u.rfind(kScheme, 0) != 0) return false;
    if (std::any_of(u.begin(), u.end(), [](unsigned char c) { return c <= ' ' || c >= 0x7f || std::string_view("\"<>\\^`{|}@").find(char(c)) != std::string_view::npos; })) return false;
    const std::string host = u.substr(kScheme.size(), u.find_first_of("/?#", kScheme.size()) - kScheme.size());
    NetRule r;
    std::string why;
    return parseNetRule(host, r, why) && r.https && !r.wildcard && !r.lan && !r.local;
}

void parseCredits(const JV &list, Manifest &m) {
    for (const JV &e : list.a) {
        CreditDecl c;
        if (e.isObject()) {
            c.what = e.str("what"), c.author = e.str("author"), c.source = e.str("source");
            if (const JV *l = e.get("license"); l && l->isObject()) c.license = l->str("name"), c.licenseUrl = l->str("url");
        }
        const auto fits = [](const std::string &s) { return !s.empty() && s.size() <= 80; };
        if (m.credits.size() < 16 && fits(c.what) && fits(c.author) && fits(c.license) && (c.source.empty() || webUrl(c.source)) && (c.licenseUrl.empty() || webUrl(c.licenseUrl)))
            m.credits.push_back(std::move(c));
        else m.warnings.push_back("credit '" + c.what + "': what, author and license.name (80 bytes at most each), source and license.url https addresses, 16 at most");
    }
}

void parseDownloads(const JV &list, Manifest &m) {
    for (const JV &e : list.a) {
        DownloadDecl d;
        std::string why;
        if (e.isObject()) {
            d.id = e.str("id");
            d.title = e.str("title");
            d.description = e.str("description");
            d.source = e.str("source");
            if (const JV *l = e.get("license"); l && l->isObject()) d.license = l->str("name"), d.licenseUrl = l->str("url");
            if (const JV *files = member(e, "files", JV::Array))
                for (const JV &f : files->a) {
                    if (!f.isObject()) continue;
                    const double size = f.num("size", 0);
                    DownloadFile x{f.str("url"), f.str("sha256"), size >= 1 && size <= double(kMaxDownloadBytes) ? uint64_t(size) : 0, f.str("as"), f.str("member")};
                    const bool hex = x.sha256.size() == 64 && x.sha256.find_first_not_of("0123456789abcdef") == std::string::npos;
                    const bool name = !x.as.empty() && x.as.size() <= 64 && x.as[0] != '.' &&
                                      std::all_of(x.as.begin(), x.as.end(), [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '_' || c == '-'; });
                    if (!webUrl(x.url)) why = "url is an https address on the internet";
                    else if (!hex) why = "sha256 is 64 hex digits, lower case";
                    else if (!x.size) why = "size is the file's exact bytes, 64 MiB at most";
                    else if (!name || std::any_of(d.files.begin(), d.files.end(), [&](const DownloadFile &o) { return o.as == x.as; })) why = "'as' is a plain file name of its own";
                    else if (x.member.size() > 200) why = "member is too long";
                    d.files.push_back(std::move(x));
                }
        }
        if (!why.empty()) {
        } else if (!validLocalId(d.id) || std::any_of(m.downloads.begin(), m.downloads.end(), [&](const DownloadDecl &o) { return o.id == d.id; })) why = "bad or repeated id";
        else if (d.title.empty() || d.title.size() > 80 || d.description.size() > 300) why = "a title (80 bytes at most) and a description (300)";
        else if (d.files.empty() || d.files.size() > 8) why = "1 to 8 files";
        else if (d.license.empty() || d.license.size() > 80) why = "license.name says what it is under";
        else if ((!d.source.empty() && !webUrl(d.source)) || (!d.licenseUrl.empty() && !webUrl(d.licenseUrl))) why = "source and license.url are https addresses";
        else if (m.downloads.size() == 8) why = "more than 8";
        else if (!hasCorrector(m) && !hasImePart(m)) why = "only a corrector or an input method can read one";
        if (why.empty()) m.downloads.push_back(std::move(d));
        else m.warnings.push_back("download '" + d.id + "': " + why);
    }
}
}  // namespace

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
    m.icon = root.str("icon");
    if (!validIcon(m.icon)) m.icon.clear(), m.warnings.push_back("bad icon (a glyph's name or assets/<file>)");
    if (const JV *a = member(root, "preview", JV::Array)) parsePreview(*a, m);
    if (!m.sdk.empty() && m.sdk != "^1.0" && m.sdk != "1" && m.sdk.rfind("^1.", 0) != 0 && m.sdk.rfind("1.", 0) != 0)
        return err = "needs SDK " + m.sdk + "; this host has 1.0", false;
    if (const JV *p = root.get("parts"); p && p->isObject()) {
        m.shellPart = p->str("shell");
        m.settingsPart = p->str("settings");
        m.appPart = p->str("app");
        m.imePart = p->str("ime");
        m.filesPart = p->str("files");
        m.correctorPart = p->str("corrector");
        m.archivePart = p->str("archive");
        m.spatialPart = p->str("spatial");
        if (!m.appPart.empty() && !validPart(m.appPart)) return err = "parts.app must be a .wasm file in the package", false;
        if (!m.shellPart.empty() && !validPart(m.shellPart)) return err = "parts.shell must be a .wasm file in the package", false;
        if (!m.settingsPart.empty() && !validPart(m.settingsPart)) return err = "parts.settings must be a .wasm file in the package", false;
        if (!m.imePart.empty() && !validPart(m.imePart)) return err = "parts.ime must be a .wasm file in the package", false;
        if (!m.filesPart.empty() && !validPart(m.filesPart)) return err = "parts.files must be a .wasm file in the package", false;
        if (p->get("lock")) return err = "lock screens are themes now, not plugins (Settings > Lock screen)", false;
        if (!m.correctorPart.empty() && !validPart(m.correctorPart)) return err = "parts.corrector must be a .wasm file in the package", false;
        if (!m.spatialPart.empty() && !validPart(m.spatialPart)) return err = "parts.spatial must be a .wasm file in the package", false;
        if (!m.archivePart.empty() && !validPart(m.archivePart)) return err = "parts.archive must be a .wasm file in the package", false;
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
            } else if (r.tcp) {
                m.warnings.push_back("net: '" + e.s + "': tcp:// belongs in \"endpoints\"");
            } else if (m.net.size() >= 32) {
                m.warnings.push_back("net: more than 32 hosts; '" + e.s + "' ignored");
            } else if (std::none_of(m.net.begin(), m.net.end(), [&](const NetRule &o) { return o.text == r.text; })) {
                m.net.push_back(std::move(r));
            }
        }
        if (!m.net.empty() && !(m.permissions & PermNet)) m.warnings.push_back("net hosts without the net permission: never reached");
    }
    if (const JV *a = member(root, "endpoints", JV::Array)) {
        for (const JV &e : a->a) {
            EndpointDecl d;
            if (e.isObject()) d.id = e.str("id");
            const auto bad = [&](const std::string &why) { m.warnings.push_back("endpoint '" + d.id + "': " + why); };
            if (!validLocalId(d.id)) { bad("not an id"); continue; }
            if (m.endpoint(d.id)) { bad("listed twice"); continue; }
            if (m.endpoints.size() == 16) { bad("more than 16: ignored"); continue; }
            d.title = e.str("title", d.id);
            if (d.title.size() > 80) d.title.resize(80);
            d.tls = boolOf(e, "tls", false);
            const double port = e.num("port", 0);
            if (port < 0 || port > 65535 || port != double(uint16_t(port))) { bad("not a port"); continue; }
            d.port = uint16_t(port);
            std::string address = e.str("address"), why;
            if (address.empty() != boolOf(e, "ask", false)) { bad("either \"address\" or \"ask\": true"); continue; }
            if (!address.empty()) {
                const bool lan = address.rfind("lan:", 0) == 0;
                if (!parseAddress(lan ? address.substr(4) : address, d.port, d.address, why)) { bad(why); continue; }
                if (lan) d.address = "lan:" + d.address;
            }
            if (const JV *f = e.get("find")) {
                const auto type = [&](const JV &t) {
                    // (net/mdns.hpp's mdnsType)
                    const std::string &s = t.s;
                    const bool good = t.kind == JV::String && s.size() > 6 && s.size() <= 21 && s[0] == '_' && s.compare(s.size() - 5, 5, "._tcp") == 0 &&
                                      std::all_of(s.begin() + 1, s.end() - 5, [](char c) { return lowerAlnum(c) || c == '-'; });
                    if (!good) bad("\"find\": '" + s + "' isn't a service type as in \"_mqtt._tcp\"");
                    else if (d.find.size() == 4) bad("\"find\": more than 4 types");
                    else d.find.push_back(s);
                };
                if (!d.address.empty()) bad("\"find\" is for one the person picks (\"ask\")");
                else if (f->kind != JV::Array) type(*f);
                else
                    for (const JV &t : f->a) type(t);
            }
            m.endpoints.push_back(std::move(d));
        }
        if (!m.endpoints.empty() && !(m.permissions & PermSockets)) m.warnings.push_back("endpoints without the sockets permission: never reached");
    }
    if ((m.permissions & PermSockets) && m.appPart.empty()) m.warnings.push_back("the sockets permission without parts.app: only an app connects");
    if (const JV *a = member(root, "publishes", JV::Array)) {
        for (const JV &e : a->a) {
            if (e.kind != JV::String || !validFeedKind(e.s)) m.warnings.push_back("publishes: " + (e.kind == JV::String ? "'" + e.s + "'" : std::string("an entry")) + " isn't a feed kind a package may publish");
            else if (m.publishes.size() == 8) m.warnings.push_back("publishes: more than 8 kinds; '" + e.s + "' ignored");
            else if (std::find(m.publishes.begin(), m.publishes.end(), e.s) == m.publishes.end()) m.publishes.push_back(e.s);
        }
        if (!m.publishes.empty() && m.shellPart.empty() && m.appPart.empty()) m.warnings.push_back("publishes without parts.shell or parts.app: nothing publishes");
    }
    if (const JV *b = root.get("background"); b && b->isObject()) {
        const std::string run = b->str("run");
        if (run != "always" && run != "interval") m.warnings.push_back("background: run is \"always\" or \"interval\"");
        else if (m.appPart.empty()) m.warnings.push_back("background without parts.app: nothing to run");
        else m.background = BackgroundDecl{run == "always", uint32_t(std::clamp(b->num("everyMinutes", 30), 5.0, 1440.0))};
        if (m.background && !(m.permissions & PermBackground)) m.warnings.push_back("background without the background permission: never run");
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
    for (BarStyleDecl &d : m.barStyles) {
        const std::string &by = d.hints.appIconsSetting;
        if (by.empty() || std::any_of(m.settings.begin(), m.settings.end(), [&](const SettingDecl &s) { return s.key == by && s.type == Value::Boolean; })) continue;
        m.warnings.push_back("bar style '" + d.id + "': appIcons goes by a yes-or-no setting of the package: there is no '" + by + "'");
        d.hints.appIconsSetting.clear();
    }
    for (BarStyleDecl &b : m.barStyles)
        std::erase_if(b.hints.settings, [&](const std::string &k) {
            const SettingDecl *d = m.setting(k);
            const bool shows = d && (d->type == Value::Boolean || ((d->type == Value::Integer || d->type == Value::Number) && d->min && d->max));
            if (!shows) m.warnings.push_back("bar style '" + b.id + "': setting '" + k + "' is no switch or number with a range here");
            return !shows;
        });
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
    if (const JV *a = member(root, "downloads", JV::Array)) parseDownloads(*a, m);
    if (const JV *l = root.get("license"); l && l->isObject()) {
        m.license = l->str("name"), m.licenseUrl = l->str("url");
        if (m.license.size() > 80 || (!m.licenseUrl.empty() && !webUrl(m.licenseUrl))) m.license.clear(), m.licenseUrl.clear(), m.warnings.push_back("license: a name (80 bytes at most) and an https address");
    }
    if (const JV *a = member(root, "credits", JV::Array)) parseCredits(*a, m);
    if (needsShell && m.shellPart.empty()) return err = "contributes widgets, styles, commands or a palette group but has no parts.shell", false;
    for (const auto &p : m.settingsPages)
        if (p.from == "settings.wasm" && m.settingsPart.empty()) return err = "settings page '" + p.id + "' needs parts.settings", false;
    for (auto &l : m.languages)
        for (auto &in : l.inputs) {
            if (std::string &part = in.autocorrect.corrector; !part.empty()) {
                if (part == "*") part = m.correctorPart;
                if (part.empty()) return err = "input '" + in.id + "' uses a wasm corrector but has no parts.corrector", false;
                if (!validPart(part)) return err = "input '" + in.id + "' autocorrect.part must be a .wasm file in the package", false;
            }
            if (in.imeKind == "wasm") {
                const std::string &part = in.imePart.empty() ? m.imePart : in.imePart;
                if (part.empty()) return err = "input '" + in.id + "' uses a wasm IME but has no parts.ime", false;
                if (!validPart(part)) return err = "input '" + in.id + "' ime.part must be a .wasm file in the package", false;
            }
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

// The parts besides the shell's are ways out of their own (an app or files part has the network's and the
// files' interfaces, a settings page can notify and open links), and every part shares the package's
// storage. That storage and the settings are its own: granted folders refuse hidden paths
// (tools/app-host/folders.cpp). open-url needs no permission: the interface layer refuses it.
uint32_t popoutNeeds(std::string_view kind) {
    if (kind == "control") return PermSystemRead | PermSystemControl;
    if (kind == "calendar") return PermCalendarRead;
    if (kind == "media") return PermMediaRead | PermSystemControl;
    if (kind == "launcher") return PermAppsRead | PermAppsControl;
    if (kind == "menu") return PermAppsControl;
    if (kind == "app-menu") return PermMenusRead | PermMenusControl;
    if (kind == "notifications") return PermNotesRead | PermSystemControl;
    return 0;
}

uint32_t systemPartNeeds(std::string_view part) {
    for (const char *p : {"sound", "outputs", "inputs", "streams", "network", "networks", "bluetooth", "devices", "battery", "brightness", "tailscale", "timers"})
        if (part == p) return PermSystemRead;
    if (part == "players" || part == "up-next") return PermMediaRead;
    if (part == "events") return PermCalendarRead;
    if (part == "apps") return PermAppsRead;
    if (part == "menu") return PermAppsControl;
    if (part == "app-menu") return PermMenusControl;
    if (part == "notifications") return PermNotesRead;
    return 0;
}

bool hasImePart(const Manifest &m) {
    if (!m.imePart.empty()) return true;
    for (const auto &l : m.languages)
        for (const auto &in : l.inputs)
            if (in.imeKind == "wasm") return true;
    return false;
}

bool hasCorrector(const Manifest &m, bool *context) {
    bool any = !m.correctorPart.empty(), told = false;
    for (const auto &l : m.languages)
        for (const auto &in : l.inputs)
            if (!in.autocorrect.corrector.empty()) any = true, told |= in.autocorrect.context;
    if (context) *context = told;
    return any;
}

bool hasSpatial(const Manifest &m) { return !m.spatialPart.empty(); }

std::string classConflict(const Manifest &m) {
    const uint32_t sees = m.permissions & kPermObserve;
    const bool corrects = hasCorrector(m), ime = hasImePart(m) || corrects;  // told what is typed
    const bool hears = hasSpatial(m);
    if (!sees && !ime && !hears) return {};
    std::string out;
    auto add = [&](const std::string &s) { out += (out.empty() ? "" : ", ") + s; };
    for (const std::string &n : permNames(m.permissions & kPermExits)) add(n);
    if (!m.appPart.empty()) add("an app part");
    if (!m.filesPart.empty()) add("a files part");
    if (!m.archivePart.empty()) add("an archive part");
    if (!ime && !m.imePart.empty()) add("an input method part");
    // A settings part is no way out: Settings runs a confined package's with no notifications and no open-url, and its
    // world has nothing else (tools/settings/plugin_ui.cpp). Input methods still hold no other part.
    if (ime && !m.settingsPart.empty()) add("a settings part");
    for (const auto &w : m.barWidgets)
        if (w.shareWithBars) {
            add("a widget that shares with bars");
            break;
        }
    if (!m.publishes.empty()) add("a published feed");
    if ((ime || hears) && !m.shellPart.empty()) add("a shell part");  // it could keep in its storage what the ime part may not
    if (hears && ime) add(hasImePart(m) ? "an input method" : "a corrector");
    if ((ime || hears) && sees)
        for (const std::string &n : permNames(sees)) add(n);
    if (out.empty()) return {};
    if (hears) return "it is a spatial sound engine, which hears what your apps play, and has more than that (" + out + "): such a package holds nothing else but its settings page";
    if (corrects && !hasImePart(m))
        return "it corrects what you type, which it receives, and has more than that (" + out + "): a corrector's package holds nothing else";
    if (ime) return "it is an input method, which receives what you type, and has more than that (" + out + "): an input method's package holds nothing else";
    std::string in;
    for (const std::string &n : permNames(sees)) in += (in.empty() ? "" : ", ") + n;
    return "it asks to see your desktop (" + in + ") and has ways to send that out (" + out + "): a plugin may have one or the other";
}

bool confined(const Package &pkg) {
    return !pkg.system && pkg.error.empty() && ((pkg.manifest.permissions & kPermObserve) || hasImePart(pkg.manifest) || hasCorrector(pkg.manifest) || hasSpatial(pkg.manifest)) &&
           classConflict(pkg.manifest).empty();
}

std::string packageClass(const Manifest &m, bool isSystem) {
    if (isSystem || !classConflict(m).empty()) return {};
    return ((m.permissions & kPermObserve) || hasImePart(m) || hasCorrector(m) || hasSpatial(m)) ? "confined" : "connected";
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
            for (const std::string *part : {&p.manifest.shellPart, &p.manifest.settingsPart, &p.manifest.appPart, &p.manifest.imePart, &p.manifest.filesPart, &p.manifest.archivePart})
                if (p.error.empty() && !part->empty() && !found.idx.find(*part)) p.error = "the manifest's part " + *part + " isn't in the image";
            if (p.error.empty()) p.error = classConflict(p.manifest);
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
            if (!p.system && p.error.empty()) p.error = classConflict(p.manifest);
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
    endpoints_.clear();
    actions_.clear();
    publishers_.clear();
    classes_.clear();
    std::string text;
    if (!readFile(enabledPath(), text)) return;
    const JV root = json::parse(text);
    if (const JV *pub = root.isObject() ? member(root, "publishers", JV::Object) : nullptr)
        for (const auto &[id, v] : pub->o)
            if (validPackageId(id) && v.kind == JV::String && !v.s.empty()) publishers_[id] = v.s;  // a damaged key: nobody's
    if (const JV *cls = root.isObject() ? member(root, "classes", JV::Object) : nullptr)
        for (const auto &[id, v] : cls->o)
            if (validPackageId(id) && v.kind == JV::String && (v.s == "confined" || v.s == "connected")) classes_[id] = v.s;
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
        if (const JV *o = member(v, "endpoints", JV::Object))
            for (const auto &[eid, g] : o->o)
                if (validLocalId(eid) && g.isObject() && !g.str("address").empty()) endpoints_[id][eid] = {g.str("address"), boolOf(g, "tls", false)};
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

std::string EnabledList::pluginClass(const std::string &id) const {
    auto it = classes_.find(id);
    return it == classes_.end() ? std::string() : it->second;
}

void EnabledList::setPluginClass(const std::string &id, const std::string &cls) {
    if (cls == "confined" || cls == "connected") classes_[id] = cls;
}

bool EnabledList::classChanged(const Package &pkg) const {
    const std::string was = pluginClass(pkg.manifest.id);
    const std::string now = packageClass(pkg.manifest, pkg.system);
    return !was.empty() && !now.empty() && was != now;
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
        // Pin the class of already-enabled packages on first sight so a later update cannot switch quietly.
        if (p.error.empty() && granted_.count(p.manifest.id) && !classes_.count(p.manifest.id)) {
            const std::string cls = packageClass(p.manifest, p.system);
            if (!cls.empty()) classes_[p.manifest.id] = cls, changed = true;
        }
        if (!(p.system || p.preinstalled) || !p.error.empty() || !p.manifest.enabledByDefault) continue;
        const std::string &id = p.manifest.id;
        if (std::find(seen_.begin(), seen_.end(), id) != seen_.end()) continue;
        seen_.push_back(id);
        if (!granted_.count(id)) {
            enable(p.manifest, p.manifest.permissions);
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
        if (auto h = endpoints_.find(id); h != endpoints_.end() && !h->second.empty()) {
            JV eo;
            eo.kind = JV::Object;
            for (const auto &[eid, g] : h->second) {
                JV go, address, tls;
                go.kind = JV::Object, address.kind = JV::String, tls.kind = JV::Bool;
                address.s = g.address, tls.b = g.tls;
                go.o.emplace_back("address", std::move(address));
                go.o.emplace_back("tls", std::move(tls));
                eo.o.emplace_back(eid, std::move(go));
            }
            entry.o.emplace_back("endpoints", std::move(eo));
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
    if (!classes_.empty()) {
        JV cls;
        cls.kind = JV::Object;
        for (const auto &[id, c] : classes_) {
            JV v;
            v.kind = JV::String;
            v.s = c;
            cls.o.emplace_back(id, std::move(v));
        }
        root.o.emplace_back("classes", std::move(cls));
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

void EnabledList::enable(const Manifest &m, uint32_t perms) {
    enable(m.id, perms, m.net);
    std::map<std::string, EndpointGrant> now;
    if (perms & PermSockets)
        for (const EndpointDecl &d : m.endpoints)
            if (!d.address.empty()) now[d.id] = {d.address, d.tls};
            else if (std::string a = endpoint(m, d.id); !a.empty()) now[d.id] = {std::move(a), d.tls};
    endpoints_[m.id] = std::move(now);
}

std::string EnabledList::endpoint(const Manifest &m, const std::string &e) const {
    const EndpointDecl *d = m.endpoint(e);
    const auto p = endpoints_.find(m.id);
    if (!d || !(granted(m.id) & m.permissions & PermSockets) || p == endpoints_.end()) return {};
    const auto g = p->second.find(e);
    if (g == p->second.end() || g->second.tls != d->tls || (!d->address.empty() && g->second.address != d->address)) return {};
    return g->second.address;
}

std::optional<NetRule> EnabledList::endpointRule(const Manifest &m, const std::string &e) const {
    const std::string a = endpoint(m, e);
    if (a.empty()) return std::nullopt;
    const bool lan = a.rfind("lan:", 0) == 0;
    // The person's own address may turn out to be on their network whatever its name.
    NetRule r;
    std::string why;
    if (!parseNetRule((lan || m.endpoint(e)->address.empty() ? "lan:tcp://" : "tcp://") + a.substr(lan ? 4 : 0), r, why)) return std::nullopt;
    return r;
}

void EnabledList::setEndpoint(const Manifest &m, const std::string &e, const std::string &address) {
    const EndpointDecl *d = m.endpoint(e);
    if (!d || !d->address.empty() || !enabled(m.id)) return;
    if (address.empty()) endpoints_[m.id].erase(e);
    else endpoints_[m.id][e] = {address, d->tls};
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


std::string backgroundLine(const std::optional<BackgroundDecl> &b) {
    if (!b) return {};
    if (b->always) return "All the time while you're signed in, with no window open";
    const uint32_t n = b->everyMinutes;
    const std::string every = n == 60 ? "hour" : n % 60 == 0 ? std::to_string(n / 60) + " hours" : std::to_string(n) + " minutes";
    return "Every " + every + ", for 2 minutes at most, with no window open";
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
    case PermFeedsRead: return "Read what other plugins publish";
    case PermBackground: return "Run in the background";
    case PermSystemRead: return "See your system's state";
    case PermMediaRead: return "See what is playing";
    case PermCalendarRead: return "See your calendar";
    case PermSystemControl: return "Change system settings when you click";
    case PermAppsRead: return "See your apps";
    case PermAppsControl: return "Open apps and close windows when you click";
    case PermNotesRead: return "Read your notifications";
    case PermWindowsAnimate: return "Animate windows";
    case PermMenusRead: return "Show the app's menus";
    case PermMenusControl: return "Open the app's menus when you click";
    case PermSockets: return "Connect to these servers";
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
    case PermFeedsRead: return "Such as the weather. They aren't told that it reads them";
    case PermBackground: return "With no window open";
    case PermSystemRead: return "Volume and apps making sound, network and device names, battery, brightness";
    case PermMediaRead: return "Titles, artists, covers and what is next, in every player";
    case PermCalendarRead: return "The events of the calendars you subscribed to";
    case PermSystemControl: return "Volume, Wi-Fi, Bluetooth, power mode, brightness, playback: only as you click in it";
    case PermAppsRead: return "Every installed app, which are pinned, running or opened often";
    case PermAppsControl: return "The launcher and the menus of apps, windows and tray icons: only as you click in it";
    case PermNotesRead: return "Who sent them, what they say and their pictures";
    case PermWindowsAnimate: return "Draws them as they minimize and come back. It can't read what is in them";
    case PermMenusRead: return "Their names (File, Edit...), not what is in them";
    case PermSockets: return "Only those listed and those whose address you give it";
    case PermMenusControl: return "What is in the menu you open, which can name files, tabs and folders, and what you pick in it";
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
    case PermFeedsRead: return "input";
    case PermBackground: return "autorenew";
    case PermSystemRead: return "monitor_heart";
    case PermMediaRead: return "queue_music";
    case PermCalendarRead: return "calendar_month";
    case PermSystemControl: return "tune";
    case PermAppsRead: return "apps";
    case PermAppsControl: return "rocket_launch";
    case PermNotesRead: return "notifications";
    case PermWindowsAnimate: return "animation";
    case PermMenusRead: return "menu";
    case PermMenusControl: return "menu_open";
    case PermSockets: return "lan";
    default: return "help";
    }
}
}  // namespace stillwater::plugins
