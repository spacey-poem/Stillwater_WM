#include "picker.hpp"
#include "util/account.hpp"
#include "file_mime.hpp"

#include <cctype>
#include <sys/stat.h>
#include <cstdlib>
#include <fnmatch.h>
#include <sstream>

namespace files::picker {
namespace {

std::string esc(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

std::string unesc(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 == s.size()) { out += s[i]; continue; }
        const char n = s[++i];
        out += n == 't' ? '\t' : n == 'n' ? '\n' : n;
    }
    return out;
}

void line(std::string &out, std::initializer_list<std::string> fields) {
    bool first = true;
    for (const auto &f : fields) {
        if (!first) out += '\t';
        out += esc(f);
        first = false;
    }
    out += '\n';
}

std::vector<std::string> fields(const std::string &l) {
    std::vector<std::string> out;
    size_t at = 0;
    while (true) {
        const size_t tab = l.find('\t', at);
        out.push_back(unesc(l.substr(at, tab == std::string::npos ? std::string::npos : tab - at)));
        if (tab == std::string::npos) break;
        at = tab + 1;
    }
    return out;
}

int toInt(const std::string &s, int fallback) {
    char *end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    return end && end != s.c_str() && !*end ? int(v) : fallback;
}

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string Request::serialize() const {
    std::string out;
    line(out, {"mode", mode});
    line(out, {"title", title});
    line(out, {"accept", acceptLabel});
    line(out, {"multiple", multiple ? "1" : "0"});
    line(out, {"directory", directory ? "1" : "0"});
    for (const auto &f : filters) {
        line(out, {"filter", f.name});
        for (const auto &r : f.rules) line(out, {"rule", std::to_string(r.type), r.pattern});
    }
    line(out, {"current", std::to_string(currentFilter)});
    for (const auto &c : choices) {
        line(out, {"choice", c.id, c.label, c.value});
        for (const auto &o : c.options) line(out, {"option", o.id, o.label});
    }
    line(out, {"name", currentName});
    line(out, {"folder", folder});
    for (const auto &n : saveNames) line(out, {"save", n});
    line(out, {"parent", parent});
    return out;
}

bool Request::parse(const std::string &text, Request *out) {
    Request r;
    std::istringstream in(text);
    std::string l;
    bool any = false;
    while (std::getline(in, l)) {
        if (l.empty()) continue;
        const auto f = fields(l);
        const std::string &k = f[0];
        auto at = [&](size_t i) -> std::string { return i < f.size() ? f[i] : std::string(); };
        any = true;
        if (k == "mode") r.mode = at(1);
        else if (k == "title") r.title = at(1);
        else if (k == "accept") r.acceptLabel = at(1);
        else if (k == "multiple") r.multiple = at(1) == "1";
        else if (k == "directory") r.directory = at(1) == "1";
        else if (k == "filter") r.filters.push_back({at(1), {}});
        else if (k == "rule" && !r.filters.empty()) r.filters.back().rules.push_back({uint32_t(toInt(at(1), 0)), at(2)});
        else if (k == "current") r.currentFilter = toInt(at(1), -1);
        else if (k == "choice") r.choices.push_back({at(1), at(2), {}, at(3)});
        else if (k == "option" && !r.choices.empty()) r.choices.back().options.push_back({at(1), at(2)});
        else if (k == "name") r.currentName = at(1);
        else if (k == "folder") r.folder = at(1);
        else if (k == "save") r.saveNames.push_back(at(1));
        else if (k == "parent") r.parent = at(1);
    }
    if (!any || (r.mode != "open" && r.mode != "save" && r.mode != "folder")) return false;
    if (r.currentFilter >= int(r.filters.size())) r.currentFilter = r.filters.empty() ? -1 : 0;
    *out = std::move(r);
    return true;
}

std::string Result::serialize() const {
    std::string out;
    line(out, {accepted ? "accept" : "cancel"});
    for (const auto &p : paths) line(out, {"path", p});
    line(out, {"filter", std::to_string(filter)});
    for (const auto &[id, value] : choices) line(out, {"choice", id, value});
    line(out, {"end"});  // a window that died mid-write leaves no "end": not an answer
    return out;
}

bool Result::parse(const std::string &text, Result *out) {
    Result r;
    std::istringstream in(text);
    std::string l;
    bool head = false, end = false;
    while (std::getline(in, l)) {
        if (l.empty()) continue;
        const auto f = fields(l);
        auto at = [&](size_t i) -> std::string { return i < f.size() ? f[i] : std::string(); };
        if (f[0] == "accept" || f[0] == "cancel") { head = true; r.accepted = f[0] == "accept"; }
        else if (f[0] == "path") r.paths.push_back(at(1));
        else if (f[0] == "filter") r.filter = toInt(at(1), -1);
        else if (f[0] == "choice") r.choices.emplace_back(at(1), at(2));
        else if (f[0] == "end") end = true;
    }
    if (!head || !end) return false;
    *out = std::move(r);
    return true;
}

bool globMatch(const std::string &pattern, const std::string &name) {
    return fnmatch(lower(pattern).c_str(), lower(name).c_str(), FNM_PERIOD) == 0;
}

bool matches(const Filter &f, const std::string &name, const std::string &mime) {
    if (f.rules.empty()) return true;
    for (const auto &r : f.rules) {
        if (r.type == 0) {
            if (globMatch(r.pattern, name)) return true;
        } else if (!mime.empty()) {
            if (r.pattern == "*/*" || r.pattern == "*") return true;
            if (r.pattern.size() > 2 && r.pattern.compare(r.pattern.size() - 2, 2, "/*") == 0) {
                if (mime.rfind(r.pattern.substr(0, r.pattern.size() - 1), 0) == 0) return true;
            } else if (mime::inherits(mime, r.pattern)) {
                return true;
            }
        }
    }
    return false;
}

std::string plainExtension(const Filter &f) {
    for (const auto &r : f.rules) {
        if (r.type != 0 || r.pattern.size() < 3 || r.pattern.compare(0, 2, "*.") != 0) continue;
        if (r.pattern.find_first_of("*?[", 2) != std::string::npos) continue;
        return r.pattern.substr(1);
    }
    return {};
}

std::string label(const std::string &text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '_') { out += text[i]; continue; }
        if (i + 1 < text.size() && text[i + 1] == '_') { out += '_'; ++i; }
    }
    return out;
}

