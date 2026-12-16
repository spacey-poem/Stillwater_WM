#include "archives.hpp"
#include "digest.hpp"
#include "fsguard.hpp"
#include "spawn.hpp"
#include "util/json.hpp"

#include <libsecret/secret.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace files {
namespace fs = std::filesystem;

namespace {

constexpr const char *kSecretKey = "files/archive-passwords";
constexpr size_t kMaxTried = 16;                 // other archives' passwords tried, newest first
constexpr int64_t kIdleCloseMs = 3 * 60 * 1000;  // an archive no window shows closes after this

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string env(const char *k) { const char *v = std::getenv(k); return v ? v : ""; }
std::string home() { return env("HOME"); }
std::string cacheHome() { const std::string x = env("XDG_CACHE_HOME"); return !x.empty() && x[0] == '/' ? x : home() + "/.cache"; }
std::string stateHome() { const std::string x = env("XDG_STATE_HOME"); return !x.empty() && x[0] == '/' ? x : home() + "/.local/state"; }
std::string cacheDirFor(const std::string &id) { return cacheHome() + "/myshell/archives/" + id; }
std::string logFor(const std::string &id) {
    const std::string dir = stateHome() + "/myshell/archives";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir + "/" + id + ".log";
}
std::string nameOf(const std::string &p) { return fs::path(p).filename().string(); }
bool inside(const std::string &path, const std::string &dir) {
    return path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/');
}
std::string program() {
    char exe[4096];
    const ssize_t n = ::readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n > 0) {  // beside files-neo (a build tree, or /usr/local/bin), else PATH
        exe[n] = 0;
        const std::string beside = fs::path(exe).parent_path().string() + "/myshell-archive";
        if (::access(beside.c_str(), X_OK) == 0) return beside;
    }
    return findExecutable("myshell-archive");
}

// The shell's keyring schema (the MyShell repo's core/secretstore.cpp): values are base64
const SecretSchema *schema() {
    static const SecretSchema s = {
        "org.myshell.Secret", SECRET_SCHEMA_NONE,
        {{"key", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
        0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    return &s;
}
std::string secretLookup(const char *key) {
    GError *error = nullptr;
    gchar *secret = secret_password_lookup_sync(schema(), nullptr, &error, "key", key, nullptr);
    if (error) { std::fprintf(stderr, "files-neo: keyring lookup failed: %s\n", error->message); g_error_free(error); }
    if (!secret) return {};
    gsize len = 0;
    guchar *raw = g_base64_decode(secret, &len);
    std::string out(reinterpret_cast<const char *>(raw), len);
    g_free(raw);
    secret_password_free(secret);
    return out;
}
void secretStore(const char *key, const std::string &value, const char *label) {
    gchar *b64 = g_base64_encode(reinterpret_cast<const guchar *>(value.data()), value.size());
    GError *error = nullptr;
    secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, label, b64, nullptr, &error, "key", key, nullptr);
    if (error) { std::fprintf(stderr, "files-neo: keyring store failed: %s\n", error->message); g_error_free(error); }
    std::memset(b64, 0, std::strlen(b64));
    g_free(b64);
}

void wipe(std::string &s) { std::fill(s.begin(), s.end(), '\0'); s.clear(); }

}  // namespace

struct Archives::Shared {
    std::function<void()> wake;
    std::mutex mu;
    std::vector<Result> results;
    std::set<std::string> opening;
    // passwords: by display path -> {password, used}
    struct Saved { std::string password; int64_t used = 0; };
    std::map<std::string, Saved> passwords;
    bool loaded = false;
    std::mutex loadMu;  // held while reading the keyring (it may wait on an unlock prompt)

    void post(Result r) {
        { std::lock_guard l(mu); results.push_back(std::move(r)); }
        if (wake) wake();
    }
    void ensureLoaded() {
        std::lock_guard ll(loadMu);
        { std::lock_guard l(mu); if (loaded) return; }
        std::string json = secretLookup(kSecretKey);
        std::map<std::string, Saved> got;
        const auto v = stillwater::json::parse(json);
        if (const auto *list = v.get("archives"); list && list->isArray()) {
            for (const auto &o : list->a) {
                const std::string path = o.str("path");
                if (!path.empty()) got[path] = {o.str("password"), int64_t(o.num("used"))};
            }
        }
        wipe(json);
        std::lock_guard l(mu);
        for (auto &[k, s] : got) if (!passwords.count(k)) passwords[k] = s;
        loaded = true;
    }
    // On a thread of its own: the keyring may take a moment
    void save() {
        stillwater::json::Value root;
        root.kind = stillwater::json::Value::Object;
        stillwater::json::Value list;
        list.kind = stillwater::json::Value::Array;
        {
            std::lock_guard l(mu);
            for (const auto &[path, s] : passwords) {
                stillwater::json::Value o;
                o.kind = stillwater::json::Value::Object;
                stillwater::json::Value pv, pw, used;
                pv.kind = pw.kind = stillwater::json::Value::String;
                pv.s = path;
                pw.s = s.password;
                used.kind = stillwater::json::Value::Number;
                used.n = double(s.used);
                o.o = {{"path", pv}, {"password", pw}, {"used", used}};
                list.a.push_back(std::move(o));
            }
        }
        root.o = {{"archives", list}};
        std::thread([json = stillwater::json::dump(root)]() mutable {
            secretStore(kSecretKey, json, "Files: archive passwords");
            wipe(json);
        }).detach();
    }
};

// ── Paths ──

bool Archives::isArchive(const std::string &path) {
    static const char *const suffixes[] = {".zip", ".7z", ".rar", ".tar", ".tgz", ".tbz", ".tbz2", ".txz", ".tzst",
                                           ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz", ".tar.lzma",
                                           ".iso", ".cbz", ".cbr", ".cb7", ".cbt", ".7z.001", ".zip.001", ".tar.001"};
    std::string name = nameOf(path);
    for (auto &c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char *s : suffixes) {
        const size_t sl = std::strlen(s);
        if (name.size() > sl && name.compare(name.size() - sl, sl, s) == 0) return true;
    }
    return false;
}

std::string Archives::stem(const std::string &archive) {
    std::string name = nameOf(archive);
    std::string lname = name;
    for (auto &c : lname) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char *s : {".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lzma", ".tar.lz", ".7z.001", ".zip.001", ".tar.001"}) {
        const size_t sl = std::strlen(s);
        if (lname.size() > sl && lname.compare(lname.size() - sl, sl, s) == 0) return name.substr(0, name.size() - sl);
    }
    const size_t dot = name.rfind('.');
    return dot != std::string::npos && dot > 0 ? name.substr(0, dot) : name;
}

