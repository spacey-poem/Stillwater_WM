#include "ime_store.hpp"
#include "plugins/lang_config.hpp"
#include "services/disk_cleanup.hpp"
#include "util/machine_config.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <systemd/sd-bus.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {
namespace {

constexpr size_t kReviewBatch = 20;

std::string env(const char *name) {
    const char *v = getenv(name);
    return v ? v : "";
}
std::string home() { return env("HOME"); }

std::string lowerStr(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
bool exists(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0;
}
bool executable(const std::string &p) { return access(p.c_str(), X_OK) == 0; }
void mkdirs(const std::string &dir) {
    for (size_t i = 1; i <= dir.size(); ++i)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0755);
}
std::string dirOf(const std::string &p) { return p.substr(0, p.rfind('/')); }

std::vector<std::string> readLines(const std::string &path) {
    std::vector<std::string> out;
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}
std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t from = 0;
    for (size_t at; (at = s.find(sep, from)) != std::string::npos; from = at + 1) out.push_back(s.substr(from, at - from));
    out.push_back(s.substr(from));
    return out;
}
// Whole-file replace through a temporary in the same directory.
bool writeAtomic(const std::string &pathIn, const std::string &data) {
    const std::string path = stillwater::writeTarget(pathIn);  // through a machine setting's link (phase 6)
    mkdirs(dirOf(path));
    const std::string tmp = path + ".tmp" + std::to_string(getpid());
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        if (!out) return false;
        out << data;
        if (!out.flush()) return false;
    }
    return rename(tmp.c_str(), path.c_str()) == 0;
}
// Whole-file replace through a temporary in the same directory with strict 0600 permissions.
bool writePrivateAtomic(const std::string &pathIn, const std::string &data, std::string &error) {
    const std::string path = stillwater::writeTarget(pathIn);
    if (path.empty()) { error = "Empty path."; return false; }
    if (const size_t slash = path.rfind('/'); slash != std::string::npos && slash > 0) mkdirs(path.substr(0, slash));
    const std::string tmp = path + ".tmp" + std::to_string(getpid());
    const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { error = std::strerror(errno); return false; }
    (void)fchmod(fd, 0600);
    const char *p = data.data();
    size_t left = data.size();
    while (left > 0) {
        const ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            error = std::strerror(errno);
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        p += size_t(n);
        left -= size_t(n);
    }
    if (fsync(fd) < 0) {
        error = std::strerror(errno);
        close(fd);
        unlink(tmp.c_str());
        return false;
    }
    if (close(fd) < 0) {
        error = std::strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) < 0) {
        error = std::strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool isValidUtf8(const std::string &s) {
    size_t i = 0;
    const size_t n = s.size();
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        size_t need = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07; }
        else return false;
        if (i + need >= n) return false;
        for (size_t k = 1; k <= need; ++k) {
            const unsigned char b = static_cast<unsigned char>(s[i + k]);
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3F);
        }
        if ((need == 1 && cp < 0x80) || (need == 2 && cp < 0x800) || (need == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += need + 1;
    }
    return true;
}

bool hasControlChar(const std::string &s) {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return true;
    return false;
}

bool validWordLine(const std::string &s) {
    return !s.empty() && s.size() <= 64 && !hasControlChar(s) && isValidUtf8(s) &&
           std::none_of(s.begin(), s.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
}

bool isChromeRunning(const std::string &rootDir) {
    const std::string lockPath = rootDir + "/SingletonLock";
    char target[512];
    const ssize_t n = readlink(lockPath.c_str(), target, sizeof(target) - 1);
    if (n <= 0) return false;
    target[n] = '\0';
    const std::string t(target, size_t(n));
    const size_t dash = t.rfind('-');
    if (dash == std::string::npos || dash + 1 >= t.size()) return true;
    char *end = nullptr;
    const long pid = std::strtol(t.c_str() + dash + 1, &end, 10);
    if (!end || *end != '\0' || pid <= 0) return true;
    char host[256] = {};
    if (gethostname(host, sizeof(host) - 1) == 0 && t.substr(0, dash) != host) return true;
    return kill(pid_t(pid), 0) == 0 || errno == EPERM;
}

// Read a regular file (no symlinks) up to maxBytes.
bool readRegularFile(const std::string &path, off_t maxBytes, std::string &out, std::string &error) {
    const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        error = std::string("Couldn't open file: ") + std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        error = "Only regular files are supported.";
        return false;
    }
    if (st.st_size > maxBytes) {
        close(fd);
        error = "File is too large (max 4 MiB).";
        return false;
    }
    out.clear();
    out.reserve(size_t(std::max<off_t>(0, st.st_size)));
    char buf[8192];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            error = std::string("Couldn't read file: ") + std::strerror(errno);
            close(fd);
            return false;
        }
        if (n == 0) break;
        if (out.size() + size_t(n) > size_t(maxBytes)) {
            close(fd);
            error = "File is too large (max 4 MiB).";
            return false;
        }
        out.append(buf, size_t(n));
    }
    close(fd);
    return true;
}