std::string trashFolder() {
    const std::string base = stillwater::account::dataHome() + "/Trash";
    for (const std::string &d : {base, base + "/files", base + "/info"}) ::mkdir(d.c_str(), 0700);
    return base + "/files";
}

std::string pathFromUri(const std::string &uri) {
    std::string rest;
    if (uri.rfind("trash:", 0) == 0) {
        // trash:///, trash:///sub/dir (gio open's and xdg-open's): the trash's files folder,
        // the one Files' Trash place shows
        rest = uri.substr(6);
        while (rest.size() > 1 && rest.compare(0, 2, "//") == 0) rest.erase(0, 1);
        if (rest.empty() || rest[0] != '/') rest.insert(0, "/");
        rest = trashFolder() + (rest == "/" ? std::string() : rest);
    } else {
        if (uri.rfind("file://", 0) != 0) return {};
        rest = uri.substr(7);
        const size_t slash = rest.find('/');  // file://host/path: the host is this machine's
        if (slash == std::string::npos) return {};
        rest = rest.substr(slash);
    }
    std::string out;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '%' && i + 2 < rest.size() && std::isxdigit(static_cast<unsigned char>(rest[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(rest[i + 2]))) {
            out += char(std::strtol(rest.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else if (rest[i] == '?' || rest[i] == '#') {
            break;
        } else {
            out += rest[i];
        }
    }
    return out;
}

std::string uriFromPath(const std::string &path) {
    static const char *hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

}  // namespace files::picker
