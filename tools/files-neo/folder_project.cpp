// folder_project.hpp: a folder's build files and its git repository.
#include "folder_project.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <sys/stat.h>
#include <unistd.h>

namespace files::project {
namespace fs = std::filesystem;
namespace {

bool exists(const std::string &p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0;
}

bool isDir(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string readHead(const std::string &p, size_t max = 256 * 1024) {
    std::ifstream f(p, std::ios::binary);
    std::string s(max, '\0');
    f.read(s.data(), std::streamsize(max));
    s.resize(size_t(std::max<std::streamsize>(0, f.gcount())));
    return s;
}

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// A shell word, quoted only when it needs to be
std::string word(const std::string &s) {
    bool plain = !s.empty();
    for (char c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || std::strchr("-_./:=+@%", c))) plain = false;
    if (plain) return s;
    std::string out = "'";
    for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

// package.json's "scripts" names, in order (a small reader: strings and nesting, no more)
std::vector<std::string> npmScripts(const std::string &json) {
    std::vector<std::string> out;
    const size_t k = json.find("\"scripts\"");
    if (k == std::string::npos) return out;
    size_t i = json.find('{', k);
    if (i == std::string::npos) return out;
    int depth = 0;
    bool wantKey = true;
    for (++i, depth = 1; i < json.size() && depth > 0; ++i) {
        const char c = json[i];
        if (c == '"') {
            std::string s;
            for (++i; i < json.size() && json[i] != '"'; ++i) {
                if (json[i] == '\\' && i + 1 < json.size()) ++i;
                s += json[i];
            }
            if (depth == 1 && wantKey) { out.push_back(s); wantKey = false; }
        } else if (c == ':') {
            wantKey = false;
        } else if (c == ',') {
            if (depth == 1) wantKey = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return out;
}

// A Makefile's own targets at the start of a line ("all:", "test:"), not patterns or specials
std::vector<std::string> makeTargets(const std::string &mk) {
    std::vector<std::string> out;
    std::istringstream in(mk);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '\t' || line[0] == '#' || line[0] == '.' || line[0] == ' ') continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) continue;
        if (colon + 1 < line.size() && line[colon + 1] == '=') continue;  // a := variable
        const std::string name = trim(line.substr(0, colon));
        if (name.empty() || name.find_first_of(" $%=/\\") != std::string::npos) continue;
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    }
    return out;
}

// The repository a folder is in: its .git (a folder, or a file for a worktree/submodule)
std::string findGitDir(const std::string &dir, std::string *top) {
    std::string d = dir;
    for (int up = 0; up < 64; ++up) {
        const std::string g = d + "/.git";
        if (isDir(g)) { *top = d; return g; }
        if (exists(g)) {
            // "gitdir: <path>"
            std::string s = trim(readHead(g, 4096));
            if (s.rfind("gitdir:", 0) == 0) {
                std::string p = trim(s.substr(7));
                if (!p.empty() && p[0] != '/') p = d + "/" + p;
                *top = d;
                return p;
            }
        }
        const size_t sl = d.rfind('/');
        if (sl == std::string::npos || d == "/") break;
        d = sl == 0 ? "/" : d.substr(0, sl);
        if (d == "/") {
            if (isDir("/.git")) { *top = "/"; return "/.git"; }
            break;
        }
    }
    return {};
}

}  // namespace

std::string untrustedConfig(const std::string &gitDir) {
    // The repository's own config files: its config, a worktree's, and the common dir's
    std::vector<std::string> files = {gitDir + "/config", gitDir + "/config.worktree"};
    const std::string common = trim(readHead(gitDir + "/commondir", 4096));
    if (!common.empty()) {
        const std::string c = common[0] == '/' ? common : gitDir + "/" + common;
        files.push_back(c + "/config");
        files.push_back(c + "/config.worktree");
    }
    for (const auto &f : files) {
        std::istringstream in(readHead(f));
        std::string line, section;
        while (std::getline(in, line)) {
            const std::string t = lower(trim(line));
            if (t.empty() || t[0] == '#' || t[0] == ';') continue;
            if (t[0] == '[') {
                section = t;
                if (t.rfind("[filter", 0) == 0) return "It sets up a file filter (a program git would run).";
                if (t.rfind("[include", 0) == 0) return "It includes other settings files.";
                continue;
            }
            const std::string key = trim(t.substr(0, t.find('=')));
            if (section.rfind("[core", 0) == 0 && key == "fsmonitor") {
                const std::string v = trim(t.substr(t.find('=') == std::string::npos ? t.size() : t.find('=') + 1));
                if (v != "false" && v != "true" && v != "0" && v != "1" && v != "no" && v != "yes")
                    return "It names a file-watching program (core.fsmonitor).";
            }
        }
    }
    return {};
}

Info read(const std::string &dir, const Runner &run, bool withGit) {
    Info info;
    auto has = [&](const char *name) { return exists(dir + "/" + name); };
    auto add = [&](const std::string &label, const std::string &from, std::string command = {}) {
        if (info.commands.size() >= 10) return;
        for (const auto &c : info.commands) if (c.label == label) return;
        info.commands.push_back({label, command.empty() ? label : command, from});
    };

    // ── What builds it ──
    for (const char *s : {"build.sh", "install.sh", "run.sh", "test.sh"}) {
        const std::string p = dir + "/" + s;
        if (exists(p) && ::access(p.c_str(), X_OK) == 0) add(std::string("./") + s, s);
    }
    if (has("CMakeLists.txt")) {
        info.kinds.push_back("CMake");
        if (isDir(dir + "/build")) add("cmake --build build", "CMakeLists.txt");
        else add("cmake -S . -B build && cmake --build build", "CMakeLists.txt");
    }
    if (has("meson.build")) {
        info.kinds.push_back("Meson");
        if (isDir(dir + "/build")) add("meson compile -C build", "meson.build");
        else add("meson setup build && meson compile -C build", "meson.build");
    }
    if (has("Cargo.toml")) {
        info.kinds.push_back("Cargo");
        add("cargo build", "Cargo.toml");
        add("cargo test", "Cargo.toml");
        add("cargo run", "Cargo.toml");
    }
    if (has("package.json")) {
        info.kinds.push_back("npm");
        const std::string pm = has("pnpm-lock.yaml") ? "pnpm" : has("yarn.lock") ? "yarn" : has("bun.lockb") || has("bun.lock") ? "bun" : "npm";
        if (!isDir(dir + "/node_modules")) add(pm + " install", "package.json");
        int n = 0;
        for (const auto &s : npmScripts(readHead(dir + "/package.json"))) {
            if (++n > 5) break;
            add(pm + " run " + word(s), "package.json");
        }
    }
    if (has("go.mod")) {
        info.kinds.push_back("Go");
        add("go build ./...", "go.mod");
        add("go test ./...", "go.mod");
    }
    if (has("pyproject.toml") || has("setup.py") || has("requirements.txt")) {
        info.kinds.push_back("Python");
        if (has("requirements.txt")) add("pip install -r requirements.txt", "requirements.txt");
        if (isDir(dir + "/tests") || isDir(dir + "/test")) add("python -m pytest", has("pyproject.toml") ? "pyproject.toml" : "tests/");
    }
    for (const char *mk : {"Makefile", "makefile", "GNUmakefile"}) {
        if (!has(mk)) continue;
        if (std::find(info.kinds.begin(), info.kinds.end(), "CMake") == info.kinds.end()) info.kinds.push_back("Make");
        add("make", mk);
        int n = 0;
        for (const auto &t : makeTargets(readHead(dir + "/" + mk))) {
            if (t == "all" || ++n > 4) continue;
            add("make " + word(t), mk);
        }
        break;
    }

    // ── The repository ──
    std::string top;
    const std::string gitDir = findGitDir(dir, &top);
    if (gitDir.empty()) return info;
    info.git.repo = true;
    info.git.top = top;
    info.kinds.insert(info.kinds.begin(), "Git repository");
    add("git status", "git");
    add("git pull", "git");
    add("git log --oneline -20", "git");
    // The branch from HEAD itself, before (or without) asking git
    {
        const std::string head = trim(readHead(gitDir + "/HEAD", 4096));
        if (head.rfind("ref: refs/heads/", 0) == 0) info.git.branch = head.substr(16);
        else if (head.size() >= 7) info.git.head = head.substr(0, 7);
    }
    if (!withGit || !run) return info;
    info.git.why = untrustedConfig(gitDir);
    if (!info.git.why.empty()) {
        info.git.trusted = false;
        return info;
    }

    // git with nothing of its own started: no fsmonitor, no hooks, no optional locks
    const std::vector<std::string> git = {"git", "--no-optional-locks", "-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null",
                                          "-c", "core.untrackedCache=false", "-C", dir};
    std::string out;
    auto argv = git;
    for (const char *a : {"status", "--porcelain=v2", "--branch", "-z", "--untracked-files=normal"}) argv.push_back(a);
    if (run(argv, &out) != 0) {
        info.git.error = true;
        return info;
    }
    // NUL-separated records; a rename ("2 ...") is followed by its original path as one more record
    size_t i = 0;
    bool skipNext = false;
    while (i < out.size()) {
        size_t e = out.find('\0', i);
        if (e == std::string::npos) e = out.size();
        const std::string rec = out.substr(i, e - i);
        i = e + 1;
        if (skipNext) { skipNext = false; continue; }
        if (rec.rfind("# branch.head ", 0) == 0) {
            const std::string b = rec.substr(14);
            info.git.branch = b == "(detached)" ? "" : b;
        } else if (rec.rfind("# branch.oid ", 0) == 0) {
            info.git.head = rec.substr(13, 7);
        } else if (rec.rfind("# branch.upstream ", 0) == 0) {
            info.git.upstream = rec.substr(18);
        } else if (rec.rfind("# branch.ab ", 0) == 0) {
            int a = 0, b = 0;  // "+A -B"
            if (std::sscanf(rec.c_str() + 12, "+%d -%d", &a, &b) == 2) {
                info.git.ahead = a;
                info.git.behind = b;
            }
        } else if (rec.size() > 2 && (rec[0] == '1' || rec[0] == '2' || rec[0] == 'u')) {
            // "1 XY sub mH mI mW hH hI path"; "2 XY ... Xscore path" (then the old path); "u XY ... path"
            const std::string xy = rec.substr(2, 2);
            int fields = rec[0] == '1' ? 8 : rec[0] == '2' ? 9 : 10;
            size_t p = 0;
            for (int f = 0; f < fields && p != std::string::npos; ++f) p = rec.find(' ', p + 1);
            const std::string path = p == std::string::npos ? std::string() : rec.substr(p + 1);
            if (rec[0] == '2') skipNext = true;
            Change c;
            c.path = path;
            if (rec[0] == 'u') c.code = "U";
            else {
                const char x = xy[0], y = xy[1];
                const char k = y != '.' ? y : x;
                c.code = std::string(1, k == 'C' ? 'A' : k);
                c.staged = x != '.';
            }
            ++info.git.changed;
            if (info.git.changes.size() < 50) info.git.changes.push_back(std::move(c));
        } else if (rec.size() > 2 && rec[0] == '?') {
            ++info.git.changed;
            ++info.git.untracked;
            if (info.git.changes.size() < 50) info.git.changes.push_back({"??", rec.substr(2), false});
        }
    }
    // The last commit
    argv = git;
    for (const char *a : {"log", "-1", "--format=%s%x00%cr%x00%an%x00%ct"}) argv.push_back(a);
    out.clear();
    if (run(argv, &out) == 0) {
        std::vector<std::string> parts;
        size_t s = 0;
        while (s <= out.size()) {
            const size_t e = out.find('\0', s);
            parts.push_back(trim(out.substr(s, e == std::string::npos ? std::string::npos : e - s)));
            if (e == std::string::npos) break;
            s = e + 1;
        }
        if (parts.size() >= 4) {
            info.git.lastSubject = parts[0];
            info.git.lastWhen = parts[1];
            info.git.lastAuthor = parts[2];
            info.git.lastTime = std::atoll(parts[3].c_str());
        }
    }
    return info;
}

}  // namespace files::project