bool Archives::available() {
    return !program().empty() && (!findExecutable("7z").empty() || !findExecutable("7zz").empty() || !findExecutable("7za").empty());
}

std::string Archives::mountBase() {
    std::string runtime = env("XDG_RUNTIME_DIR");
    if (runtime.empty()) runtime = "/tmp/myshell-" + std::to_string(::getuid());
    return runtime + "/myshell-archive";
}

std::string Archives::idFor(const std::string &archive) {
    // The original's: the first 16 hex digits of the SHA-1 of the absolute path
    const std::string abs = fs::absolute(archive).lexically_normal().string();
    const auto md = digest::sha1(abs);
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 8; ++i) { out.push_back(hex[md[i] >> 4]); out.push_back(hex[md[i] & 15]); }
    return out;
}

std::string Archives::rootOf(const std::string &archive) {
    return mountBase() + "/" + idFor(archive) + "/" + nameOf(archive);
}

std::string Archives::rootFor(const std::string &path) {
    const std::string base = mountBase() + "/";
    if (path.compare(0, base.size(), base) != 0) return {};
    // <base>/<id>/<name>[/...]
    const size_t idEnd = path.find('/', base.size());
    if (idEnd == std::string::npos) return {};
    const size_t nameEnd = path.find('/', idEnd + 1);
    const std::string root = nameEnd == std::string::npos ? path : path.substr(0, nameEnd);
    return root.size() > idEnd + 1 ? root : std::string();
}

std::string Archives::sourceFor(const std::string &path) {
    const std::string root = rootFor(path);
    if (root.empty()) return {};
    std::ifstream f(root.substr(0, root.rfind('/')) + "/source");
    std::string s;
    std::getline(f, s);
    return s;
}

std::string Archives::displayPath(const std::string &path) {
    const std::string root = rootFor(path);
    const std::string source = root.empty() ? std::string() : sourceFor(root);
    if (source.empty()) return path;
    return displayPath(source) + path.substr(root.size());  // an archive in an archive reads through both
}

