// A desktop snapshot (services/desktop_files.hpp) as one JSON line: the account agent scans its
// own desktop and shelf, as that account, and sends the result (DESKTOP <base64 of this>) to the
// plugin, which can't read that home (docs/updates.md, phase 7). Header only: both sides.
#pragma once

#include "services/desktop_files.hpp"
#include "util/json.hpp"

#include <cstdio>
#include <string>

namespace stillwater::deskwire {

inline void str(std::string &o, const char *key, const std::string &v, bool comma = true) {
    o += '"';
    o += key;
    o += "\":\"";
    for (unsigned char c : v) {
        if (c == '"' || c == '\\') o += '\\', o += char(c);
        else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else o += char(c);
    }
    o += comma ? "\"," : "\"";
}
inline void num(std::string &o, const char *key, int64_t v) { o += '"' + std::string(key) + "\":" + std::to_string(v) + ','; }
inline void flag(std::string &o, const char *key, bool v) { o += '"' + std::string(key) + "\":" + (v ? "true," : "false,"); }

inline std::string encode(const svc::DesktopSnapshot &s) {
    std::string o = "{";
    str(o, "folder", s.folder);
    o += "\"icons\":[";
    for (size_t i = 0; i < s.icons.size(); ++i) {
        const auto &e = s.icons[i];
        o += i ? ",{" : "{";
        str(o, "path", e.path), str(o, "name", e.name), str(o, "icon", e.icon), str(o, "kind", e.kind), str(o, "target", e.target),
            str(o, "mime", e.mime), num(o, "mtime", e.mtime), num(o, "size", e.size), flag(o, "thumbable", e.thumbable);
        o.back() = '}';
    }
    o += "],\"shelf\":[";
    for (size_t i = 0; i < s.shelf.size(); ++i) {
        const auto &e = s.shelf[i];
        o += i ? ",{" : "{";
        str(o, "path", e.path), str(o, "appId", e.appId), num(o, "added", e.added), str(o, "name", e.name), str(o, "comment", e.comment),
            str(o, "icon", e.icon), flag(o, "exists", e.exists), flag(o, "isDir", e.isDir), str(o, "mime", e.mime), num(o, "mtime", e.mtime),
            num(o, "size", e.size), flag(o, "thumbable", e.thumbable);
        o.back() = '}';
    }
    return o + "]}";
}

inline bool decode(const std::string &text, svc::DesktopSnapshot &s) {
    const json::Value v = json::parse(text);
    if (!v.isObject()) return false;
    auto b = [](const json::Value &x, const char *k) {
        const json::Value *f = x.get(k);
        return f && f->b;
    };
    s = {};
    s.folder = v.str("folder");
    if (const json::Value *a = v.get("icons"); a && a->isArray())
        for (const auto &x : a->a) {
            svc::DesktopEntry e;
            e.path = x.str("path"), e.name = x.str("name"), e.icon = x.str("icon"), e.kind = x.str("kind"), e.target = x.str("target");
            e.mime = x.str("mime"), e.mtime = int64_t(x.num("mtime")), e.size = int64_t(x.num("size")), e.thumbable = b(x, "thumbable");
            s.icons.push_back(std::move(e));
        }
    if (const json::Value *a = v.get("shelf"); a && a->isArray())
        for (const auto &x : a->a) {
            svc::ShelfEntry e;
            e.path = x.str("path"), e.appId = x.str("appId"), e.added = int64_t(x.num("added")), e.name = x.str("name");
            e.comment = x.str("comment"), e.icon = x.str("icon"), e.exists = b(x, "exists"), e.isDir = b(x, "isDir");
            e.mime = x.str("mime"), e.mtime = int64_t(x.num("mtime")), e.size = int64_t(x.num("size")), e.thumbable = b(x, "thumbable");
            s.shelf.push_back(std::move(e));
        }
    return true;
}

}  // namespace stillwater::deskwire
