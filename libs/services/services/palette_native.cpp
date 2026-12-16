#include "services/palette_native.hpp"

#include <cctype>

namespace stillwater::svc {

std::string paletteEnc(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' || c == '!' || c == '*' || c == '\'' || c == '(' || c == ')')
            o += char(c);
        else
            o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

namespace {
std::string entry(const NativeEntry &e) {
    return paletteEnc(e.id) + ',' + paletteEnc(e.text) + ',' + paletteEnc(e.desc) + ',' + paletteEnc(e.icon) + ',' + paletteEnc(e.action) + ',' +
           (e.compact ? "1" : "0");
}
std::string nested(const std::map<std::string, std::vector<NativeEntry>> &table) {
    std::string o;
    for (const auto &[parent, list] : table) {
        if (list.empty()) continue;
        if (!o.empty()) o += ';';
        o += paletteEnc(parent) + '=';
        for (size_t i = 0; i < list.size(); ++i) o += (i ? "/" : "") + entry(list[i]);
    }
    return o.empty() ? "-" : o;
}
}  // namespace

std::string paletteProviderLine(const std::string &pid, const std::string &group, const NativeRows &rows) {
    std::string items;
    for (const NativeEntry &e : rows.items) items += (items.empty() ? "" : ";") + entry(e);
    return "provider " + paletteEnc(pid) + ' ' + paletteEnc(group) + ' ' + (items.empty() ? "-" : items) + ' ' + nested(rows.ctx) + ' ' +
           nested(rows.children);
}

}  // namespace stillwater::svc