bool Archives::split(const std::string &path, std::string *archive, std::string *inner) {
    if (path.empty() || path[0] != '/') return false;
    // By name first: only a part named like an archive is asked whether it's a file (bounded)
    std::string prefix;
    size_t pos = 1;
    while (pos <= path.size()) {
        const size_t e = path.find('/', pos);
        const std::string part = path.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = e == std::string::npos ? path.size() + 1 : e + 1;
        if (part.empty()) continue;
        prefix += "/" + part;
        if (!isArchive(prefix)) continue;
        if (!fsguard::call(prefix, false, [prefix] { struct stat st{}; return ::stat(prefix.c_str(), &st) == 0 && S_ISREG(st.st_mode); })) continue;
        *archive = prefix;
        *inner = pos <= path.size() ? "/" + path.substr(pos) : std::string();
        while (inner->size() > 1 && inner->back() == '/') inner->pop_back();
        if (*inner == "/") inner->clear();
        return true;
    }
    return false;
}

std::vector<std::string> Archives::entries(const std::string &dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) out.push_back(it->path().string());
    std::sort(out.begin(), out.end());
    return out;
}

// Read fresh each time (not fsguard's half-second cache): "is it open" right after opening or
// closing must see the change
std::vector<std::string> Archives::mountedRoots() {
    std::vector<std::string> out;
    std::ifstream f("/proc/self/mounts");
    std::string dev, mnt, type, rest;
    while (f >> dev >> mnt >> type && std::getline(f, rest))
        if (type == "fuse.myshell-archive") out.push_back(fsguard::unescape(mnt));
    return out;
}

bool Archives::isOpen(const std::string &archive) {
    const auto roots = mountedRoots();
    return std::find(roots.begin(), roots.end(), rootOf(archive)) != roots.end();
}

bool Archives::isReadOnly(const std::string &archive) {
    const std::string root = rootOf(archive);
    if (!isOpen(archive)) return false;
    return fsguard::call<bool>(root, false, [root] { struct statvfs s{}; return ::statvfs(root.c_str(), &s) == 0 && (s.f_flag & ST_RDONLY); }, 500);
}

// ── Opening and closing ──