bool isDir(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isRegularOrMissing(const std::string &p, std::string &error) {
    struct stat st{};
    if (lstat(p.c_str(), &st) < 0) {
        if (errno == ENOENT) return true;
        error = std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        error = "Refusing to overwrite non-regular file or symlink.";
        return false;
    }
    return true;
}

bool decodeFileUri(const std::string &uri, std::string &pathOut) {
    constexpr const char *kPrefix = "file://";
    if (uri.rfind(kPrefix, 0) != 0) return false;
    std::string raw = uri.substr(std::strlen(kPrefix));
    if (raw.rfind("localhost/", 0) == 0) raw = raw.substr(9);
    if (raw.empty() || raw.front() != '/') return false;
    std::string out;
    out.reserve(raw.size());
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%') {
            if (i + 2 >= raw.size()) return false;
            const int hi = hexVal(raw[i + 1]), lo = hexVal(raw[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const char ch = char((hi << 4) | lo);
            if (ch == '\0') return false;
            out.push_back(ch);
            i += 2;
        } else {
            out.push_back(raw[i]);
        }
    }
    pathOut = std::move(out);
    return true;
}

struct PortalPickCtx {
    bool done = false;
    uint32_t response = 2;
    std::string uri;
};

int onPortalResponse(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *ctx = static_cast<PortalPickCtx *>(userdata);
    uint32_t resp = 2;
    if (sd_bus_message_read_basic(m, 'u', &resp) < 0) { ctx->done = true; return 0; }
    ctx->response = resp;
    if (resp == 0 && sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key = nullptr;
            if (sd_bus_message_read_basic(m, 's', &key) > 0 && key && std::strcmp(key, "uris") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "as") >= 0 && sd_bus_message_enter_container(m, 'a', "s") >= 0) {
                    const char *u = nullptr;
                    if (sd_bus_message_read_basic(m, 's', &u) > 0 && u) ctx->uri = u;
                    sd_bus_message_exit_container(m);
                    sd_bus_message_exit_container(m);
                }
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    ctx->done = true;
    return 0;
}

void runPortalFileChooser(ImeStore::TransferKind kind, const std::atomic<bool> &stop,
                          std::string &pathOut, bool &cancelledOut, std::string &errorOut) {
    cancelledOut = false;
    pathOut.clear();
    errorOut.clear();

    sd_bus *bus = nullptr;
    if (sd_bus_open_user(&bus) < 0 || !bus) {
        errorOut = "Couldn't connect to the session bus for the file dialog.";
        return;
    }
    const char *unique = nullptr;
    if (sd_bus_get_unique_name(bus, &unique) < 0 || !unique) {
        sd_bus_unref(bus);
        errorOut = "Couldn't determine bus name for the file dialog.";
        return;
    }
    std::string sender(unique);
    if (!sender.empty() && sender[0] == ':') sender.erase(sender.begin());
    for (char &c : sender)
        if (c == '.') c = '_';
    static std::atomic<uint64_t> seq{0};
    const std::string token = "stillwater_ime_" + std::to_string(getpid()) + "_" + std::to_string(++seq);
    const std::string expectedPath = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;

    PortalPickCtx ctx;
    sd_bus_slot *slot = nullptr;
    int r = sd_bus_match_signal(bus, &slot, "org.freedesktop.portal.Desktop", expectedPath.c_str(),
                                "org.freedesktop.portal.Request", "Response", onPortalResponse, &ctx);
    if (r < 0) {
        sd_bus_unref(bus);
        errorOut = "Couldn't listen for the file dialog response.";
        return;
    }

    const bool save = kind != ImeStore::TransferKind::ImportWords;
    const char *method = save ? "SaveFile" : "OpenFile";
    const char *title = kind == ImeStore::TransferKind::ExportWords   ? "Export personal dictionary"
                      : kind == ImeStore::TransferKind::ExportRemoved ? "Export removed words"
                                                                      : "Import words (Chrome / text file)";
    const char *curName = kind == ImeStore::TransferKind::ExportWords   ? "personal-dictionary.txt"
                        : kind == ImeStore::TransferKind::ExportRemoved ? "removed-words.txt"
                                                                        : nullptr;

    sd_bus_message *call = nullptr;
    r = sd_bus_message_new_method_call(bus, &call, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                       "org.freedesktop.portal.FileChooser", method);
    if (r >= 0) r = sd_bus_message_append(call, "ss", "", title);
    if (r >= 0) r = sd_bus_message_open_container(call, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_append(call, "{sv}", "handle_token", "s", token.c_str());
    if (r >= 0 && curName) r = sd_bus_message_append(call, "{sv}", "current_name", "s", curName);
    if (r >= 0) r = sd_bus_message_close_container(call);

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    if (r >= 0) r = sd_bus_call(bus, call, 0, &err, &reply);
    sd_bus_message_unref(call);
    if (r < 0) {
        errorOut = err.message && *err.message ? std::string("File dialog unavailable: ") + err.message
                                               : "File dialog unavailable (is xdg-desktop-portal running?).";
        sd_bus_error_free(&err);
        sd_bus_slot_unref(slot);
        sd_bus_unref(bus);
        return;
    }
    const char *reqPath = nullptr;
    if (sd_bus_message_read_basic(reply, 'o', &reqPath) >= 0 && reqPath && expectedPath != reqPath) {
        sd_bus_slot_unref(slot);
        slot = nullptr;
        sd_bus_match_signal(bus, &slot, "org.freedesktop.portal.Desktop", reqPath,
                            "org.freedesktop.portal.Request", "Response", onPortalResponse, &ctx);
    }
    sd_bus_message_unref(reply);
    sd_bus_error_free(&err);

    while (!ctx.done && !stop.load()) {
        const int pr = sd_bus_process(bus, nullptr);
        if (pr < 0) break;
        if (pr > 0) continue;
        sd_bus_wait(bus, 100000);  // 100 ms so shutdown wakes promptly
    }

    if (slot) sd_bus_slot_unref(slot);
    sd_bus_flush_close_unref(bus);

    if (stop.load()) { cancelledOut = true; return; }
    if (!ctx.done) { errorOut = "File dialog ended unexpectedly."; return; }
    if (ctx.response == 1) { cancelledOut = true; return; }
    if (ctx.response != 0 || ctx.uri.empty()) { errorOut = "No file was selected."; return; }
    if (!decodeFileUri(ctx.uri, pathOut)) { errorOut = "Only local files are supported."; return; }
}

// Appends lines, first ending an unterminated last line (Enchant's format).
bool appendLines(const std::string &path, const std::vector<std::string> &lines) {
    mkdirs(dirOf(path));
    bool needsNewline = false;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        if (fseek(f, -1, SEEK_END) == 0) needsNewline = fgetc(f) != '\n';
        fclose(f);
    }
    std::ofstream out(path, std::ios::app | std::ios::binary);
    if (!out) return false;
    if (needsNewline) out << '\n';
    for (const auto &l : lines) out << l << '\n';
    return bool(out.flush());
}
std::string stampOf(const std::string &p) {
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) return "-;";
    return std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + ":" + std::to_string(st.st_size) + ";";
}

