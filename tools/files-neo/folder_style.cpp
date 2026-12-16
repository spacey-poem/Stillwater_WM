#include "folder_style.hpp"

#include "ui/kit/icon.hpp"

#include <sys/stat.h>
#include <sys/xattr.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace files::folder_style {
namespace {
namespace kit = stillwater::ui::kit;

constexpr char kColorAttr[] = "user.stillwater.folder.color";
constexpr char kSymbolAttr[] = "user.stillwater.folder.symbol";

std::string attr(const std::string &path, const char *name) {
    char buf[128];
    const ssize_t n = ::getxattr(path.c_str(), name, buf, sizeof buf);
    return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

// The attribute set, or removed when value is empty. false when the folder won't take it.
bool setAttr(const std::string &path, const char *name, const std::string &value) {
    if (value.empty()) return ::removexattr(path.c_str(), name) == 0 || errno == ENODATA;
    return ::setxattr(path.c_str(), name, value.data(), value.size(), 0) == 0;
}

// Only names the kit knows are kept or drawn: an attribute is never anything else
Style clean(Style s) {
    if (!kit::folderColor(s.color)) s.color.clear();
    bool known = false;
    for (const auto &sym : kit::folderSymbols()) known |= (s.symbol == sym.glyph);
    if (!known) s.symbol.clear();
    return s;
}

// ── The fallback file ──
std::string storePath() {
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    std::string base = (cfg && *cfg) ? cfg : std::string(std::getenv("HOME") ? std::getenv("HOME") : "") + "/.config";
    return base + "/stillwater/folder-styles.tsv";
}

struct Store {
    std::mutex mu;
    std::map<std::string, Style> byPath;
    struct timespec mtime {};
    bool loaded = false;
};
Store &store() {
    static Store s;
    return s;
}

// Under s.mu: the file read again if it changed since
void refresh(Store &s) {
    struct stat st{};
    const bool exists = ::stat(storePath().c_str(), &st) == 0;
    if (s.loaded && exists && st.st_mtim.tv_sec == s.mtime.tv_sec && st.st_mtim.tv_nsec == s.mtime.tv_nsec) return;
    if (s.loaded && !exists && s.byPath.empty()) return;
    s.loaded = true;
    s.byPath.clear();
    s.mtime = exists ? st.st_mtim : timespec{};
    std::ifstream in(storePath());
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string path;
        Style st2;
        if (!std::getline(ls, path, '\t')) continue;
        std::getline(ls, st2.color, '\t');
        std::getline(ls, st2.symbol, '\t');
        st2 = clean(st2);
        if (!path.empty() && !st2.empty()) s.byPath[path] = st2;
    }
}

bool save(Store &s, std::string *error) {
    const std::string path = storePath();
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto &[p, st] : s.byPath) out << p << '\t' << st.color << '\t' << st.symbol << '\n';
        if (!out) {
            if (error) *error = "Couldn’t write " + path;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "Couldn’t write " + path;
        return false;
    }
    struct stat st{};
    if (::stat(path.c_str(), &st) == 0) s.mtime = st.st_mtim;
    return true;
}

}  // namespace

Style read(const std::string &dir) {
    Style s = clean({attr(dir, kColorAttr), attr(dir, kSymbolAttr)});
    if (!s.empty()) return s;
    auto &st = store();
    std::lock_guard lk(st.mu);
    refresh(st);
    const auto it = st.byPath.find(dir);
    return it != st.byPath.end() ? it->second : Style{};
}

bool write(const std::string &dir, const Style &styleIn, std::string *error) {
    const Style style = clean(styleIn);
    auto &st = store();
    std::lock_guard lk(st.mu);
    refresh(st);
    const bool inFile = st.byPath.count(dir) > 0;
    if (setAttr(dir, kColorAttr, style.color) && setAttr(dir, kSymbolAttr, style.symbol)) {
        // On the folder now: an older entry in the file would only shadow nothing, drop it
        if (inFile) {
            st.byPath.erase(dir);
            save(st, nullptr);
        }
        return true;
    }
    // The folder won't take them (half-set ones are cleared so the two never disagree)
    setAttr(dir, kColorAttr, {});
    setAttr(dir, kSymbolAttr, {});
    if (style.empty()) st.byPath.erase(dir);
    else st.byPath[dir] = style;
    return save(st, error);
}

std::string iconFor(const std::string &baseIcon, const Style &style) {
    if (style.empty()) return baseIcon;
    return kit::folderIconName(baseIcon, style.color, style.symbol);
}

}  // namespace files::folder_style