Archives::Archives(std::function<void()> wake) : sh_(std::make_shared<Shared>()) {
    sh_->wake = std::move(wake);
    // A cache left by an archive process that died (each empties its own as it closes): what
    // was taken out of an archive (maybe one with a password) doesn't stay on disk
    std::thread([open = mountedRoots()] {
        const std::string base = cacheHome() + "/myshell/archives";
        std::error_code ec;
        for (fs::directory_iterator it(base, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const std::string marker = "/" + it->path().filename().string() + "/";
            if (std::none_of(open.begin(), open.end(), [&](const std::string &r) { return r.find(marker) != std::string::npos; })) {
                std::error_code e2;
                fs::remove_all(it->path(), e2);
            }
        }
    }).detach();
}

Archives::~Archives() = default;

void Archives::open(const std::string &rawArchive, const std::string &password) {
    const std::string archive = fs::absolute(rawArchive).lexically_normal().string();
    {
        std::lock_guard l(sh_->mu);
        if (sh_->opening.count(archive)) return;
        sh_->opening.insert(archive);
    }
    lastUsed_[rootOf(archive)] = nowMs();
    std::thread([sh = sh_, archive, password = std::string(password)]() mutable {
        Result r;
        r.archive = archive;
        r.root = rootOf(archive);
        r.typed = !password.empty();
        auto done = [&](Result res) {
            { std::lock_guard l(sh->mu); sh->opening.erase(archive); }
            sh->post(std::move(res));
        };
        struct stat st{};
        if (::stat(archive.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            r.kind = Result::OpenFailed; r.code = "missing";
            r.message = "“" + nameOf(archive) + "” is no longer there.";
            return done(r);
        }
        if (isOpen(archive)) { r.kind = Result::Opened; return done(r); }
        const std::string exe = program();
        if (exe.empty()) {
            r.kind = Result::OpenFailed; r.code = "io";
            r.message = "myshell-archive isn’t installed (install.sh builds it when libfuse3 is there).";
            return done(r);
        }
        const std::string root = r.root, idDir = root.substr(0, root.rfind('/'));
        // An archive whose process died leaves its mount behind, refusing everything (ENOTCONN)
        if (::stat(root.c_str(), &st) != 0 && errno == ENOTCONN) runWait({"fusermount3", "-uz", root});
        std::error_code ec;
        fs::create_directories(root, ec);
        ::chmod(mountBase().c_str(), 0700);
        { std::ofstream f(idDir + "/source", std::ios::trunc); f << archive; }

        // The passwords to try: the one given; else this archive's own, then the others known,
        // most recently used first
        sh->ensureLoaded();
        std::vector<std::string> candidates;
        if (!password.empty()) {
            candidates.push_back(password);
        } else {
            const std::string key = displayPath(archive);
            std::lock_guard l(sh->mu);
            if (auto it = sh->passwords.find(key); it != sh->passwords.end()) candidates.push_back(it->second.password);
            std::vector<std::pair<int64_t, std::string>> others;
            for (const auto &[k, s] : sh->passwords) if (k != key) others.push_back({s.used, s.password});
            std::sort(others.begin(), others.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
            for (const auto &o : others) {
                if (candidates.size() > kMaxTried) break;
                if (std::find(candidates.begin(), candidates.end(), o.second) == candidates.end()) candidates.push_back(o.second);
            }
        }
        wipe(password);
        std::string input;
        for (const auto &c : candidates) input += c + "\n";

        // myshell-archive prints one line once mounted ("ok <n> rw|ro", or "error <code>:
        // <message>") and goes on in the background holding our stdout: the line is read,
        // not the pipe to its end
        std::vector<std::string> argv = {exe, "--archive", archive, "--mountpoint", root,
                                         "--cache", cacheDirFor(idFor(archive)), "--log", logFor(idFor(archive))};
        std::vector<char *> av;
        for (auto &a : argv) av.push_back(a.data());
        av.push_back(nullptr);
        int in[2], out[2];
        std::string line;
        if (::pipe2(in, O_CLOEXEC) == 0 && ::pipe2(out, O_CLOEXEC) == 0) {
            const pid_t pid = ::fork();
            if (pid == 0) {
                ::signal(SIGPIPE, SIG_DFL);
                ::dup2(in[0], STDIN_FILENO);
                ::dup2(out[1], STDOUT_FILENO);
                const int dn = ::open("/dev/null", O_WRONLY);
                if (dn >= 0) ::dup2(dn, STDERR_FILENO);
                ::execv(av[0], av.data());
                ::_exit(127);
            }
            ::close(in[0]);
            ::close(out[1]);
            if (pid > 0) {
                // The passwords go in on stdin: never on a command line, never in a file
                for (size_t off = 0; off < input.size();) {
                    const ssize_t n = ::write(in[1], input.data() + off, input.size() - off);
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) break;
                    off += size_t(n);
                }
            }
            ::close(in[1]);
            char buf[512];
            while (pid > 0 && line.find('\n') == std::string::npos) {
                pollfd pf{out[0], POLLIN, 0};
                if (::poll(&pf, 1, 120000) <= 0) break;  // a huge archive's listing takes a while
                const ssize_t n = ::read(out[0], buf, sizeof buf);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                line.append(buf, size_t(n));
            }
            ::close(out[0]);
            if (pid > 0) { int status = 0; ::waitpid(pid, &status, 0); }
        }
        wipe(input);
        line = line.substr(0, line.find('\n'));
        if (line.rfind("ok", 0) == 0) {
            const int used = std::atoi(line.c_str() + 2);
            if (used >= 0 && size_t(used) < candidates.size()) {
                std::lock_guard l(sh->mu);
                auto &s = sh->passwords[displayPath(archive)];
                s.password = candidates[size_t(used)];
                s.used = nowMs();
            }
            if (used >= 0) sh->save();
            for (auto &c : candidates) wipe(c);
            r.kind = Result::Opened;
            return done(r);
        }
        for (auto &c : candidates) wipe(c);
        r.kind = Result::OpenFailed;
        r.code = "io";
        r.message = line;
        if (line.rfind("error ", 0) == 0) {
            const size_t colon = line.find(':');
            r.code = line.substr(6, colon == std::string::npos ? std::string::npos : colon - 6);
            r.message = colon == std::string::npos ? std::string() : line.substr(colon + 1);
            while (!r.message.empty() && r.message[0] == ' ') r.message.erase(0, 1);
        }
        if (r.code == "password")
            r.message = r.typed ? "That isn’t the archive’s password." : "“" + nameOf(archive) + "” is protected by a password.";
        if (r.message.empty()) r.message = "The archive couldn’t be opened.";
        done(r);
    }).detach();
}

void Archives::close(const std::string &archive, bool force) {
    const std::string root = rootOf(archive);
    // Unmounting is closing: myshell-archive saves what's left and exits
    std::thread([sh = sh_, archive, root, force] {
        std::string err;
        const int rc = runWait({"fusermount3", force ? "-uz" : "-u", root}, nullptr, nullptr, &err);
        if (rc == 0) return;
        Result r;
        r.kind = Result::CloseFailed;
        r.archive = archive;
        r.root = root;
        r.message = err.find("busy") != std::string::npos ? "A file from “" + nameOf(archive) + "” is still open in an app."
                                                          : "Couldn’t close “" + nameOf(archive) + "”.";
        sh->post(std::move(r));
    }).detach();
}

void Archives::closeIdle(const std::vector<std::string> &shown, bool busy) {
    const auto roots = mountedRoots();
    const int64_t t = nowMs();
    for (const auto &root : roots) {
        const bool used = busy || std::any_of(shown.begin(), shown.end(), [&](const std::string &p) { return inside(p, root); });
        if (used || !lastUsed_.count(root)) {
            lastUsed_[root] = t;
            // A touch keeps its daemon from idling out; on a thread, as it may be the one not answering
            if (used && !fsguard::stuck(root)) std::thread([root] { struct stat st{}; ::stat(root.c_str(), &st); }).detach();
            continue;
        }
        if (t - lastUsed_[root] < kIdleCloseMs) continue;
        // Not forced: an app with a file from it open keeps it open
        spawnDetached({"fusermount3", "-u", root});
        lastUsed_.erase(root);
    }
    for (auto it = lastUsed_.begin(); it != lastUsed_.end();)
        it = std::find(roots.begin(), roots.end(), it->first) != roots.end() ? std::next(it) : lastUsed_.erase(it);
}

std::function<std::vector<std::string>()> Archives::passwordsFor(const std::string &rawArchive) const {
    const std::string archive = fs::absolute(rawArchive).lexically_normal().string();
    return [sh = sh_, archive] {
        sh->ensureLoaded();
        std::vector<std::string> out;
        const std::string key = displayPath(archive);
        std::lock_guard l(sh->mu);
        if (auto it = sh->passwords.find(key); it != sh->passwords.end()) out.push_back(it->second.password);
        std::vector<std::pair<int64_t, std::string>> others;
        for (const auto &[k, s] : sh->passwords) if (k != key) others.push_back({s.used, s.password});
        std::sort(others.begin(), others.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (const auto &o : others) {
            if (out.size() > kMaxTried) break;
            if (std::find(out.begin(), out.end(), o.second) == out.end()) out.push_back(o.second);
        }
        return out;
    };
}

void Archives::remember(const std::string &rawArchive, const std::string &password) {
    if (password.empty()) return;
    const std::string archive = fs::absolute(rawArchive).lexically_normal().string();
    std::thread([sh = sh_, archive, password = std::string(password)]() mutable {
        sh->ensureLoaded();
        {
            std::lock_guard l(sh->mu);
            auto &s = sh->passwords[displayPath(archive)];
            s.password = password;
            s.used = nowMs();
        }
        wipe(password);
        sh->save();
    }).detach();
}

bool Archives::hasPassword(const std::string &archive) {
    std::lock_guard l(sh_->mu);
    return sh_->passwords.count(displayPath(archive)) > 0;
}

void Archives::forgetPassword(const std::string &archive) {
    {
        std::lock_guard l(sh_->mu);
        if (sh_->passwords.erase(displayPath(archive)) == 0) return;
    }
    sh_->save();
}

void Archives::compress(const std::vector<std::string> &paths, const std::string &target) {
    if (paths.empty()) return;
    std::thread([sh = sh_, paths, target] {
        const std::string dir = fs::path(paths[0]).parent_path().string();
        std::string sevenZip = findExecutable("7z");
        if (sevenZip.empty()) sevenZip = findExecutable("7zz");
        Result r;
        r.kind = Result::Compressed;
        r.archive = target;
        if (sevenZip.empty()) {
            r.message = "7-Zip isn’t installed (the 7zip package).";
            return sh->post(std::move(r));
        }
        // Names relative to their folder, so the zip holds them at its top; run there
        std::vector<std::string> argv = {"sh", "-c", "cd \"$0\" && exec \"$@\"", dir, sevenZip, "a", "-tzip", "-spd", "-bsp0", "-bso0", "--", target};
        for (const auto &p : paths) argv.push_back(nameOf(p));
        std::string err;
        const int rc = runWait(argv, nullptr, nullptr, &err);
        if (rc < 0 || rc > 1) {  // 1: warnings (a file it couldn't read), still made
            while (!err.empty() && (err.back() == '\n' || err.back() == ' ')) err.pop_back();
            const size_t nl = err.rfind('\n');
            const std::string last = nl == std::string::npos ? err : err.substr(nl + 1);
            r.message = "Couldn’t make “" + nameOf(target) + "”" + (last.empty() ? std::string(".") : ": " + last);
            std::error_code ec;
            fs::remove(target, ec);
        }
        sh->post(std::move(r));
    }).detach();
}

std::vector<Archives::Result> Archives::poll() {
    std::vector<Result> out;
    std::lock_guard l(sh_->mu);
    out.swap(sh_->results);
    return out;
}

}  // namespace files