std::vector<std::string> agentArgv(const std::string &prompt) {
    const std::string override = env("MYSHELL_ADVISOR_AGENT");  // tests: a stand-in
    if (!override.empty()) return {override, "--sandbox", "--output-format", "text", "-p", prompt};
    const auto cfg = stillwater::svc::DiskCleanup::loadAgentConfig();
    std::string id;
    const std::string exe = stillwater::svc::DiskCleanup::resolveAgentCommand(cfg, &id);
    if (exe.empty() || id.empty()) return {};
    return stillwater::svc::DiskCleanup::buildAgentArgv(id, exe, prompt, false);
}

bool hasAgent() {
    const std::string override = env("MYSHELL_ADVISOR_AGENT");
    if (!override.empty()) return true;
    const auto cfg = stillwater::svc::DiskCleanup::loadAgentConfig();
    std::string id;
    return !stillwater::svc::DiskCleanup::resolveAgentCommand(cfg, &id).empty();
}

std::string lastLine(const std::string &s) {
    const std::string t = trim(s);
    const size_t nl = t.rfind('\n');
    return nl == std::string::npos ? t : t.substr(nl + 1);
}

}  // namespace

ImeStore::ImeStore() {
    const std::string override = env("MYSHELL_INPUT_CONF");
    const std::string machine = stillwater::machinePath("input.conf");
    confPath_ = !override.empty() ? override : !machine.empty() ? machine : home() + "/.config/myshell/input.conf";
    std::string data = env("XDG_DATA_HOME");
    if (data.empty()) data = home() + "/.local/share";
    userDir_ = data + "/MyShell/autocorrect";
    dataDir_ = env("MYSHELL_AUTOCORRECT_DATA");
    if (dataDir_.empty()) dataDir_ = "/usr/local/share/myshell-autocorrect";
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    refresh(true);
}

bool ImeStore::setLanguage(const stillwater::plugins::ResolvedInputSource &source) {
    const bool same = !dir_.empty() && stillwater::plugins::wordLanguage(source.locale) == words_.language();
    if (same && source.id == source_.id && source.locale == source_.locale) return true;
    if (languageBusy()) return false;
    source_ = source;
    dir_ = words_.open(source.locale) ? words_.dir() : std::string();
    unloadGeneral();
    reviewState_ = "idle";
    reviewText_.clear();
    transferNote_.clear();
    removed_.clear();
    reviews_.clear();
    for (const auto &line : dir_.empty() ? std::vector<std::string>{} : readLines(dir_ + "/removed-words.txt")) {
        const auto f = split(line, '\t');
        if (!f[0].empty()) removed_[f[0]] = f.size() > 1 ? std::atoll(f[1].c_str()) : 0;
    }
    for (const auto &line : dir_.empty() ? std::vector<std::string>{} : readLines(dir_ + "/reviews.tsv")) {
        const auto f = split(line, '\t');
        if (f.size() >= 2 && !f[0].empty()) reviews_[f[0]] = f[1];
    }
    refresh(true);
    return !dir_.empty();
}

std::string ImeStore::setShared(bool on) {
    std::string error;
    if (dir_.empty()) return "This language's folder can't be written.";
    words_.share(on, error);
    refresh(true);
    return error;
}

std::string ImeStore::takeOutOfApps() {
    std::string error;
    if (!dir_.empty()) words_.takeOutOfApps(error);
    refresh(true);
    return error;
}

ImeStore::~ImeStore() {
    transferStop_ = true;
    if (const int p = reviewPid_.load()) kill(p, SIGKILL);
    if (const int p = medicalPid_.load()) kill(p, SIGKILL);
    if (reviewThread_.joinable()) reviewThread_.join();
    if (medicalThread_.joinable()) medicalThread_.join();
    if (transferThread_.joinable()) transferThread_.join();
    if (wakeFd_ >= 0) close(wakeFd_);
    unloadGeneral();
    if (hunLib_) dlclose(hunLib_);
}

void ImeStore::unloadGeneral() {
    if (hunDestroy_)
        for (void *h : hun_) hunDestroy_(h);
    hun_.clear();
    lexicon_.clear();
    generalLoaded_ = false;
}

void ImeStore::signal() {
    const uint64_t one = 1;
    if (write(wakeFd_, &one, sizeof one) < 0) {}
}

bool ImeStore::refresh(bool force) {
    std::string stamp;
    if (!dir_.empty()) {
        stamp += words_.stamp();
        for (const char *f : {"/shared.txt", "/suggestions.tsv", "/decisions.txt", "/decisions.txt.processing"}) stamp += stampOf(dir_ + f);
    }
    stamp += stampOf(userDir_ + "/dicts/en_med_glut.dic");
    stamp += stampOf(confPath_);
    if (!force && stamp == stamp_) return false;
    stamp_ = stamp;
    load();
    return true;
}

