#include "file_ops.hpp"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

namespace files::ops {
namespace fs = std::filesystem;

namespace {

bool lexists(const std::string &p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0;
}

std::string trimmed(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string baseName(const std::string &p) { return fs::path(p).filename().string(); }

std::string pctDecode(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            out.push_back(char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

// <trash>/info/<name>.trashinfo for <trash>/files/<name>
std::string infoFileFor(const std::string &trashed) {
    const fs::path p(trashed);
    return (p.parent_path().parent_path() / "info" / (p.filename().string() + ".trashinfo")).string();
}

// The folder a relative Path= is relative to: $topdir for a drive's trash
std::string topdirOf(const std::string &trashed) {
    const fs::path trashDir = fs::path(trashed).parent_path().parent_path();  // .../.Trash-1000
    const std::string name = trashDir.filename().string();
    if (name.rfind(".Trash-", 0) == 0) return trashDir.parent_path().string();
    if (trashDir.parent_path().filename() == ".Trash") return trashDir.parent_path().parent_path().string();
    return "/";
}

std::string err(const std::string &what) { return what + ": " + std::strerror(errno); }

}  // namespace

std::string names(const std::vector<std::string> &paths) {
    if (paths.size() == 1) return "“" + baseName(paths[0]) + "”";
    return std::to_string(paths.size()) + " items";
}

std::string checkName(const std::string &dir, const std::string &raw, const std::string &except) {
    const std::string name = trimmed(raw);
    if (name.empty()) return "A name can’t be empty.";
    if (name.find('/') != std::string::npos) return "A name can’t contain “/”.";
    if (name == "." || name == "..") return "“" + name + "” is reserved.";
    if (name.size() > 255) return "That name is too long.";
    const std::string path = (dir == "/" ? "" : dir) + "/" + name;
    if (path != except && lexists(path)) return "“" + name + "” already exists here.";
    return {};
}

std::string freeName(const std::string &dir, const std::string &name, bool keepExt) {
    const std::string base = (dir == "/" ? "" : dir) + "/";
    if (!lexists(base + name)) return name;
    std::string stem = name, ext;
    if (keepExt) {
        const fs::path p(name);
        if (p.has_extension() && p.stem() != "") { stem = p.stem().string(); ext = p.extension().string(); }
    }
    for (int n = 2; n < 100000; ++n) {
        const std::string c = stem + " (" + std::to_string(n) + ")" + ext;
        if (!lexists(base + c)) return c;
    }
    return name;
}

std::string rename(const std::string &path, const std::string &raw, std::string *newPath) {
    const std::string name = trimmed(raw);
    const fs::path p(path);
    const std::string dir = p.parent_path().string();
    if (name == p.filename().string()) { if (newPath) *newPath = path; return {}; }
    if (std::string problem = checkName(dir, name, path); !problem.empty()) return problem;
    const std::string dest = (dir == "/" ? "" : dir) + "/" + name;
    // renameat2(RENAME_NOREPLACE) would close the race with checkName; link+unlink does not
    // work for folders, so a plain rename after the check, as the original does
    if (::rename(path.c_str(), dest.c_str()) != 0) return err("Couldn’t rename “" + p.filename().string() + "”");
    if (newPath) *newPath = dest;
    return {};
}

std::string makeFolder(const std::string &dir, const std::string &raw, std::string *made) {
    std::string name = trimmed(raw);
    if (name.empty()) name = "New folder";
    if (name.find('/') != std::string::npos) return "A name can’t contain “/”.";
    const std::string path = (dir == "/" ? "" : dir) + "/" + freeName(dir, name, false);
    if (::mkdir(path.c_str(), 0777) != 0) return err("Couldn’t make the folder “" + name + "”");
    if (made) *made = path;
    return {};
}

std::string homeTrash() {
    const char *x = std::getenv("XDG_DATA_HOME");
    if (x && *x == '/') return std::string(x) + "/Trash";
    const char *h = std::getenv("HOME");
    return std::string(h ? h : "") + "/.local/share/Trash";
}

std::string homeTrashFiles() { return homeTrash() + "/files"; }

bool isTrashFolder(const std::string &path) {
    const fs::path p = fs::path(path).lexically_normal();
    if (p.filename() != "files") return false;
    const fs::path trash = p.parent_path();
    const std::string tn = trash.filename().string();
    const bool named = trash.string() == homeTrash() || tn.rfind(".Trash-", 0) == 0 || trash.parent_path().filename() == ".Trash";
    struct stat st{};
    return named && ::stat((trash / "info").c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isTrashItem(const std::string &path) {
    return isTrashFolder(fs::path(path).parent_path().string());
}

bool trashInfo(const std::string &trashed, std::string *origin, std::string *deletedAt) {
    std::ifstream f(infoFileFor(trashed));
    if (!f) return false;
    std::string line, path, date;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("Path=", 0) == 0) path = pctDecode(line.substr(5));
        else if (line.rfind("DeletionDate=", 0) == 0) date = line.substr(13);
    }
    if (path.empty()) return false;
    if (path[0] != '/') {
        const std::string top = topdirOf(trashed);
        path = (top == "/" ? "" : top) + "/" + path;
    }
    if (origin) *origin = path;
    if (deletedAt) *deletedAt = date;
    return true;
}

std::string restore(const std::string &trashed, std::string *restoredTo) {
    std::string origin;
    if (!trashInfo(trashed, &origin)) return "Couldn’t restore “" + baseName(trashed) + "”: its original location isn’t recorded.";
    const fs::path target(origin);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    // Something took its name since: restored alongside it
    const std::string dir = target.parent_path().string();
    const std::string dest = lexists(origin) ? (dir == "/" ? "" : dir) + "/" + freeName(dir, target.filename().string()) : origin;
    if (::rename(trashed.c_str(), dest.c_str()) != 0) {
        if (errno == EXDEV) return "Couldn’t restore “" + baseName(trashed) + "”: its folder is on another drive now.";
        return err("Couldn’t restore “" + baseName(trashed) + "”");
    }
    ::unlink(infoFileFor(trashed).c_str());
    if (restoredTo) *restoredTo = dest;
    return {};
}

std::string deletePermanently(const std::string &path) {
    const bool trashed = isTrashItem(path);
    std::error_code ec;
    fs::remove_all(path, ec);  // a link is removed, not followed
    if (ec) return "Couldn’t delete “" + baseName(path) + "”: " + ec.message();
    if (trashed) ::unlink(infoFileFor(path).c_str());
    return {};
}

std::string emptyTrash() {
    const std::string root = homeTrash();
    bool ok = true;
    for (const char *sub : {"files", "info", "expunged"}) {
        std::error_code ec;
        fs::directory_iterator it(root + "/" + sub, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code rec;
            fs::remove_all(it->path(), rec);
            if (rec) ok = false;
        }
    }
    ::unlink((root + "/directorysizes").c_str());
    return ok ? std::string() : "Some items couldn’t be deleted.";
}

int trashCount() {
    int n = 0;
    std::error_code ec;
    fs::directory_iterator it(homeTrashFiles(), ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) ++n;
    return n;
}

std::string undoText(const UndoStep &step) {
    if (step.kind == UndoStep::Trash)
        return step.moves.size() == 1 ? "Undo trash" : "Undo trash of " + std::to_string(step.moves.size()) + " items";
    if (step.kind == UndoStep::Tidy) return "Undo tidy-up";
    if (step.kind == UndoStep::Replace) return "Undo the change";
    return "Undo rename";
}

std::string undo(const UndoStep &step) {
    std::vector<std::string> failed;
    for (const auto &[now, back] : step.moves) {
        if (step.kind == UndoStep::Replace) {
            // The old file over the new one; kept aside on another file system: copied back beside it first
            if (::rename(now.c_str(), back.c_str()) == 0) continue;
            std::error_code ec;
            const std::string tmp = back + ".swundo";
            fs::copy_file(now, tmp, fs::copy_options::overwrite_existing, ec);
            if (ec || ::rename(tmp.c_str(), back.c_str()) != 0) { ::unlink(tmp.c_str()); failed.push_back(back); continue; }
            fs::remove(now, ec);
            continue;
        }
        if (lexists(back) || ::rename(now.c_str(), back.c_str()) != 0) { failed.push_back(back); continue; }
        if (step.kind == UndoStep::Trash) ::unlink(infoFileFor(now).c_str());
    }
    for (auto it = step.made.rbegin(); it != step.made.rend(); ++it) ::rmdir(it->c_str());  // only when empty
    return failed.empty() ? std::string() : "Couldn’t put back " + names(failed) + ".";
}

std::string tidy(const std::string &dir, const std::vector<std::pair<std::string, std::string>> &moves, UndoStep *step) {
    *step = {UndoStep::Tidy, {}, {}};
    std::vector<std::string> failed;
    const std::string base = dir == "/" ? "" : dir;
    for (const auto &[file, folder] : moves) {
        struct stat st{};
        if (folder.empty() || folder.find('/') != std::string::npos || folder == "." || folder == ".." ||
            ::lstat(file.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || std::filesystem::path(file).parent_path() != std::filesystem::path(dir)) {
            failed.push_back(file);
            continue;
        }
        const std::string into = base + "/" + folder;
        struct stat ds{};
        if (::lstat(into.c_str(), &ds) != 0) {
            if (::mkdir(into.c_str(), 0755) != 0) { failed.push_back(file); continue; }
            step->made.push_back(into);
        } else if (!S_ISDIR(ds.st_mode)) {
            failed.push_back(file);  // a file of that name, not a folder
            continue;
        }
        const std::string dest = into + "/" + freeName(into, std::filesystem::path(file).filename().string());
        if (lexists(dest) || ::rename(file.c_str(), dest.c_str()) != 0) { failed.push_back(file); continue; }
        step->moves.emplace_back(dest, file);
    }
    return failed.empty() ? std::string() : "Couldn’t move " + names(failed) + ".";
}

}  // namespace files::ops