void ImeStore::load() {
    autocorrect_ = true;       // not created yet: the default (on) stands
    sentenceGestures_ = false; // default: off
    autoclose_ = true;         // default: on
    for (const auto &line : readLines(confPath_)) {
        const auto t = trim(line);
        if (t.rfind("MYSHELL_AUTOCORRECT_ENABLED=", 0) == 0) autocorrect_ = t.substr(28) != "0";
        else if (t.rfind("MYSHELL_SENTENCE_GESTURES_ENABLED=", 0) == 0) sentenceGestures_ = t.substr(34) != "0";
        else if (t.rfind("MYSHELL_AUTOCLOSE_ENABLED=", 0) == 0) autoclose_ = t.substr(26) != "0";
    }

    personal_.clear();
    personalLower_.clear();
    personalByLower_.clear();
    std::set<std::string> seen;
    shared_ = !dir_.empty() && words_.shared();
    alsoInApps_ = dir_.empty() ? 0 : words_.alsoInApps();
    for (const auto &w : dir_.empty() ? std::vector<std::string>{} : words_.words()) {
        seen.insert(w);
        personal_.push_back(w);
        const auto l = lowerStr(w);
        personalLower_.insert(l);
        personalByLower_.emplace(l, w);
    }
    std::sort(personal_.begin(), personal_.end(), [](const std::string &a, const std::string &b) {
        const auto la = lowerStr(a), lb = lowerStr(b);
        return la != lb ? la < lb : a < b;
    });

    medical_ = exists(userDir_ + "/dicts/en_med_glut.dic");

    suggestions_.clear();
    if (dir_.empty()) return;
    // Words answered but not yet taken in by the daemon (it reads
    // decisions.txt the next time you type) stay hidden.
    std::set<std::string> decided;
    for (const char *f : {"/decisions.txt", "/decisions.txt.processing"})
        for (const auto &line : readLines(dir_ + f)) decided.insert(split(line, '\t')[0]);
    std::set<std::string> listed;
    for (const auto &line : readLines(dir_ + "/suggestions.tsv")) {
        const auto f = split(line, '\t');
        if (f.size() < 3) continue;
        const auto &w = f[0];
        if (w.empty() || listed.count(w) || decided.count(w) || seen.count(w)) continue;
        listed.insert(w);
        const auto r = reviews_.find(w);
        suggestions_.push_back({w, f[1], r == reviews_.end() ? "" : r->second});
    }
}

void ImeStore::setConfFlag(const std::string &key, bool on) {
    const std::string prefix = key + "=";
    const std::string entry = prefix + (on ? "1" : "0");
    std::vector<std::string> lines = readLines(confPath_);
    bool found = false;
    for (auto &l : lines)
        if (trim(l).rfind(prefix, 0) == 0) {
            l = entry;
            found = true;
        }
    if (!found) {
        if (lines.empty()) lines.push_back("# MyShell input settings.");
        lines.push_back(entry);
    }
    std::string data;
    for (const auto &l : lines) data += l + "\n";
    writeAtomic(confPath_, data);
}

void ImeStore::setAutocorrect(bool on) {
    setConfFlag("MYSHELL_AUTOCORRECT_ENABLED", on);  // the shell watches it and starts/stops myshell-autocorrect
    autocorrect_ = on;
}

void ImeStore::setSentenceGestures(bool on) {
    setConfFlag("MYSHELL_SENTENCE_GESTURES_ENABLED", on);
    sentenceGestures_ = on;
}

void ImeStore::setAutoclose(bool on) {
    setConfFlag("MYSHELL_AUTOCLOSE_ENABLED", on);
    autoclose_ = on;
}

std::vector<std::string> ImeStore::search(const std::string &query, size_t limit, size_t &total) const {
    const auto q = lowerStr(trim(query));
    std::vector<std::string> prefix, inner;
    for (const auto &w : personal_) {
        const auto l = lowerStr(w);
        const size_t at = q.empty() ? 0 : l.find(q);
        if (at == 0) prefix.push_back(w);
        else if (at != std::string::npos) inner.push_back(w);
    }
    total = prefix.size() + inner.size();
    prefix.insert(prefix.end(), inner.begin(), inner.end());
    if (prefix.size() > limit) prefix.resize(limit);
    return prefix;
}

void ImeStore::loadGeneral() {
    generalLoaded_ = true;
    for (const char *lib : {"libhunspell-1.7.so.0", "libhunspell.so.0", "libhunspell.so"})
        if (!hunLib_) hunLib_ = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (hunLib_) {
        using Create = void *(*)(const char *, const char *);
        using AddDic = int (*)(void *, const char *);
        auto create = reinterpret_cast<Create>(dlsym(hunLib_, "Hunspell_create"));
        auto addDic = reinterpret_cast<AddDic>(dlsym(hunLib_, "Hunspell_add_dic"));
        hunSpell_ = reinterpret_cast<int (*)(void *, const char *)>(dlsym(hunLib_, "Hunspell_spell"));
        hunDestroy_ = reinterpret_cast<void (*)(void *)>(dlsym(hunLib_, "Hunspell_destroy"));
        if (create && hunSpell_ && hunDestroy_) {
            // The system's dictionaries for the language; English is both of its big ones.
            const bool english = words_.language() == "en";
            for (const std::string &name : english ? std::vector<std::string>{"en_US", "en_GB"} : std::vector<std::string>{source_.locale}) {
                if (name.empty() || name.find('/') != std::string::npos) continue;
                for (const char *dir : {"/usr/share/hunspell/", "/usr/share/myspell/", "/usr/share/myspell/dicts/"}) {
                    const std::string base = dir + name;
                    if (!exists(base + ".dic")) continue;
                    if (void *h = create((base + ".aff").c_str(), (base + ".dic").c_str())) hun_.push_back(h);
                    break;
                }
            }
            // The vocabulary lists (medical, ...), read with en_US's affix rules as the corrector does.
            if (english && !hun_.empty() && addDic)
                if (DIR *d = opendir((userDir_ + "/dicts").c_str())) {
                    while (dirent *e = readdir(d)) {
                        const std::string n = e->d_name;
                        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".dic") == 0) addDic(hun_.front(), (userDir_ + "/dicts/" + n).c_str());
                    }
                    closedir(d);
                }
        }
    }
    // The corrector's lexicon (the pack's: "word count" lines) counts too.
    std::string dir = source_.pkgDir;
    stillwater::plugins::LanguageAutocorrectDecl ac = source_.autocorrect;
    if (ac.freq.empty() && (words_.language() != "en" || !stillwater::plugins::defaultAutocorrect(dir, ac))) return;
    std::ifstream in(stillwater::plugins::resolvePackageAsset(dir, ac.freq));
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        lexicon_.insert(line.substr(0, line.find(' ')));
    }
}

bool ImeStore::generalAccepts(const std::string &word) {
    if (!generalLoaded_) loadGeneral();
    for (void *h : hun_)
        if (hunSpell_(h, word.c_str())) return true;
    if (lexicon_.count(word)) return true;
    // "English" stands for "english" typed at a sentence start, not the reverse.
    if (!word.empty() && std::isupper(static_cast<unsigned char>(word[0]))) {
        std::string l = word;
        l[0] = char(std::tolower(static_cast<unsigned char>(l[0])));
        if (lexicon_.count(l)) return true;
    }
    return false;
}

ImeStore::Known ImeStore::known(const std::string &raw, std::string *match) {
    const auto word = trim(raw);
    if (word.empty()) return Known::No;
    if (const auto it = personalByLower_.find(lowerStr(word)); it != personalByLower_.end()) {
        if (match) *match = it->second;
        return Known::Personal;
    }
    return generalAccepts(word) ? Known::General : Known::No;
}

std::string ImeStore::check(const std::string &raw) {
    const auto word = trim(raw);
    if (word.empty()) return "Type a word first.";
    if (std::any_of(word.begin(), word.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); }))
        return "One word at a time, without spaces.";
    if (word.size() > 64) return "That's too long for a single word.";
    std::string match;
    switch (known(word, &match)) {
    case Known::Personal: return match == word ? "Already in your dictionary." : "Already in your dictionary as “" + match + "”.";
    case Known::General: return "Already in the general dictionary.";
    case Known::No: break;
    }
    return {};
}

std::string ImeStore::add(const std::string &raw) {
    if (auto err = check(raw); !err.empty()) return err;
    const auto word = trim(raw);
    if (dir_.empty()) return "This language's folder can't be written.";
    if (std::string error; !words_.add({word}, error)) return error;
    if (removed_.erase(word)) saveRemovals();
    if (std::any_of(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return s.word == word; }))
        writeDecision(word, "added");
    refresh(true);
    return {};
}

std::string ImeStore::remove(const std::string &word) {
    if (dir_.empty()) return {};
    // Remembered, or the shell's browser sync would bring it straight back
    // from a Chrome/Firefox list still holding it.
    removed_[word] = int64_t(time(nullptr));
    saveRemovals();
    std::string error;
    words_.remove(word, error);
    refresh(true);
    return error;
}

void ImeStore::saveRemovals() const {
    std::string data;
    for (const auto &[w, t] : removed_) data += w + "\t" + std::to_string(t) + "\n";
    std::string error;
    if (!dir_.empty()) writePrivateAtomic(dir_ + "/removed-words.txt", data, error);
}

void ImeStore::saveReviews() const {
    std::string data;
    for (const auto &[w, note] : reviews_) data += w + "\t" + note + "\n";
    std::string error;
    if (!dir_.empty()) writePrivateAtomic(dir_ + "/reviews.tsv", data, error);
}

void ImeStore::writeDecision(const std::string &word, const std::string &action) {
    if (!dir_.empty()) appendLines(dir_ + "/decisions.txt", {word + "\t" + action});
    suggestions_.erase(std::remove_if(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return s.word == word; }),
                       suggestions_.end());
}

ImeExportReport ImeStore::exportWords(const std::string &path) const {
    ImeExportReport rep;
    std::string data;
    for (const auto &w : personal_) data += w + "\n";
    if (!writePrivateAtomic(path, data, rep.error)) return rep;
    rep.ok = true;
    rep.count = personal_.size();
    return rep;
}

ImeExportReport ImeStore::exportRemoved(const std::string &path) const {
    ImeExportReport rep;
    std::string data;
    for (const auto &[w, _] : removed_) data += w + "\n";
    if (!writePrivateAtomic(path, data, rep.error)) return rep;
    rep.ok = true;
    rep.count = removed_.size();
    return rep;
}

ImeImportReport ImeStore::importWords(const std::string &path) {
    ImeImportReport rep;
    constexpr off_t kMaxBytes = 4 * 1024 * 1024;
    constexpr size_t kMaxLines = 50000;

    std::string content;
    if (!readRegularFile(path, kMaxBytes, content, rep.error)) return rep;

    std::set<std::string> removedLower;
    for (const auto &[w, _] : removed_) removedLower.insert(lowerStr(w));

    std::set<std::string> batchLower;
    std::vector<std::string> toAdd;
    size_t linesSeen = 0;
    size_t from = 0;
    while (from <= content.size()) {
        const size_t nl = content.find('\n', from);
        const size_t end = nl == std::string::npos ? content.size() : nl;
        std::string line = content.substr(from, end - from);
        from = nl == std::string::npos ? content.size() + 1 : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        // Skip Google Chrome's Custom Dictionary.txt trailing checksum line.
        if (line.rfind("checksum_v1", 0) == 0 && line.find('=') != std::string::npos) continue;
        if (++linesSeen > kMaxLines) {
            rep.error = "Too many entries in file (max 50,000).";
            return rep;
        }
        if (!validWordLine(line)) {
            ++rep.invalid;
            continue;
        }
        const std::string low = lowerStr(line);
        if (removedLower.count(low)) {
            ++rep.skippedRemoved;
            continue;
        }
        if (batchLower.count(low) || known(line) != Known::No) {
            ++rep.duplicates;
            continue;
        }
        batchLower.insert(low);
        toAdd.push_back(std::move(line));
    }

    if (!toAdd.empty()) {
        if (dir_.empty()) return rep.error = "This language's folder can't be written.", rep;
        if (!words_.add(toAdd, rep.error)) return rep;
        refresh(true);
    }
    rep.ok = true;
    rep.added = toAdd.size();
    return rep;
}

void ImeStore::refreshChromeDicts() {
    chromeDicts_.clear();
    struct Root { std::string name, path; };
    std::vector<Root> roots;
    if (const std::string overrideDir = env("MYSHELL_CHROME_DIR"); !overrideDir.empty()) {
        roots.push_back({"Chrome", overrideDir});
    } else {
        const std::string h = home();
        roots.push_back({"Chrome", h + "/.config/google-chrome"});
        roots.push_back({"Chrome Beta", h + "/.config/google-chrome-beta"});
        roots.push_back({"Chrome Flatpak", h + "/.var/app/com.google.Chrome/config/google-chrome"});
    }
    for (const auto &r : roots) {
        if (!isDir(r.path)) continue;
        const bool running = isChromeRunning(r.path);
        std::vector<std::string> profiles;
        if (DIR *d = opendir(r.path.c_str())) {
            while (dirent *e = readdir(d)) {
                const std::string name = e->d_name;
                if (name == "Default" || name.rfind("Profile ", 0) == 0) {
                    if (isDir(r.path + "/" + name)) profiles.push_back(name);
                }
            }
            closedir(d);
        }
        std::sort(profiles.begin(), profiles.end(), [](const std::string &a, const std::string &b) {
            if (a == "Default" && b != "Default") return true;
            if (b == "Default" && a != "Default") return false;
            return a < b;
        });
        for (const auto &prof : profiles) {
            const std::string dictPath = r.path + "/" + prof + "/Custom Dictionary.txt";
            chromeDicts_.push_back({r.name + " (" + prof + ")", r.path, dictPath, exists(dictPath), running});
        }
    }
}

ImeImportReport ImeStore::pullFromChrome(size_t index) {
    refreshChromeDicts();
    ImeImportReport rep;
    if (index >= chromeDicts_.size()) {
        rep.error = "No Google Chrome profile found.";
        return rep;
    }
    const auto &info = chromeDicts_[index];
    if (!info.exists) {
        rep.error = info.label + " has no custom dictionary yet.";
        return rep;
    }
    return importWords(info.dictPath);
}

ChromePushReport ImeStore::pushToChrome(size_t index) {
    refreshChromeDicts();
    ChromePushReport rep;
    if (index >= chromeDicts_.size()) {
        rep.error = "No Google Chrome profile found.";
        return rep;
    }
    const auto &info = chromeDicts_[index];
    if (info.running) {
        rep.error = "Close Chrome first so it doesn't overwrite the updated dictionary.";
        return rep;
    }
    if (!isRegularOrMissing(info.dictPath, rep.error)) return rep;

    constexpr off_t kMaxBytes = 4 * 1024 * 1024;
    constexpr size_t kMaxLines = 50000;
    std::set<std::string> words;
    if (info.exists) {
        std::string content;
        if (!readRegularFile(info.dictPath, kMaxBytes, content, rep.error)) return rep;
        size_t from = 0;
        size_t seen = 0;
        while (from <= content.size()) {
            const size_t nl = content.find('\n', from);
            const size_t end = nl == std::string::npos ? content.size() : nl;
            std::string line = content.substr(from, end - from);
            from = nl == std::string::npos ? content.size() + 1 : nl + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            if (line.rfind("checksum_v1", 0) == 0 && line.find('=') != std::string::npos) continue;
            if (++seen > kMaxLines) {
                rep.error = "Chrome dictionary has too many entries (max 50,000).";
                return rep;
            }
            if (validWordLine(line)) words.insert(line);
        }
    }
    const size_t before = words.size();
    for (const auto &w : personal_) {
        if (validWordLine(w)) words.insert(w);
    }
    const size_t added = words.size() - before;
    if (words.empty()) {
        rep.ok = true;
        rep.added = 0;
        rep.total = 0;
        return rep;
    }
    if (added == 0 && info.exists) {
        rep.ok = true;
        rep.added = 0;
        rep.total = words.size();
        return rep;
    }
    std::string body;
    for (const auto &w : words) body += w + "\n";
    // Chromium's Custom Dictionary.txt ends with "checksum_v1 = <md5>" with NO trailing newline.
    const std::string out = body + "checksum_v1 = " + md5Hex(body);
    if (!writePrivateAtomic(info.dictPath, out, rep.error)) return rep;
    refreshChromeDicts();
    rep.ok = true;
    rep.added = added;
    rep.total = words.size();
    return rep;
}

void ImeStore::startTransfer(TransferKind kind) {
    if (transferThread_.joinable()) return;
    transferKind_ = kind;
    transferNote_.clear();
    transferError_.clear();
    transferPath_.clear();
    transferCancelled_ = false;
    transferDone_ = false;
    transferStop_ = false;
    transferThread_ = std::thread([this, kind] {
        runPortalFileChooser(kind, transferStop_, transferPath_, transferCancelled_, transferError_);
        transferDone_ = true;
        signal();
    });
}

void ImeStore::accept(const std::string &word) {
    if (add(word).empty()) return;     // also recorded the decision
    writeDecision(word, "added");      // already known: answered all the same
}
void ImeStore::reject(const std::string &word) { writeDecision(word, "never"); }
void ImeStore::dismiss(const std::string &word) { writeDecision(word, "dismissed"); }

// ── agy ──

bool ImeStore::reviewAvailable() const {
    if (reviewThread_.joinable()) return false;
    const bool any = std::any_of(suggestions_.begin(), suggestions_.end(), [&](const auto &s) { return !reviews_.count(s.word); });
    return any && hasAgent();
}

void ImeStore::review() {
    if (reviewThread_.joinable()) return;
    if (!hasAgent()) return;
    reviewQueue_.clear();
    for (const auto &s : suggestions_)
        if (!reviews_.count(s.word)) reviewQueue_.push_back(s.word);
    if (reviewQueue_.empty()) return;
    reviewTotal_ = int(reviewQueue_.size());
    reviewAdded_ = reviewSkipped_ = reviewRejected_ = 0;
    reviewState_ = "running";
    reviewText_ = "Starting…";
    nextBatch();
}

void ImeStore::nextBatch() {
    if (reviewQueue_.empty()) {
        std::string text;
        if (!reviewAdded_ && !reviewSkipped_ && !reviewRejected_) text = "Nothing to decide.";
        else {
            text = "Added " + std::to_string(reviewAdded_) + ", left " + std::to_string(reviewSkipped_) + " for you.";
            if (reviewRejected_)
                text += " " + std::to_string(reviewRejected_) + (reviewRejected_ == 1 ? " was" : " were") + " already in the dictionary.";
        }
        endReview(true, text);
        return;
    }
    const size_t n = std::min(kReviewBatch, reviewQueue_.size());
    std::vector<std::string> batch(reviewQueue_.begin(), reviewQueue_.begin() + ptrdiff_t(n));
    reviewQueue_.erase(reviewQueue_.begin(), reviewQueue_.begin() + ptrdiff_t(n));
    const int last = reviewTotal_ - int(reviewQueue_.size());
    reviewText_ = "Looking at words " + std::to_string(last - int(n) + 1) + "–" + std::to_string(last) + " of " +
                  std::to_string(reviewTotal_) + "…";

    std::string words = "[";
    for (const auto &w : batch) {
        std::string source;
        for (const auto &s : suggestions_)
            if (s.word == w) source = s.source;
        if (words.size() > 1) words += ",";
        words += "{\"word\":" + stillwater::json::quote(w) + ",\"how\":" +
                 stillwater::json::quote(source == "undo" ? "the user undid autocorrect's change to it" : "typed on several days") + "}";
    }
    words += "]";
    const std::string prompt =
        "You are curating the personal spelling dictionary of one person: a surgeon who also writes software (Linux, Qt/QML, C++, "
        "Wayland, web tooling). Below are lowercase words their autocorrect noticed as they wrote in the language \"" + words_.language() + "\". For each decide: "
        "\"add\" = a real word, medical or technical term, product/tool/command name or abbreviation they plausibly meant "
        "exactly as spelled; \"skip\" = a typo, misspelling, run-together or garbled word, or anything doubtful. "
        "Be conservative: adding a typo makes autocorrect stop fixing it. For \"skip\", the reason says what it was "
        "probably meant to be. Do not use any tools and do not read any files. Reply with only one JSON object: "
        "{\"words\":[{\"word\":\"...\",\"verdict\":\"add\"|\"skip\",\"reason\":\"at most 8 words\"}]} "
        "covering every word exactly once.\n\nWords: " + words;

    std::string cwd = env("XDG_RUNTIME_DIR");
    if (cwd.empty()) cwd = "/tmp";
    batch_ = batch;
    reviewDone_ = false;
    const std::vector<std::string> argv = agentArgv(prompt);
    if (argv.empty()) {
        endReview(false, "No CLI agent configured.");
        return;
    }
    reviewThread_ = std::thread([this, argv, cwd] {
        reviewRun_ = run(argv, cwd, 4 * 60 * 1000, &reviewPid_);
        reviewDone_ = true;
        signal();
    });
}

void ImeStore::finishBatch(const std::vector<std::string> &batch, const Run &r) {
    const std::string text = r.exited && r.code == 0 ? r.out : std::string();
    const std::string error = !r.started ? "the helper couldn't start" : lastLine(r.err);
    // One JSON object; a sentence or a code fence around it is tolerated.
    const size_t from = text.find('{'), to = text.rfind('}');
    stillwater::json::Value o;
    if (from != std::string::npos && to != std::string::npos && to > from) o = stillwater::json::parse(text.substr(from, to - from + 1));
    const stillwater::json::Value *answers = o.isObject() ? o.get("words") : nullptr;
    if (!answers || !answers->isArray() || answers->a.empty()) {
        endReview(false, error.empty() ? "The helper's answer wasn't usable." : "The helper failed: " + error);
        return;
    }
    // Only this batch's words count, each once; a word left out stays undecided.
    std::set<std::string> done;
    for (const auto &a : answers->a) {
        if (!a.isObject()) continue;
        const std::string word = a.str("word"), verdict = a.str("verdict");
        if (std::find(batch.begin(), batch.end(), word) == batch.end() || done.count(word)) continue;
        if (verdict == "add") {
            done.insert(word);
            // Already in the personal or the general dictionary: nothing to
            // add, so the suggestion is rejected (agy isn't told).
            if (known(word) != Known::No) {
                ++reviewRejected_;
                reject(word);
                continue;
            }
            reviews_[word] = "";
            ++reviewAdded_;
            accept(word);
        } else if (verdict == "skip") {
            done.insert(word);
            std::string reason = trim(a.str("reason"));
            std::replace_if(reason.begin(), reason.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
            if (reason.size() > 80) reason.resize(80);
            if (reason.empty()) reason = "Looks like a typo";
            reviews_[word] = reason;
            ++reviewSkipped_;
        }
    }
    saveReviews();
    refresh(true);
    nextBatch();
}

void ImeStore::endReview(bool ok, const std::string &text) {
    reviewQueue_.clear();
    reviewState_ = ok ? "done" : "failed";
    reviewText_ = text;
    // Words decided before a failure stay decided; say so.
    if (!ok && (reviewAdded_ || reviewSkipped_ || reviewRejected_))
        reviewText_ += " Added " + std::to_string(reviewAdded_) + " and left " + std::to_string(reviewSkipped_) + " before that.";
}

// ── medical vocabulary ──

void ImeStore::setMedical(bool on) {
    if (medicalThread_.joinable() || on == medical_) return;
    const std::string script = dataDir_ + "/install-medical-dict.sh";
    if (!executable(script)) {
        medicalError_ = "The medical dictionary installer isn't installed — run build.sh.";
        return;
    }
    medicalError_.clear();
    medicalTarget_ = on;
    medicalDone_ = false;
    std::vector<std::string> argv{script};
    if (!on) argv.push_back("--remove");
    medicalThread_ = std::thread([this, argv] {
        medicalRun_ = run(argv, {}, 10 * 60 * 1000, &medicalPid_);
        medicalDone_ = true;
        signal();
    });
}

bool ImeStore::take() {
    uint64_t n;
    while (read(wakeFd_, &n, sizeof n) > 0) {}
    bool changed = false;
    if (reviewDone_.exchange(false)) {
        reviewThread_.join();
        finishBatch(batch_, reviewRun_);
        changed = true;
    }
    if (medicalDone_.exchange(false)) {
        medicalThread_.join();
        const Run &r = medicalRun_;
        if (!r.exited || r.code != 0) {
            const std::string output = trim(r.out + r.err);
            medicalError_ = output.find("curl") != std::string::npos ? "Couldn't download the medical dictionary — check your connection."
                            : output.empty() ? "The medical dictionary installer failed."
                                             : lastLine(output);
        }
        // New vocabulary: the general check reloads with it.
        unloadGeneral();
        refresh(true);
        changed = true;
    }
    if (transferDone_.exchange(false)) {
        transferThread_.join();
        if (!transferCancelled_) {
            if (!transferError_.empty()) {
                transferOk_ = false;
                transferNote_ = transferError_;
            } else if (transferKind_ == TransferKind::ExportWords) {
                const auto rep = exportWords(transferPath_);
                transferOk_ = rep.ok;
                transferNote_ = rep.ok ? "Exported " + std::to_string(rep.count) + (rep.count == 1 ? " word." : " words.")
                                       : "Export failed: " + rep.error;
            } else if (transferKind_ == TransferKind::ExportRemoved) {
                const auto rep = exportRemoved(transferPath_);
                transferOk_ = rep.ok;
                transferNote_ = rep.ok ? "Exported " + std::to_string(rep.count) + (rep.count == 1 ? " removed word." : " removed words.")
                                       : "Export failed: " + rep.error;
            } else {
                const auto rep = importWords(transferPath_);
                transferOk_ = rep.ok;
                if (!rep.ok) {
                    transferNote_ = "Import failed: " + rep.error;
                } else {
                    transferNote_ = "Added " + std::to_string(rep.added) + (rep.added == 1 ? " word" : " words");
                    std::vector<std::string> skipped;
                    if (rep.duplicates) skipped.push_back(std::to_string(rep.duplicates) + " already known");
                    if (rep.skippedRemoved) skipped.push_back(std::to_string(rep.skippedRemoved) + " previously removed");
                    if (rep.invalid) skipped.push_back(std::to_string(rep.invalid) + " invalid");
                    if (!skipped.empty()) {
                        transferNote_ += " (skipped ";
                        for (size_t i = 0; i < skipped.size(); ++i) transferNote_ += (i ? ", " : "") + skipped[i];
                        transferNote_ += ")";
                    }
                    transferNote_ += ".";
                }
            }
        }
        changed = true;
    }
    return changed;
}

// Runs argv with stdout and stderr captured; killed after timeoutMs. On a
// worker thread: only fork-safe calls between fork and exec.
ImeStore::Run ImeStore::run(const std::vector<std::string> &argv, const std::string &cwd, int timeoutMs, std::atomic<int> *pidOut) {
    Run r;
    int out[2], err[2];
    if (pipe2(out, O_CLOEXEC) < 0) return r;
    if (pipe2(err, O_CLOEXEC) < 0) { close(out[0]); close(out[1]); return r; }
    std::vector<char *> args;
    for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) { close(out[0]); close(out[1]); close(err[0]); close(err[1]); return r; }
    if (pid == 0) {
        if (!cwd.empty() && chdir(cwd.c_str()) < 0) _exit(127);
        const int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        dup2(out[1], 1);
        dup2(err[1], 2);
        execvp(args[0], args.data());
        _exit(127);
    }
    pidOut->store(pid);
    close(out[1]);
    close(err[1]);
    r.started = true;
    timespec start{};
    clock_gettime(CLOCK_MONOTONIC, &start);
    pollfd fds[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
    int open = 2;
    bool killed = false;
    char buf[4096];
    while (open > 0) {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const long elapsed = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
        if (elapsed >= timeoutMs) { kill(pid, SIGKILL); killed = true; break; }
        const int ready = poll(fds, 2, int(std::min<long>(timeoutMs - elapsed, 1000)));
        if (ready < 0 && errno != EINTR) break;
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t got = read(fds[i].fd, buf, sizeof buf);
            if (got > 0) (i ? r.err : r.out).append(buf, size_t(got));
            else if (got == 0 || errno != EINTR) { close(fds[i].fd); fds[i].fd = -1; --open; }
        }
    }
    for (auto &f : fds)
        if (f.fd >= 0) close(f.fd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    pidOut->store(0);
    if (!killed && WIFEXITED(status)) {
        r.exited = true;
        r.code = WEXITSTATUS(status);
        if (r.code == 127 && r.out.empty() && r.err.empty()) r.started = false;
    }
    return r;
}

std::string md5Hex(const std::string &data) {
    // RFC 1321 MD5 (used solely for Chromium's Custom Dictionary.txt checksum_v1 footer).
    static constexpr uint32_t k[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391,
    };
    static constexpr uint32_t s[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21,
    };
    std::vector<uint8_t> msg(data.begin(), data.end());
    const uint64_t bitLen = uint64_t(msg.size()) * 8u;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(uint8_t((bitLen >> (8 * i)) & 0xffu));

    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; ++i) {
            const size_t p = off + size_t(i) * 4;
            w[i] = uint32_t(msg[p]) | (uint32_t(msg[p + 1]) << 8) | (uint32_t(msg[p + 2]) << 16) | (uint32_t(msg[p + 3]) << 24);
        }
        uint32_t a = h0, b = h1, c = h2, d = h3;
        for (uint32_t i = 0; i < 64; ++i) {
            uint32_t f = 0, g = 0;
            if (i < 16) { f = (b & c) | ((~b) & d); g = i; }
            else if (i < 32) { f = (d & b) | ((~d) & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | (~d)); g = (7 * i) % 16; }
            const uint32_t tmp = d;
            d = c;
            c = b;
            const uint32_t sum = a + f + k[i] + w[g];
            b = b + ((sum << s[i]) | (sum >> (32 - s[i])));
            a = tmp;
        }
        h0 += a; h1 += b; h2 += c; h3 += d;
    }
    const uint32_t h[4] = {h0, h1, h2, h3};
    static constexpr char hex[] = "0123456789abcdef";
    std::string out(32, '0');
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            const uint8_t byte = uint8_t((h[i] >> (8 * j)) & 0xffu);
            out[size_t(i * 8 + j * 2)] = hex[byte >> 4];
            out[size_t(i * 8 + j * 2 + 1)] = hex[byte & 0x0f];
        }
    }
    return out;
}

}  // namespace settings
