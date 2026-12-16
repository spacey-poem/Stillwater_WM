#include "vault_plugin.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/fx.hpp"
#include "ui/kit/media.hpp"
#include "ui/thumbnail.hpp"
#include "util/json.hpp"
#include "include/core/SkRRect.h"

#include <libsecret/secret.h>
#include "../digest.hpp"
#include "../fsguard.hpp"
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace files {

namespace fs = std::filesystem;
using namespace kit;

namespace {

inline uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}

constexpr int kPinRounds = 100000;
constexpr int kPinTries = 5;
constexpr const char *kPinsSecretKey = "files/vault-pins";

const SecretSchema *vaultSecretSchema() {
    static const SecretSchema s = {
        "org.myshell.Secret", SECRET_SCHEMA_NONE,
        {
            { "key", SECRET_SCHEMA_ATTRIBUTE_STRING },
            { nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING },
        },
        0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
    };
    return &s;
}

std::string base64Encode(const std::vector<uint8_t> &data) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const size_t rem = data.size() - i;
        uint32_t b = uint32_t(data[i]) << 16;
        if (rem > 1) b |= uint32_t(data[i + 1]) << 8;
        if (rem > 2) b |= uint32_t(data[i + 2]);
        out.push_back(tbl[(b >> 18) & 0x3F]);
        out.push_back(tbl[(b >> 12) & 0x3F]);
        out.push_back(rem > 1 ? tbl[(b >> 6) & 0x3F] : '=');
        out.push_back(rem > 2 ? tbl[b & 0x3F] : '=');
    }
    return out;
}

std::string base64Encode(const std::string &data) {
    std::vector<uint8_t> v(data.begin(), data.end());
    return base64Encode(v);
}

std::vector<uint8_t> base64Decode(const std::string &in) {
    std::vector<uint8_t> out;
    if (in.empty()) return out;
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    uint32_t buf = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=' || std::isspace(static_cast<unsigned char>(c))) continue;
        int v = val(c);
        if (v < 0) continue;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

std::string computePinHash(const std::string &pin, const std::vector<uint8_t> &salt) {
    std::vector<uint8_t> hash(32);
    if (digest::pbkdf2Sha256(pin, salt.data(), salt.size(), kPinRounds, hash.data(), hash.size())) {
        return base64Encode(hash);
    }
    return "";
}

std::string getRuntimeDir() {
    const char *r = std::getenv("XDG_RUNTIME_DIR");
    if (r && *r) return std::string(r);
    return "/tmp/myshell-" + std::to_string(::getuid());
}

std::string getHomeDir() {
    const char *h = std::getenv("HOME");
    return h ? std::string(h) : "/home";
}

bool isValidPin(const std::string &pin) {
    if (pin.size() != 4) return false;
    for (char c : pin) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// What myshell-vault's one line means for the person: "" when it opened. The line is "ok" or
// "error <code>: <message>" (password, missing, exists, old, damaged, mount, io); nothing at all
// means it never ran (127: not installed) or died before it answered.
std::string vaultProblem(const std::string &line, int waitStatus) {
    if (line.rfind("ok", 0) == 0) return "";
    if (line.rfind("error password", 0) == 0) return "Incorrect password.";
    if (line.rfind("error ", 0) == 0) {
        const size_t colon = line.find(':');
        std::string msg = colon == std::string::npos ? std::string() : line.substr(colon + 1);
        while (!msg.empty() && (msg.front() == ' ')) msg.erase(0, 1);
        while (!msg.empty() && (msg.back() == '\n' || msg.back() == ' ')) msg.pop_back();
        return msg.empty() ? "The vault couldn't be opened (" + line.substr(6, colon - 6) + ")." : msg;
    }
    if (WIFEXITED(waitStatus) && WEXITSTATUS(waitStatus) == 127)
        return "The vault helper (myshell-vault) isn't installed.";
    return "The vault helper quit without an answer.";
}

std::string stateBase() { return getHomeDir() + "/.local/share/myshell/vault/state"; }
std::string configDir() { return getHomeDir() + "/.config/myshell/vault"; }

std::string baseName(const std::string &path) {
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string parentDir(const std::string &path) {
    std::string p = path;
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const size_t s = p.rfind('/');
    return s == std::string::npos || s == 0 ? "/" : p.substr(0, s);
}

// Runs myshell-vault with the password on its stdin; "" when it said ok, else what to tell the person.
std::string runVault(const std::vector<std::string> &argv, const std::string &password) {
    int pipeStdin[2];
    if (::pipe(pipeStdin) != 0) return "The vault couldn't be opened (no pipe).";
    int pipeStdout[2];
    if (::pipe(pipeStdout) != 0) {
        ::close(pipeStdin[0]);
        ::close(pipeStdin[1]);
        return "The vault couldn't be opened (no pipe).";
    }
    pid_t pid = ::fork();
    if (pid == 0) {
        ::close(pipeStdin[1]);
        ::dup2(pipeStdin[0], STDIN_FILENO);
        ::close(pipeStdin[0]);
        ::close(pipeStdout[0]);
        ::dup2(pipeStdout[1], STDOUT_FILENO);
        ::close(pipeStdout[1]);
        std::vector<const char *> args;
        for (const std::string &a : argv) args.push_back(a.c_str());
        args.push_back(nullptr);
        ::execvp("myshell-vault", const_cast<char *const *>(args.data()));
        _exit(127);
    }
    ::close(pipeStdin[0]);
    ::close(pipeStdout[1]);
    if (pid < 0) {
        ::close(pipeStdin[1]);
        ::close(pipeStdout[0]);
        return "The vault helper couldn't be started.";
    }
    std::string payload = password + "\n";
    ssize_t written = ::write(pipeStdin[1], payload.data(), payload.size());
    (void)written;
    std::fill(payload.begin(), payload.end(), '\0');
    ::close(pipeStdin[1]);
    std::string line;
    char buf[256];
    for (ssize_t n; (n = ::read(pipeStdout[0], buf, sizeof buf)) > 0;) {
        line.append(buf, size_t(n));
        if (line.find('\n') != std::string::npos) break;
    }
    ::close(pipeStdout[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    return vaultProblem(line, status);
}

std::string bytesText(int64_t b) {
    char buf[32];
    if (b < 1024 * 1024) std::snprintf(buf, sizeof buf, "%lld KB", (long long)((b + 1023) / 1024));
    else if (b < 1024LL * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f MB", double(b) / (1024.0 * 1024));
    else std::snprintf(buf, sizeof buf, "%.2f GB", double(b) / (1024.0 * 1024 * 1024));
    return buf;
}

// Mounted file systems where a vault would sit on another machine: a suggestion each in Settings.
bool networkType(const std::string &type) {
    // (not gvfs's own mount: the shares are folders inside it, each one a suggestion of its own)
    for (const char *prefix : {"nfs", "cifs", "smb", "fuse.sshfs", "fuse.rclone", "9p", "davfs",
                               "fuse.s3fs", "afs", "ceph"})
        if (type.rfind(prefix, 0) == 0) return true;
    return false;
}

}  // namespace

VaultPlugin::VaultPlugin() {
    loadFolderLocations();
    refreshMounts();
    refreshLocations();
    refreshStatuses();
    loadPinsFromStore();
    loadSettings();
}

VaultPlugin::~VaultPlugin() { joinOpThread(); }

// ── Settings ──

void VaultPlugin::loadSettings() {
    std::ifstream f(configDir() + "/settings.json");
    if (f.is_open()) {
        std::stringstream ss;
        ss << f.rdbuf();
        const auto root = stillwater::json::parse(ss.str());
        if (root.isObject()) {
            if (const auto *tv = root.get("thumbnails"); tv && tv->kind == stillwater::json::Value::Bool) keepThumbnails_ = tv->b;
            if (const auto *iv = root.get("idle"); iv && iv->kind == stillwater::json::Value::Number) idleLockMinutes_ = int(iv->n);
        }
    }
    stillwater::ui::ThumbnailCache::setVaultThumbnailsEnabled(keepThumbnails_);
}

void VaultPlugin::saveSettings() const {
    std::error_code ec;
    fs::create_directories(configDir(), ec);
    std::ofstream f(configDir() + "/settings.json");
    if (f.is_open())
        f << "{\n  \"thumbnails\": " << (keepThumbnails_ ? "true" : "false") << ",\n  \"idle\": " << idleLockMinutes_ << "\n}\n";
}

void VaultPlugin::pushSettings() {
    saveSettings();
    stillwater::ui::ThumbnailCache::setVaultThumbnailsEnabled(keepThumbnails_);
    if (keepThumbnails_) stillwater::ui::ThumbnailCache::retryMisses();
    const std::string val = "thumbnails=" + std::to_string(keepThumbnails_ ? 1 : 0) + ";idle=" + std::to_string(idleLockMinutes_);
    for (const auto &[key, on] : mountedCache_)
        if (on) ::setxattr(mountPointFor(key).c_str(), "user.myshell.vault.settings", val.c_str(), val.size(), 0);
}

// ── Where vaults are ──

std::string VaultPlugin::mountPointFor(const std::string &key) const {
    const std::string base = getRuntimeDir() + "/myshell-vault";
    return key.empty() ? base : base + "/" + key;
}

std::string VaultPlugin::stateDirFor(const std::string &key) const { return stateBase() + "/" + key; }

std::string VaultPlugin::driveMountFor(const std::string &email) const {
    return getRuntimeDir() + "/myshell-drive/" + email;
}

std::vector<std::string> VaultPlugin::driveAccounts() const {
    // Mounted now (not merely configured): the vault is looked for only in a Drive that's there.
    std::vector<std::string> out;
    const std::string base = getRuntimeDir() + "/myshell-drive/";
    for (const auto &m : fsguard::mounts())
        if (m.type == "fuse.myshell-drive" && m.root.rfind(base, 0) == 0 && m.root.find('/', base.size()) == std::string::npos)
            out.push_back(m.root.substr(base.size()));
    std::sort(out.begin(), out.end());
    return out;
}

bool VaultPlugin::hasVaultAt(const std::string &folder) {
    const uint64_t now = monoMs();
    const auto it = vaultAtCache_.find(folder);
    if (it != vaultAtCache_.end() && now - it->second.first < 5000) return it->second.second;
    const std::string file = folder + "/vault.enc";
    const bool there = fsguard::call(folder, false, [file] {
        struct stat st{};
        return ::stat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode);
    });
    vaultAtCache_[folder] = {now, there};
    return there;
}

void VaultPlugin::refreshMounts() {
    mountedCache_.clear();
    const std::string base = mountPointFor("") + "/";
    for (const auto &m : fsguard::mounts())
        if (m.type == "fuse.myshell-vault" && m.root.rfind(base, 0) == 0) mountedCache_[m.root.substr(base.size())] = true;
}

void VaultPlugin::refreshLocations() {
    std::vector<VaultLocation> out;
    driveAccounts_ = driveAccounts();
    for (const std::string &email : driveAccounts_) {
        VaultLocation loc;
        loc.key = email;
        loc.source = driveMountFor(email) + "/vault";
        loc.label = email;
        loc.drive = true;
        loc.remote = true;
        // Listed once there's a vault in it (or while one is unlocked)
        if (isMounted(email) || hasVaultAt(loc.source)) out.push_back(loc);
    }
    for (VaultLocation loc : folderLocations_) {
        loc.remote = fsguard::remote(loc.source);
        loc.present = fsguard::call(loc.source, false, [s = loc.source] {
            struct stat st{};
            return ::stat(s.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        });
        out.push_back(loc);
    }
    locations_ = std::move(out);
}

void VaultPlugin::refreshStatuses() {
    std::map<std::string, VaultStatus> out;
    for (const VaultLocation &loc : locations_) {
        std::ifstream f(stateDirFor(loc.key) + "/status.json");
        if (!f.is_open()) continue;
        std::stringstream ss;
        ss << f.rdbuf();
        const auto j = stillwater::json::parse(ss.str());
        if (!j.isObject()) continue;
        VaultStatus s;
        auto flag = [&](const char *k) {
            const auto *v = j.get(k);
            return v && v->kind == stillwater::json::Value::Bool && v->b;
        };
        s.running = flag("running");
        // A process that died without saying so is no longer running.
        const int pid = int(j.num("pid", 0));
        if (s.running && (pid <= 0 || (::kill(pid, 0) != 0 && errno != EPERM))) s.running = false;
        if (!s.running) continue;
        s.mounted = flag("mounted");
        s.indexPending = flag("indexPending");
        s.failing = flag("failing");
        s.uploading = int(j.num("uploading", 0));
        s.adding = int(j.num("adding", 0));
        s.total = int64_t(j.num("total", 0));
        s.sent = int64_t(j.num("sent", 0));
        out[loc.key] = s;
    }
    statuses_ = std::move(out);
}

const VaultLocation *VaultPlugin::locationFor(const std::string &key) const {
    for (const VaultLocation &l : locations_)
        if (l.key == key) return &l;
    for (const VaultLocation &l : folderLocations_)
        if (l.key == key) return &l;
    return nullptr;
}

const VaultLocation *VaultPlugin::locationAt(const std::string &path) const {
    for (const VaultLocation &l : locations_) {
        const std::string mp = mountPointFor(l.key);
        if (path == mp || path.rfind(mp + "/", 0) == 0) return &l;
        if (path == "vault://" + l.key) return &l;
    }
    return nullptr;
}

bool VaultPlugin::isMounted(const std::string &key) const {
    const auto it = mountedCache_.find(key);
    return it != mountedCache_.end() && it->second;
}

VaultStatus VaultPlugin::statusOf(const std::string &key) const {
    const auto it = statuses_.find(key);
    return it == statuses_.end() ? VaultStatus{} : it->second;
}

std::string VaultPlugin::placeName(const VaultLocation &loc) const {
    if (loc.drive) return "Google Drive";
    return loc.remote ? "the network drive" : "the disk";
}

std::string VaultPlugin::sidebarName(const VaultLocation &loc) const {
    if (locations_.size() <= 1) return "Vault";
    return "Vault (" + loc.label + ")";
}

std::string VaultPlugin::progressLine(const VaultLocation &loc, const VaultStatus &s) const {
    if (!s.running) return "";
    std::string line;
    if (s.uploading > 0) {
        line = "Uploading " + std::to_string(s.uploading) + (s.uploading == 1 ? " file" : " files");
        if (s.total > 0) {
            const int pct = int(100.0 * double(std::min(s.sent, s.total)) / double(s.total));
            line += " · " + std::to_string(pct) + "% · " + bytesText(std::max<int64_t>(0, s.total - s.sent)) + " left";
        }
    } else if (s.adding > 0) {
        line = "Adding " + std::to_string(s.adding) + (s.adding == 1 ? " file" : " files");
    } else if (s.indexPending) {
        line = "Saving its list of files";
    }
    if (s.failing) line = (line.empty() ? std::string("Waiting") : line) + ": " + placeName(loc) + " isn't taking it yet, trying again";
    if (!s.mounted && !line.empty()) line = "Locked · " + line;
    return line;
}

// ── Folder vaults ──

void VaultPlugin::loadFolderLocations() {
    folderLocations_.clear();
    std::ifstream f(configDir() + "/locations.json");
    if (!f.is_open()) return;
    std::stringstream ss;
    ss << f.rdbuf();
    const auto root = stillwater::json::parse(ss.str());
    const auto *list = root.isObject() ? root.get("vaults") : nullptr;
    if (!list || list->kind != stillwater::json::Value::Array) return;
    for (const auto &v : list->a) {
        if (!v.isObject()) continue;
        VaultLocation loc;
        loc.key = v.str("key");
        loc.source = v.str("source");
        loc.label = v.str("label");
        if (loc.key.empty() || loc.source.empty() || loc.key.find('/') != std::string::npos || loc.key[0] == '.') continue;
        if (loc.label.empty()) loc.label = baseName(loc.source);
        folderLocations_.push_back(loc);
    }
}

void VaultPlugin::saveFolderLocations() const {
    stillwater::json::Value root;
    root.kind = stillwater::json::Value::Object;
    stillwater::json::Value list;
    list.kind = stillwater::json::Value::Array;
    for (const VaultLocation &l : folderLocations_) {
        stillwater::json::Value o;
        o.kind = stillwater::json::Value::Object;
        for (const auto &[k, val] : {std::pair<const char *, std::string>{"key", l.key}, {"source", l.source}, {"label", l.label}}) {
            stillwater::json::Value s;
            s.kind = stillwater::json::Value::String;
            s.s = val;
            o.o.emplace_back(k, std::move(s));
        }
        list.a.push_back(std::move(o));
    }
    root.o.emplace_back("vaults", std::move(list));
    std::error_code ec;
    fs::create_directories(configDir(), ec);
    const std::string path = configDir() + "/locations.json";
    {
        std::ofstream f(path + ".w");
        f << stillwater::json::dump(root) << "\n";
    }
    fs::rename(path + ".w", path, ec);
}

VaultLocation VaultPlugin::addFolderLocation(const std::string &source) {
    for (const VaultLocation &l : folderLocations_)
        if (l.source == source) return l;
    VaultLocation loc = makeFolderLocation(source);
    folderLocations_.push_back(loc);
    saveFolderLocations();
    refreshLocations();
    return loc;
}

VaultLocation VaultPlugin::makeFolderLocation(const std::string &source) const {
    VaultLocation loc;
    loc.source = source;
    // Named after the folder, or the one it's in when that's just "Vault"
    std::string name = baseName(source);
    std::string lower = name;
    for (char &c : lower) c = char(std::tolower((unsigned char)c));
    if (lower == "vault" || lower == ".vault") name = baseName(parentDir(source));
    loc.label = name.empty() || name == "/" ? "Vault" : name;
    std::string safe;
    for (char c : loc.label) safe += (c == '/' || std::isspace((unsigned char)c)) ? '-' : c;
    while (!safe.empty() && safe[0] == '.') safe.erase(0, 1);
    if (safe.size() > 40) safe.resize(40);
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : source) h = (h ^ c) * 1099511628211ull;
    char hex[12];
    std::snprintf(hex, sizeof hex, "%06llx", (unsigned long long)(h & 0xffffff));
    loc.key = (safe.empty() ? std::string("vault") : safe) + "-" + hex;
    loc.remote = fsguard::remote(parentDir(source));
    return loc;
}

void VaultPlugin::forgetFolderLocation(const std::string &key) {
    folderLocations_.erase(std::remove_if(folderLocations_.begin(), folderLocations_.end(),
                                          [&](const VaultLocation &l) { return l.key == key; }),
                           folderLocations_.end());
    saveFolderLocations();
    pins_.erase(key);
    savePinsToStore();
    refreshLocations();
}

std::string VaultPlugin::newVaultFolderIn(const std::string &folder) const {
    // An empty folder becomes the vault; otherwise a "Vault" folder in it.
    std::error_code ec;
    if (fs::is_directory(folder, ec) && fs::is_empty(folder, ec) && !ec) return folder;
    std::string candidate = folder + "/Vault";
    for (int n = 2; fs::exists(candidate, ec) && !(fs::is_directory(candidate, ec) && fs::is_empty(candidate, ec)); ++n)
        candidate = folder + "/Vault " + std::to_string(n);
    return candidate;
}

// ── PINs ──

namespace {
bool storePinsMap(const std::unordered_map<std::string, VaultPinEntry> &pins, std::string *errOut = nullptr) {
    stillwater::json::Value root;
    root.kind = stillwater::json::Value::Object;
    for (const auto &[em, e] : pins) {
        stillwater::json::Value obj;
        obj.kind = stillwater::json::Value::Object;
        stillwater::json::Value vSalt; vSalt.kind = stillwater::json::Value::String; vSalt.s = e.saltBase64;
        stillwater::json::Value vHash; vHash.kind = stillwater::json::Value::String; vHash.s = e.hashBase64;
        stillwater::json::Value vPass; vPass.kind = stillwater::json::Value::String; vPass.s = e.password;
        stillwater::json::Value vFails; vFails.kind = stillwater::json::Value::Number; vFails.n = double(e.fails);
        obj.o.emplace_back("salt", std::move(vSalt));
        obj.o.emplace_back("hash", std::move(vHash));
        obj.o.emplace_back("password", std::move(vPass));
        obj.o.emplace_back("fails", std::move(vFails));
        root.o.emplace_back(em, std::move(obj));
    }
    std::string b64 = base64Encode(stillwater::json::dump(root));
    GError *err = nullptr;
    gboolean ok = secret_password_store_sync(vaultSecretSchema(), SECRET_COLLECTION_DEFAULT, "Files: vault PINs", b64.c_str(),
                                             nullptr, &err, "key", kPinsSecretKey, nullptr);
    if (err) {
        if (errOut) *errOut = err->message ? err->message : "Keyring error";
        g_error_free(err);
        return false;
    }
    return ok == TRUE;
}
}  // namespace

void VaultPlugin::loadPinsFromStore() {
    GError *err = nullptr;
    gchar *b64 = secret_password_lookup_sync(vaultSecretSchema(), nullptr, &err, "key", kPinsSecretKey, nullptr);
    if (err) {
        g_error_free(err);
        return;  // keep what's in memory on a transient keyring error
    }
    pins_.clear();
    if (!b64) return;
    std::vector<uint8_t> dec = base64Decode(b64);
    secret_password_free(b64);
    std::string jsonText(dec.begin(), dec.end());
    if (jsonText.empty()) return;
    stillwater::json::Value root = stillwater::json::parse(jsonText);
    if (!root.isObject()) return;
    for (const auto &[key, val] : root.o) {
        if (!val.isObject()) continue;
        VaultPinEntry e;
        e.saltBase64 = val.str("salt");
        e.hashBase64 = val.str("hash");
        e.password = val.str("password");
        e.fails = static_cast<int>(val.num("fails", 0));
        if (!e.saltBase64.empty()) pins_[key] = std::move(e);
    }
}

bool VaultPlugin::savePinsToStore() { return storePinsMap(pins_); }

void VaultPlugin::removePin(const std::string &key) {
    pins_.erase(key);
    savePinsToStore();
    wake();
}

// ── The sidebar, the path, the details pane, the menu ──

std::vector<PlaceItem> VaultPlugin::sidebarPlaces() {
    std::vector<PlaceItem> out;
    for (const VaultLocation &loc : locations_) {
        PlaceItem p;
        p.id = "vault/" + loc.key;
        p.section = loc.drive ? "Cloud" : "Vaults";
        p.name = sidebarName(loc);
        const bool mounted = isMounted(loc.key);
        const VaultStatus s = statusOf(loc.key);
        p.icon = mounted ? "lock_open" : "lock";
        p.path = mounted ? mountPointFor(loc.key) : ("vault://" + loc.key);
        // A subtitle is a problem (shown in red): not a state
        if (!mounted && !loc.present) p.subtitle = "Not connected";
        else if (s.failing) p.subtitle = "Waiting to upload";
        p.busy = s.busy();
        p.ejectable = mounted;
        p.removable = false;
        out.push_back(std::move(p));
    }
    return out;
}

bool VaultPlugin::canHandle(const std::string &path) const { return path.rfind("vault:", 0) == 0; }

void VaultPlugin::openUnlock(const std::string &key) {
    overlayMode_ = OverlayMode::Unlock;
    overlayKey_ = key;
    overlayUsePin_ = pins_.count(key) && !pins_[key].hashBase64.empty();
    overlayPin_.clear();
    overlayNewPin_.clear();
    overlayPassword_.clear();
    overlayPassword2_.clear();
    overlayError_.clear();
    overlayWorking_ = false;
    overlayOpen_ = true;
    if (const VaultLocation *loc = locationFor(key); loc && !loc->present)
        overlayError_ = "Its folder isn't there: is " + placeName(*loc) + " connected?";
    wake();
}

void VaultPlugin::openSetPin(const std::string &key) {
    overlayMode_ = OverlayMode::SetPin;
    overlayKey_ = key;
    overlayUsePin_ = true;
    overlayPin_.clear();
    overlayNewPin_.clear();
    overlayError_.clear();
    overlayWorking_ = false;
    overlayOpen_ = true;
    wake();
}

void VaultPlugin::openCreate(const VaultLocation &loc) {
    overlayMode_ = OverlayMode::Create;
    overlayKey_ = loc.key;
    overlayLoc_ = loc;
    overlayUsePin_ = false;
    overlayPin_.clear();
    overlayNewPin_.clear();
    overlayPassword_.clear();
    overlayPassword2_.clear();
    overlayField_ = 0;
    overlayError_.clear();
    overlayWorking_ = false;
    overlayOpen_ = true;
    wake();
}

bool VaultPlugin::load(const std::string &path, bool) {
    std::string key;
    if (path.rfind("vault://", 0) == 0) key = path.substr(8);
    while (!key.empty() && key.back() == '/') key.pop_back();
    if (key.empty() && !locations_.empty()) key = locations_.front().key;
    if (key.empty()) return false;
    if (isMounted(key)) {
        navigate(mountPointFor(key));
        return true;
    }
    openUnlock(key);  // never past the PIN without it
    return true;
}

std::vector<Crumb> VaultPlugin::crumbs(const std::string &path) const {
    if (const VaultLocation *loc = locationAt(path)) return {{sidebarName(*loc), path}};
    return {{"Vault", "vault:///"}};
}

// Unlocked vaults, by the names the sidebar gives them, for the address bar and the navigation tree
std::vector<NamedRoot> VaultPlugin::namedRoots() const {
    std::vector<NamedRoot> out;
    for (const VaultLocation &l : locations_)  // Drive's and the folders' (refreshLocations merges them)
        if (isMounted(l.key)) out.push_back({mountPointFor(l.key), sidebarName(l), "lock_open"});
    return out;
}

void VaultPlugin::panelExtras(kit::Ui &ui, const FileItem &item, float &y, float panelX, float pad, float innerW) {
    const auto &P = ui.pal();
    const VaultLocation *loc = locationAt(item.path);
    if (!loc) return;
    fill(ui, {panelX + pad, y, innerW, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    y += 14.f;
    label(ui, "Encrypted vault", {panelX + pad, y, innerW, 20.f}, type::titleSmall, P.primary);
    y += 24.f;
    const bool mounted = isMounted(loc->key);
    const VaultStatus s = statusOf(loc->key);
    std::string where = loc->drive ? "In " + loc->label + "’s Google Drive" : "In " + loc->source;
    label(ui, where, {panelX + pad, y, innerW, 18.f}, type::bodySmall, P.colorOnSurfaceVariant);
    y += 20.f;
    const std::string line = progressLine(*loc, s);
    label(ui, line.empty() ? (mounted ? "Unlocked · everything is uploaded" : "Locked") : line, {panelX + pad, y, innerW, 18.f},
          type::bodySmall, s.failing ? P.errorColor : P.colorOnSurfaceVariant);
    y += 22.f;
    if (s.uploading > 0 && s.total > 0) {
        progressBar(ui, {panelX + pad, y, innerW, 4.f},
                    {.value = float(double(std::min(s.sent, s.total)) / double(s.total)), .key = "vault/panel/" + loc->key});
        y += 14.f;
    }
    if (mounted) {
        const float lw = pillButton(ui, "vault/act/lock", panelX + pad, y,
                                    {.text = "Lock vault", .icon = "lock", .variant = PillVariant::Tonal, .zoomHover = true});
        pillButton(ui, "vault/act/pin", panelX + pad + lw + 8.f, y,
                   {.text = pins_.count(loc->key) ? "Change PIN" : "Set a PIN", .icon = "password",
                    .variant = PillVariant::Outlined, .zoomHover = true});
        y += 34.f + 16.f;
    }
}

std::vector<MenuItem> VaultPlugin::contextMenuItems(const std::vector<std::string> &paths, const std::string &currentDir) {
    std::vector<MenuItem> items;
    for (const auto &p : paths)
        if (const VaultLocation *loc = (p.rfind("vault://", 0) == 0 ? locationFor(p.substr(8)) : locationAt(p))) {
            items.push_back({"vault/menu/lock", "Lock vault", "lock", "", false, false});
            if (isMounted(loc->key))
                items.push_back({"vault/menu/pin", pins_.count(loc->key) ? "Change PIN" : "Set a PIN", "password", "", false, false});
            return items;
        }
    if (const VaultLocation *loc = locationAt(currentDir)) {
        items.push_back({"vault/menu/lock", "Lock vault", "lock", "", false, false});
        if (isMounted(loc->key))
            items.push_back({"vault/menu/pin", pins_.count(loc->key) ? "Change PIN" : "Set a PIN", "password", "", false, false});
        return items;
    }
    // One folder (selected, or the one shown): open the vault in it, or make one there
    std::string target;
    if (paths.size() == 1) target = paths[0];
    else if (paths.empty()) target = currentDir;
    if (target.empty() || target[0] != '/' || target.rfind(getRuntimeDir() + "/myshell-vault", 0) == 0) return items;
    const bool isDir = fsguard::call(target, false, [target] {
        struct stat st{};
        return ::stat(target.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    });
    if (!isDir) return items;
    for (const VaultLocation &l : locations_)
        if (l.source == target) {
            if (!isMounted(l.key)) items.push_back({"vault/menu/unlock", "Unlock vault", "lock_open", "", false, false});
            return items;
        }
    if (hasVaultAt(target)) items.push_back({"vault/menu/open", "Open vault", "lock_open", "", false, false});
    else items.push_back({"vault/menu/make", "Make a vault here", "enhanced_encryption", "", false, false});
    return items;
}

bool VaultPlugin::executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) {
    std::string target = paths.size() == 1 ? paths[0] : currentDir;
    if (actionId == "vault/menu/lock" || actionId == "vault/act/lock") {
        const VaultLocation *loc = nullptr;
        for (const auto &p : paths)
            if ((loc = locationAt(p))) break;
        if (!loc) loc = locationAt(currentDir);
        if (loc) lock(loc->key);
        else
            for (const auto &[key, on] : mountedCache_)
                if (on) lock(key);
        navigate("recent:///");
        wake();
        return true;
    }
    if (actionId == "vault/menu/unlock") {
        for (const VaultLocation &l : locations_)
            if (l.source == target) openUnlock(l.key);
        return true;
    }
    if (actionId == "vault/menu/open") {
        const VaultLocation loc = addFolderLocation(target);
        openUnlock(loc.key);
        return true;
    }
    if (actionId == "vault/menu/make") {
        VaultLocation loc;
        loc.source = newVaultFolderIn(target);
        loc.label = baseName(loc.source);
        loc.remote = fsguard::remote(target);
        openCreate(loc);
        return true;
    }
    if (actionId == "vault/act/pin" || actionId == "vault/menu/pin") {
        const VaultLocation *loc = nullptr;
        for (const auto &p : paths)
            if ((loc = locationAt(p))) break;
        if (!loc) loc = locationAt(currentDir);
        if (!loc) return false;
        openSetPin(loc->key);
        return true;
    }
    return false;
}

// ── Each frame ──

void VaultPlugin::joinOpThread() {
    if (opThread_.joinable()) opThread_.join();
}

void VaultPlugin::tick() {
    std::optional<OpResult> done;
    {
        std::lock_guard<std::mutex> lock(opMu_);
        if (opResult_.has_value()) {
            done = std::move(opResult_);
            opResult_.reset();
        }
    }
    if (done.has_value()) {
        joinOpThread();
        overlayWorking_ = false;
        if (done->pinsChanged) pins_ = std::move(done->updatedPins);
        if (done->ok) {
            if (done->created && !overlayLoc_.drive) addFolderLocation(overlayLoc_.source);
            mountedCache_[done->key] = true;
            lastMountCheck_ = monoMs();  // the mount list is read again only once it has it
            // For "Set a PIN" this session (the keyring gets it only with a PIN)
            if (!done->password.empty()) sessionPasswords_[done->key] = std::move(done->password);
            refreshLocations();
            overlayOpen_ = false;
            overlayPin_.clear();
            overlayPassword_.clear();
            overlayPassword2_.clear();
            stillwater::ui::ThumbnailCache::retryMisses();
            navigate(mountPointFor(done->key));
        } else {
            if (done->switchToPassword) overlayUsePin_ = false;
            overlayPin_.clear();
            overlayError_ = done->error;
        }
        wake();
    }

    const uint64_t now = monoMs();
    if (now >= lastMountCheck_ + 2000) {
        lastMountCheck_ = now;
        refreshMounts();
    }
    if (now >= lastLocationCheck_ + 5000) {
        lastLocationCheck_ = now;
        refreshLocations();
    }
    if (now >= lastStatusCheck_ + 1000) {
        lastStatusCheck_ = now;
        const auto before = statuses_;
        refreshStatuses();
        if (statuses_ != before) wake();
    }
}

// ── Unlocking, making, locking ──

void VaultPlugin::startUnlockAsync(const std::string &key, const std::string &secret, bool usePin) {
    joinOpThread();
    overlayWorking_ = true;
    overlayError_.clear();
    wake();

    const VaultLocation *loc = locationFor(key);
    if (!loc) {
        overlayWorking_ = false;
        overlayError_ = "This vault isn't there any more.";
        return;
    }
    auto pinsCopy = pins_;
    const std::string mp = mountPointFor(key);
    const std::string state = stateDirFor(key);
    std::vector<std::string> argv = {"myshell-vault", "--source", loc->source, "--mountpoint", mp, "--state-dir", state,
                                     "--idle-lock", std::to_string(idleLockMinutes_), "--name", sidebarName(*loc)};
    if (keepThumbnails_) argv.push_back("--thumbnails");
    auto spawnMount = [mp, state, argv](const std::string &password) {
        std::error_code ec;
        fs::create_directories(mp, ec);
        fs::create_directories(state, ec);
        return runVault(argv, password);
    };

    opThread_ = std::thread([this, key, secret, usePin, pinsCopy = std::move(pinsCopy), spawnMount]() mutable {
        OpResult res;
        res.key = key;
        if (!usePin) {
            res.error = spawnMount(secret);
            res.ok = res.error.empty();
            if (res.ok) res.password = secret;
        } else {
            auto it = pinsCopy.find(key);
            if (it == pinsCopy.end() || it->second.hashBase64.empty()) {
                res.switchToPassword = true;
                res.error = "No PIN set: enter password.";
            } else {
                auto salt = base64Decode(it->second.saltBase64);
                const std::string calcHash = computePinHash(secret, salt);
                const bool match = !calcHash.empty() && calcHash.size() == it->second.hashBase64.size() &&
                                   digest::constantTimeCompare(calcHash.data(), it->second.hashBase64.data(), calcHash.size()) == 0;
                if (match) {
                    bool keyringOk = true;
                    if (it->second.fails > 0) {
                        it->second.fails = 0;
                        std::string errStr;
                        keyringOk = storePinsMap(pinsCopy, &errStr);
                        if (!keyringOk) res.error = "Keyring error: " + errStr;
                        else {
                            res.pinsChanged = true;
                            res.updatedPins = pinsCopy;
                        }
                    }
                    if (keyringOk) {
                        res.error = spawnMount(it->second.password);
                        res.ok = res.error.empty();
                        if (res.error == "Incorrect password.") res.error = "Vault password is no longer valid.";
                    }
                } else {
                    it->second.fails++;
                    if (it->second.fails >= kPinTries) {
                        pinsCopy.erase(it);
                        storePinsMap(pinsCopy);
                        res.pinsChanged = true;
                        res.updatedPins = pinsCopy;
                        res.switchToPassword = true;
                        res.error = "Too many wrong PINs: enter password.";
                    } else {
                        std::string errStr;
                        if (!storePinsMap(pinsCopy, &errStr)) {
                            res.error = "Wrong PIN (could not update keyring).";
                        } else {
                            res.pinsChanged = true;
                            res.updatedPins = pinsCopy;
                            const int left = kPinTries - it->second.fails;
                            res.error = "Wrong PIN. " + std::to_string(left) + (left == 1 ? " try left." : " tries left.");
                        }
                    }
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(opMu_);
            opResult_ = std::move(res);
        }
        wake();
    });
}

void VaultPlugin::startCreateAsync() {
    joinOpThread();
    // A folder vault's key and name now; it joins the list once it's made (tick).
    if (!overlayLoc_.drive) overlayLoc_ = makeFolderLocation(overlayLoc_.source);
    const VaultLocation loc = overlayLoc_;
    overlayWorking_ = true;
    overlayError_.clear();
    wake();
    std::string password = overlayPassword_;
    const std::string key = loc.key;
    overlayKey_ = key;
    const std::string mp = mountPointFor(key);
    const std::string state = stateDirFor(key);
    const std::string name = locations_.empty() ? std::string("Vault") : "Vault (" + loc.label + ")";
    std::vector<std::string> argv = {"myshell-vault", "--source", loc.source, "--mountpoint", mp, "--state-dir", state,
                                     "--idle-lock", std::to_string(idleLockMinutes_), "--name", name, "--create"};
    if (keepThumbnails_) argv.push_back("--thumbnails");
    opThread_ = std::thread([this, key, argv, mp, state, password]() mutable {
        std::error_code ec;
        fs::create_directories(mp, ec);
        fs::create_directories(state, ec);
        OpResult res;
        res.key = key;
        res.created = true;
        res.error = runVault(argv, password);
        res.ok = res.error.empty();
        if (res.ok) res.password = password;
        std::fill(password.begin(), password.end(), '\0');
        {
            std::lock_guard<std::mutex> lock(opMu_);
            opResult_ = std::move(res);
        }
        wake();
    });
}

bool VaultPlugin::lock(const std::string &key) {
    const std::string mp = mountPointFor(key);
    bool unmounted = false;
    pid_t pid = ::fork();
    if (pid == 0) {
        ::execlp("fusermount3", "fusermount3", "-u", mp.c_str(), nullptr);
        _exit(1);
    }
    if (pid > 0) {
        int status = 0;
        if (::waitpid(pid, &status, 0) > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) unmounted = true;
    }
    refreshMounts();
    if (unmounted) {
        mountedCache_[key] = false;
        if (auto sp = sessionPasswords_.find(key); sp != sessionPasswords_.end()) {
            std::fill(sp->second.begin(), sp->second.end(), '\0');
            sessionPasswords_.erase(sp);
        }
        stillwater::ui::ThumbnailCache::retryMisses();
    }
    return !isMounted(key);
}

// ── The dialog: unlock, a PIN, a new vault ──

void VaultPlugin::renderOverlay(kit::Ui &ui, float winW, float winH) {
    if (!overlayOpen_) return;
    const auto &P = ui.pal();

    const Box scrim{0.f, 0.f, winW, winH};
    fill(ui, scrim, 0.f, fade(P.scrim, 0.40f));
    ui.hit("vault/scrim", scrim, 0, kClick);

    const bool create = overlayMode_ == OverlayMode::Create;
    const float cardW = create ? 420.f : 380.f;
    const float cardH = create ? 360.f : overlayUsePin_ ? 320.f : 290.f;
    const float cardX = std::round((winW - cardW) / 2.f);
    const float cardY = std::round((winH - cardH) / 2.f);
    const Box cardBox{cardX, cardY, cardW, cardH};

    fx::glow(ui, SkRRect::MakeRectXY(cardBox.sk(), radiusLg, radiusLg), stillwater::ui::Rgba{0.f, 0.f, 0.f, 0.32f}, 16.f);
    fill(ui, cardBox, radiusLg, P.windowCard);
    stroke(ui, cardBox, radiusLg, 1.f, fade(P.outlineVariant, 0.5f));
    ui.hit("vault/card", cardBox, 0, kNoHover);

    glyph(ui, create ? "enhanced_encryption" : "lock", cardBox.cx(), cardY + 36.f, 32, P.primary);
    const char *title = overlayMode_ == OverlayMode::SetPin ? "Vault PIN" : create ? "New vault" : "Unlock vault";
    text(ui, title, cardBox.cx(), midBaseline(ui, type::titleMedium, cardY + 60.f, 24.f), type::titleMedium, P.colorOnSurface,
         Align::Center);
    std::string sub;
    if (create) sub = overlayLoc_.drive ? "In " + overlayLoc_.label + "’s Google Drive" : overlayLoc_.source;
    else if (const VaultLocation *loc = locationFor(overlayKey_)) sub = loc->drive ? loc->label : loc->source;
    else sub = overlayKey_;
    label(ui, sub, {cardX + 24.f, cardY + 80.f, cardW - 48.f, 18.f}, type::bodySmall, fade(P.colorOnSurfaceVariant, 0.8f),
          Align::Center);

    float curY = cardY + 115.f;
    auto passwordBox = [&](const std::string &id, float yy, const std::string &value, const char *placeholder, bool focused) {
        const Box box{cardBox.x + 36.f, yy, cardBox.w - 72.f, 40.f};
        fill(ui, box, radiusSm, P.surfaceContainerLowest);
        stroke(ui, box, radiusSm, focused ? 1.5f : 1.f, focused ? P.primary : fade(P.outlineVariant, 0.8f));
        ui.hit(id, box, 0, kClick);
        const std::string masked(value.size(), '*');
        if (masked.empty())
            text(ui, placeholder, box.x + 12.f, midBaseline(ui, type::bodyMedium, box.y, box.h), type::bodyMedium,
                 fade(P.colorOnSurfaceVariant, 0.5f));
        else
            text(ui, masked, box.x + 12.f, midBaseline(ui, type::bodyMedium, box.y, box.h), type::bodyMedium, P.colorOnSurface);
    };

    if (create) {
        passwordBox("vault/dlg/pw1", curY, overlayPassword_, "A password for the vault", overlayField_ == 0);
        curY += 48.f;
        passwordBox("vault/dlg/pw2", curY, overlayPassword2_, "The same again", overlayField_ == 1);
        curY += 52.f;
        lines(ui, wrap(ui, "Keep it somewhere safe: without it nothing in the vault can be read, by anyone.", type::bodySmall,
                       cardBox.w - 72.f, 2),
              cardBox.x + 36.f, curY + 12.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant);
    } else if (overlayUsePin_) {
        const float dotSize = 16.f, dotGap = 18.f;
        const float dotsStartX = cardBox.cx() - (4 * dotSize + 3 * dotGap) / 2.f;
        for (int i = 0; i < 4; ++i) {
            const Box dotBox{dotsStartX + float(i) * (dotSize + dotGap), curY, dotSize, dotSize};
            if (int(overlayPin_.size()) > i) fill(ui, dotBox, dotSize / 2.f, P.primary);
            else stroke(ui, dotBox, dotSize / 2.f, 2.f, fade(P.outlineVariant, 0.8f));
        }
        curY += 34.f;
        const char *pinHint = overlayMode_ == OverlayMode::SetPin
                                  ? (overlayNewPin_.empty() ? "Enter new 4-digit PIN" : "Confirm new 4-digit PIN")
                                  : "Type your 4-digit PIN";
        text(ui, pinHint, cardBox.cx(), midBaseline(ui, type::labelSmall, curY, 16.f), type::labelSmall,
             fade(P.colorOnSurfaceVariant, 0.65f), Align::Center);
        curY += 28.f;
        if (overlayMode_ == OverlayMode::Unlock)
            pillButton(ui, "vault/dlg/use_password", cardBox.cx() - 65.f, curY,
                       {.text = "Use password", .variant = PillVariant::Text, .compact = true, .zoomHover = true});
    } else {
        passwordBox("vault/dlg/pw1", curY, overlayPassword_, "The vault's password", true);
        curY += 50.f;
        if (pins_.count(overlayKey_))
            pillButton(ui, "vault/dlg/use_pin", cardBox.cx() - 50.f, curY,
                       {.text = "Use PIN", .variant = PillVariant::Text, .compact = true, .zoomHover = true});
    }

    if (!overlayError_.empty())
        label(ui, overlayError_, {cardX + 20.f, cardY + cardH - 74.f, cardW - 40.f, 30.f}, type::labelSmall, P.errorColor,
              Align::Center);

    const float btnY = cardY + cardH - 46.f;
    pillButton(ui, "vault/dlg/cancel", cardBox.x + 32.f, btnY, {.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true});
    const bool canGo = create ? (!overlayPassword_.empty() && !overlayPassword2_.empty())
                              : overlayUsePin_ ? overlayPin_.size() == 4 : !overlayPassword_.empty();
    const char *primaryLabel = overlayMode_ == OverlayMode::SetPin ? (overlayNewPin_.empty() ? "Next" : "Save PIN")
                               : create ? (overlayWorking_ ? "Making…" : "Make vault")
                                        : (overlayWorking_ ? "Opening…" : "Unlock");
    PillSpec primary{.text = primaryLabel, .variant = PillVariant::Filled, .zoomHover = true, .enabled = canGo && !overlayWorking_};
    pillButton(ui, "vault/dlg/unlock", cardBox.right() - 32.f - pillWidth(ui, primary), btnY, primary);
}

bool VaultPlugin::handleOverlayEvent(const kit::Event &e, bool) {
    if (!overlayOpen_) return false;
    auto close = [this] {
        overlayOpen_ = false;
        overlayPin_.clear();
        overlayNewPin_.clear();
        overlayPassword_.clear();
        overlayPassword2_.clear();
        wake();
    };
    if (e.is("vault/scrim") || e.is("vault/dlg/cancel")) {
        if (!overlayWorking_) close();
        return true;
    }
    if (overlayWorking_) return true;
    if (e.is("vault/dlg/pw1") || e.is("vault/dlg/pw2")) {
        overlayField_ = e.is("vault/dlg/pw2") ? 1 : 0;
        wake();
        return true;
    }
    if (e.is("vault/dlg/use_password") && overlayMode_ == OverlayMode::Unlock) {
        overlayUsePin_ = false;
        overlayPin_.clear();
        overlayError_.clear();
        wake();
        return true;
    }
    if (e.is("vault/dlg/use_pin") && overlayMode_ == OverlayMode::Unlock) {
        overlayUsePin_ = true;
        overlayPassword_.clear();
        overlayError_.clear();
        wake();
        return true;
    }
    if (!e.is("vault/dlg/unlock")) return true;  // modal: everything else is eaten

    if (overlayMode_ == OverlayMode::Create) {
        if (overlayPassword_.empty() || overlayPassword2_.empty()) return true;
        if (overlayPassword_ != overlayPassword2_) {
            overlayError_ = "The two passwords aren't the same.";
            overlayPassword2_.clear();
            overlayField_ = 1;
        } else if (overlayPassword_.size() < 8) {
            overlayError_ = "Use at least 8 characters: it's all that stands between the vault and anyone with the drive.";
        } else {
            startCreateAsync();
        }
        wake();
        return true;
    }
    if (overlayMode_ == OverlayMode::SetPin) {
        if (!isValidPin(overlayPin_)) return true;
        if (overlayNewPin_.empty()) {
            overlayNewPin_ = overlayPin_;
            overlayPin_.clear();
            overlayError_.clear();
            wake();
            return true;
        }
        if (overlayPin_ != overlayNewPin_) {
            overlayPin_.clear();
            overlayNewPin_.clear();
            overlayError_ = "PINs didn't match. Try again.";
            wake();
            return true;
        }
        auto it = pins_.find(overlayKey_);
        if (it == pins_.end() || it->second.password.empty()) {
            const auto sp = sessionPasswords_.find(overlayKey_);
            if (sp == sessionPasswords_.end()) {
                overlayPin_.clear();
                overlayNewPin_.clear();
                overlayError_ = "Lock the vault and unlock it with its password first.";
                wake();
                return true;
            }
            it = pins_.emplace(overlayKey_, VaultPinEntry{}).first;
            it->second.password = sp->second;
        }
        std::vector<uint8_t> salt(16);
        if (!digest::randomBytes(salt.data(), salt.size())) {
            overlayError_ = "Could not generate a PIN salt.";
            overlayPin_.clear();
            overlayNewPin_.clear();
            wake();
            return true;
        }
        it->second.saltBase64 = base64Encode(salt);
        it->second.hashBase64 = computePinHash(overlayPin_, salt);
        it->second.fails = 0;
        if (!savePinsToStore()) {
            overlayError_ = "Could not save the PIN to the keyring.";
            overlayPin_.clear();
            overlayNewPin_.clear();
            wake();
            return true;
        }
        close();
        return true;
    }
    if (overlayUsePin_) {
        if (overlayPin_.size() == 4) startUnlockAsync(overlayKey_, overlayPin_, true);
    } else if (!overlayPassword_.empty()) {
        startUnlockAsync(overlayKey_, overlayPassword_, false);
    }
    return true;
}

bool VaultPlugin::key(uint32_t sym, uint32_t, const std::string &utf8) {
    if (!overlayOpen_) return false;
    if (overlayWorking_) return true;
    std::string &field = overlayMode_ == OverlayMode::Create && overlayField_ == 1 ? overlayPassword2_ : overlayPassword_;
    if (sym == XKB_KEY_Escape) {
        overlayOpen_ = false;
        overlayPin_.clear();
        overlayNewPin_.clear();
        overlayPassword_.clear();
        overlayPassword2_.clear();
        wake();
        return true;
    }
    if (sym == XKB_KEY_Tab && overlayMode_ == OverlayMode::Create) {
        overlayField_ = 1 - overlayField_;
        wake();
        return true;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (overlayMode_ == OverlayMode::Create && overlayField_ == 0 && overlayPassword2_.empty()) {
            overlayField_ = 1;
            wake();
            return true;
        }
        kit::Event ev;
        ev.id = "vault/dlg/unlock";
        ev.kind = kit::Event::Click;
        handleOverlayEvent(ev, true);
        return true;
    }
    if (sym == XKB_KEY_BackSpace) {
        std::string &f = overlayUsePin_ && overlayMode_ != OverlayMode::Create ? overlayPin_ : field;
        if (!f.empty()) {
            // a whole UTF-8 character
            do f.pop_back();
            while (!f.empty() && (static_cast<unsigned char>(f.back()) & 0xC0) == 0x80);
            overlayError_.clear();
            wake();
        }
        return true;
    }
    if (overlayUsePin_ && overlayMode_ != OverlayMode::Create) {
        if (sym >= XKB_KEY_0 && sym <= XKB_KEY_9 && overlayPin_.size() < 4) {
            overlayPin_.push_back(static_cast<char>('0' + (sym - XKB_KEY_0)));
            overlayError_.clear();
            if (overlayPin_.size() == 4) {
                kit::Event ev;
                ev.id = "vault/dlg/unlock";
                ev.kind = kit::Event::Click;
                handleOverlayEvent(ev, true);
            } else {
                wake();
            }
        }
        return true;
    }
    if (!utf8.empty() && static_cast<unsigned char>(utf8[0]) >= 32) {
        field += utf8;
        overlayError_.clear();
        wake();
    }
    return true;
}

bool VaultPlugin::textInput(const std::string &text) {
    if (!overlayOpen_) return false;
    if (overlayWorking_ || text.empty()) return true;
    if (overlayUsePin_ && overlayMode_ != OverlayMode::Create) {
        for (char c : text)
            if (c >= '0' && c <= '9' && overlayPin_.size() < 4) overlayPin_.push_back(c);
        if (overlayPin_.size() == 4) {
            kit::Event ev;
            ev.id = "vault/dlg/unlock";
            ev.kind = kit::Event::Click;
            handleOverlayEvent(ev, true);
        } else {
            wake();
        }
        return true;
    }
    (overlayMode_ == OverlayMode::Create && overlayField_ == 1 ? overlayPassword2_ : overlayPassword_) += text;
    overlayError_.clear();
    wake();
    return true;
}

// ── Settings > Vault ──

void VaultPlugin::confirmChangePassword() {
    if (changePwKey_.empty()) return;
    if (newPwEdit_.text.empty()) {
        changePwError_ = "Type a new password.";
        wake();
        return;
    }
    if (newPwEdit_.text != repeatPwEdit_.text) {
        changePwError_ = "The new passwords don’t match.";
        wake();
        return;
    }
    changePwError_.clear();
    changePwWorking_ = true;
    wake();
    const std::string root = mountPointFor(changePwKey_);
    std::string val = currentPwEdit_.text + '\0' + newPwEdit_.text;
    const int r = ::setxattr(root.c_str(), "user.myshell.vault.password", val.data(), val.size(), 0);
    const int err = errno;
    std::fill(val.begin(), val.end(), '\0');
    changePwWorking_ = false;
    if (r != 0) {
        changePwError_ = err == EACCES ? "The current password isn't right." : "The vault couldn't change its password.";
        changePwSuccess_.clear();
    } else {
        if (auto it = pins_.find(changePwKey_); it != pins_.end()) {
            it->second.password = newPwEdit_.text;
            savePinsToStore();
        }
        changePwOpen_ = false;
        changePwError_.clear();
        changePwSuccess_ = "Password changed. Other computers ask for the new one next time they unlock.";
        currentPwEdit_.clear(0);
        newPwEdit_.clear(0);
        repeatPwEdit_.clear(0);
    }
    wake();
}

void VaultPlugin::renderSettingsPage(kit::Ui &ui, const std::string &pageId, kit::Box b, float scrollY) {
    if (pageId != "vault") return;
    const auto &P = ui.pal();
    const float pad = 24.f;
    const float contentW = std::min(b.w - pad * 2.f, 640.f);
    const float x = b.x + pad;
    float y = b.y + pad - scrollY;

    label(ui, "Vault", {x, y, contentW - 80.f, 28.f}, type::titleLarge, P.colorOnSurface);
    label(ui, "v" + version(), {x + contentW - 80.f, y + 4.f, 80.f, 20.f}, type::labelSmall, fade(P.colorOnSurfaceVariant, 0.75f),
          Align::Right);
    y += 34.f;

    const bool drive = !driveAccounts_.empty();
    const std::string desc =
        drive ? "A vault is a folder in your Google Drive whose files are encrypted on this computer before they’re uploaded. "
                "Unlocked, it’s an ordinary folder under Cloud in the sidebar; locked, Drive holds only scrambled pieces."
              : "A vault is a folder whose files are encrypted on this computer before they’re written to it. Put it on a "
                "network drive (NFS, SMB, sshfs, rclone) or any disk: unlocked, it’s an ordinary folder in the sidebar; "
                "locked, the drive holds only scrambled pieces.";
    y = lines(ui, wrap(ui, desc, type::bodyMedium, contentW, 4), x, y + 15.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 14.f;

    std::string unlockedKey;
    for (const VaultLocation &loc : locations_) {
        const bool mounted = isMounted(loc.key);
        if (mounted && unlockedKey.empty()) unlockedKey = loc.key;
        const VaultStatus s = statusOf(loc.key);
        const std::string line = progressLine(loc, s);
        const bool bar = s.uploading > 0 && s.total > 0;
        const float cardH = bar ? 78.f : 64.f;
        const Box cardBox{x, y, contentW, cardH};
        fill(ui, cardBox, ui.shapeRadius(64.f), P.windowCard);
        glyph(ui, mounted ? "lock_open" : "lock", x + 30.f, y + 32.f, 24.f, mounted ? P.primary : P.colorOnSurfaceVariant);
        const float textX = x + 54.f;
        const float textW = contentW - 300.f;
        label(ui, loc.drive ? loc.label + " · Google Drive" : loc.label, {textX, y + 12.f, textW, 22.f}, type::bodyLarge,
              P.colorOnSurface);
        const bool pinned = pins_.count(loc.key) > 0 && !pins_.at(loc.key).hashBase64.empty();
        std::string st = !line.empty() ? line
                         : mounted     ? "Unlocked"
                         : !loc.present ? "Not connected: " + loc.source
                         : pinned       ? "Locked · PIN set"
                                        : "Locked";
        if (line.empty() && !loc.drive && loc.present) st += " · " + loc.source;
        label(ui, st, {textX, y + 34.f, textW, 18.f}, type::bodySmall, s.failing || (!mounted && !loc.present) ? P.errorColor : P.colorOnSurfaceVariant);
        if (bar)
            progressBar(ui, {textX, y + 60.f, contentW - 54.f - 18.f, 4.f},
                        {.value = float(double(std::min(s.sent, s.total)) / double(s.total)), .key = "vault/settings/" + loc.key});

        float rightBtnX = x + contentW - 12.f;
        PillSpec actionSpec{.text = mounted ? "Lock" : "Unlock", .variant = PillVariant::Text, .compact = true, .zoomHover = true,
                            .enabled = mounted || loc.present};
        rightBtnX -= pillWidth(ui, actionSpec);
        pillButton(ui, (mounted ? "vault/settings/lock/" : "vault/settings/unlock/") + loc.key, rightBtnX, y + 16.f, actionSpec);
        rightBtnX -= 8.f;
        if (mounted) {
            PillSpec setPinSpec{.text = pinned ? "Change PIN" : "Set a PIN", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            rightBtnX -= pillWidth(ui, setPinSpec);
            pillButton(ui, "vault/settings/set_pin/" + loc.key, rightBtnX, y + 16.f, setPinSpec);
            rightBtnX -= 8.f;
        }
        if (pinned) {
            PillSpec pinSpec{.text = "Remove PIN", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            rightBtnX -= pillWidth(ui, pinSpec);
            pillButton(ui, "vault/settings/remove_pin/" + loc.key, rightBtnX, y + 16.f, pinSpec);
            rightBtnX -= 8.f;
        }
        if (!loc.drive && !mounted) {
            PillSpec forgetSpec{.text = "Forget", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            rightBtnX -= pillWidth(ui, forgetSpec);
            pillButton(ui, "vault/settings/forget/" + loc.key, rightBtnX, y + 16.f, forgetSpec);
        }
        y += cardH + 12.f;
    }

    // Where a new vault can go: each Google Drive without one; else the network drives mounted now
    for (const std::string &email : driveAccounts_) {
        if (locationFor(email)) continue;
        pillButton(ui, "vault/settings/create/" + email, x, y,
                   {.text = "Make a vault in " + email, .icon = "enhanced_encryption", .variant = PillVariant::Tonal,
                    .zoomHover = true});
        y += 48.f;
    }
    if (!drive) {
        int shown = 0;
        for (const auto &m : fsguard::mounts()) {
            if (!networkType(m.type)) continue;
            bool known = false;
            for (const VaultLocation &l : locations_)
                if (l.source.rfind(m.root, 0) == 0) known = true;
            if (known) continue;
            if (shown++ == 0) {
                label(ui, "On a network drive", {x, y, contentW, 20.f}, type::titleSmall, P.colorOnSurface);
                y += 26.f;
            }
            const std::string existing = hasVaultAt(m.root + "/Vault") ? m.root + "/Vault" : hasVaultAt(m.root + "/vault") ? m.root + "/vault" : "";
            label(ui, m.root + "  (" + m.type + ")", {x, y + 6.f, contentW - 200.f, 20.f}, type::bodyMedium, P.colorOnSurface);
            pillButton(ui, (existing.empty() ? "vault/settings/makeat/" : "vault/settings/openat/") + (existing.empty() ? m.root : existing),
                       x + contentW - 180.f, y,
                       {.text = existing.empty() ? "Make a vault here" : "Open its vault", .variant = PillVariant::Tonal,
                        .compact = true, .zoomHover = true});
            y += 40.f;
        }
        if (shown) y += 6.f;
    }

    // Any folder, typed
    label(ui, drive ? "A vault in another folder" : "A vault in any folder", {x, y, contentW, 20.f}, type::titleSmall, P.colorOnSurface);
    y += 26.f;
    textField(ui, "vault/settings/path", {x, y, contentW - 190.f, 36.f}, pathEdit_,
              {.placeholder = "/mnt/share/Vault", .focused = settingsFocus_ == 4});
    std::string typed = pathEdit_.text;
    if (typed.rfind("~/", 0) == 0) typed = getHomeDir() + typed.substr(1);
    while (typed.size() > 1 && typed.back() == '/') typed.pop_back();
    const bool typedVault = !typed.empty() && typed[0] == '/' && hasVaultAt(typed);
    pillButton(ui, "vault/settings/pathgo", x + contentW - 180.f, y + 2.f,
               {.text = typedVault ? "Open vault" : "Make a vault here", .variant = PillVariant::Tonal, .compact = true,
                .zoomHover = true, .enabled = !typed.empty() && typed[0] == '/'});
    y += 40.f;
    label(ui, pathError_.empty() ? "Or right-click a folder in Files: Make a vault here, or Open vault." : pathError_,
          {x, y, contentW, 18.f}, type::bodySmall, pathError_.empty() ? fade(P.colorOnSurfaceVariant, 0.8f) : P.errorColor);
    y += 30.f;

    if (!unlockedKey.empty()) {
        const VaultLocation *ul = locationFor(unlockedKey);
        const float cardH = changePwOpen_ ? 210.f : 56.f;
        const Box pwBox{x, y, contentW, cardH};
        fill(ui, pwBox, ui.shapeRadius(cardH), P.windowCard);
        label(ui, "Password of " + (ul ? ul->label : unlockedKey), {x + 18.f, y + 16.f, contentW - 180.f, 22.f}, type::bodyLarge,
              P.colorOnSurface);
        pillButton(ui, "vault/settings/pw/toggle/" + unlockedKey, x + contentW - 140.f, y + 12.f,
                   {.text = changePwOpen_ ? "Cancel" : "Change password", .variant = PillVariant::Text, .compact = true,
                    .zoomHover = true});
        if (!changePwOpen_ && !changePwSuccess_.empty())
            label(ui, changePwSuccess_, {x + 18.f, y + 36.f, contentW - 36.f, 16.f}, type::bodySmall, P.primary);
        if (changePwOpen_) {
            float fieldY = y + 48.f;
            const float fieldW = contentW - 36.f;
            textField(ui, "vault/settings/pw/current", {x + 18.f, fieldY, fieldW, 36.f}, currentPwEdit_,
                      {.placeholder = "Current password", .password = true, .focused = settingsFocus_ == 1});
            fieldY += 40.f;
            textField(ui, "vault/settings/pw/new", {x + 18.f, fieldY, fieldW, 36.f}, newPwEdit_,
                      {.placeholder = "New password", .password = true, .focused = settingsFocus_ == 2});
            fieldY += 40.f;
            textField(ui, "vault/settings/pw/repeat", {x + 18.f, fieldY, fieldW, 36.f}, repeatPwEdit_,
                      {.placeholder = "New password again", .password = true, .focused = settingsFocus_ == 3});
            fieldY += 42.f;
            if (!changePwError_.empty())
                label(ui, changePwError_, {x + 18.f, fieldY, fieldW - 100.f, 20.f}, type::bodySmall, P.errorColor);
            pillButton(ui, "vault/settings/pw/confirm", x + contentW - 110.f, fieldY - 4.f,
                       {.text = changePwWorking_ ? "Changing…" : "Change", .variant = PillVariant::Filled, .compact = true,
                        .zoomHover = true, .enabled = !changePwWorking_});
        }
        y += cardH + 16.f;
    }

    y += 12.f;
    fill(ui, {x, y, contentW, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    y += 16.f;
    label(ui, "Keep thumbnails in the vault", {x, y, contentW - 60.f, 22.f}, type::bodyLarge, P.colorOnSurface);
    toggleSwitch(ui, "vault/settings/toggle_thumbs", x + contentW - 50.f, y, keepThumbnails_);
    y += 24.f;
    y = lines(ui,
              wrap(ui,
                   "Pictures, videos and documents put in the vault get a small preview, encrypted beside the file, so "
                   "folders show what’s in them without downloading it.",
                   type::bodySmall, contentW - 60.f, 3),
              x, y + 13.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant) + 16.f;
    label(ui, "Lock the vault", {x, y, 160.f, 22.f}, type::bodyLarge, P.colorOnSurface);
    float optX = x + 160.f;
    struct IdleOpt {
        int mins;
        const char *label;
    };
    const IdleOpt opts[] = {{5, "5 min"}, {15, "15 min"}, {60, "1 hour"}, {0, "Never"}};
    for (const auto &opt : opts) {
        PillSpec ps{.text = opt.label, .variant = idleLockMinutes_ == opt.mins ? PillVariant::Filled : PillVariant::Text,
                    .compact = true, .zoomHover = true};
        const float w = pillWidth(ui, ps);
        pillButton(ui, "vault/settings/idle/" + std::to_string(opt.mins), optX, y - 4.f, ps);
        optX += w + 8.f;
    }
}

bool VaultPlugin::handleSettingsEvent(const kit::Event &e, const std::string &pageId) {
    if (pageId != "vault") return false;
    std::string tail;
    if (e.under("vault/settings/unlock/", &tail)) {
        openUnlock(tail);
        return true;
    }
    if (e.under("vault/settings/lock/", &tail)) {
        lock(tail);
        wake();
        return true;
    }
    if (e.under("vault/settings/set_pin/", &tail)) {
        openSetPin(tail);
        return true;
    }
    if (e.under("vault/settings/remove_pin/", &tail)) {
        removePin(tail);
        return true;
    }
    if (e.under("vault/settings/forget/", &tail)) {
        forgetFolderLocation(tail);
        wake();
        return true;
    }
    if (e.under("vault/settings/create/", &tail)) {
        VaultLocation loc;
        loc.key = tail;
        loc.source = driveMountFor(tail) + "/vault";
        loc.label = tail;
        loc.drive = loc.remote = true;
        openCreate(loc);
        return true;
    }
    if (e.under("vault/settings/makeat/", &tail)) {
        VaultLocation loc;
        loc.source = newVaultFolderIn(tail);
        loc.label = baseName(loc.source);
        loc.remote = fsguard::remote(tail);
        openCreate(loc);
        return true;
    }
    if (e.under("vault/settings/openat/", &tail)) {
        openUnlock(addFolderLocation(tail).key);
        return true;
    }
    if (e.is("vault/settings/path")) {
        settingsFocus_ = 4;
        wake();
        return true;
    }
    if (e.is("vault/settings/pathgo")) {
        std::string typed = pathEdit_.text;
        if (typed.rfind("~/", 0) == 0) typed = getHomeDir() + typed.substr(1);
        while (typed.size() > 1 && typed.back() == '/') typed.pop_back();
        pathError_.clear();
        if (typed.empty() || typed[0] != '/') return true;
        if (hasVaultAt(typed)) {
            openUnlock(addFolderLocation(typed).key);
        } else {
            std::error_code ec;
            const std::string parent = fs::is_directory(typed, ec) ? typed : parentDir(typed);
            if (!fs::is_directory(parent, ec)) {
                pathError_ = parent + " isn't there.";
            } else {
                VaultLocation loc;
                // A folder that's there: a vault in it (itself when empty); one that isn't: made there
                loc.source = fs::is_directory(typed, ec) ? newVaultFolderIn(typed) : typed;
                loc.label = baseName(loc.source);
                loc.remote = fsguard::remote(parent);
                openCreate(loc);
            }
        }
        pathEdit_.clear(0);
        settingsFocus_ = 0;
        wake();
        return true;
    }
    if (e.is("vault/settings/toggle_thumbs")) {
        keepThumbnails_ = !keepThumbnails_;
        pushSettings();
        wake();
        return true;
    }
    if (e.under("vault/settings/idle/", &tail)) {
        idleLockMinutes_ = std::atoi(tail.c_str());
        pushSettings();
        wake();
        return true;
    }
    if (e.under("vault/settings/pw/toggle/", &tail)) {
        changePwKey_ = tail;
        changePwOpen_ = !changePwOpen_;
        changePwError_.clear();
        changePwSuccess_.clear();
        settingsFocus_ = changePwOpen_ ? 1 : 0;
        wake();
        return true;
    }
    for (const auto &[id, f] : {std::pair{"vault/settings/pw/current", 1}, {"vault/settings/pw/new", 2}, {"vault/settings/pw/repeat", 3}})
        if (e.is(id)) {
            settingsFocus_ = f;
            wake();
            return true;
        }
    if (e.is("vault/settings/pw/confirm")) {
        confirmChangePassword();
        return true;
    }
    return false;
}

bool VaultPlugin::settingsKey(uint32_t sym, uint32_t mods, const std::string &, const std::string &pageId) {
    if (pageId != "vault" || settingsFocus_ == 0) return false;
    if (settingsFocus_ == 4) {
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            kit::Event ev;
            ev.id = "vault/settings/pathgo";
            ev.kind = kit::Event::Click;
            handleSettingsEvent(ev, pageId);
            return true;
        }
        if (sym == XKB_KEY_Escape) {
            settingsFocus_ = 0;
            wake();
            return true;
        }
        if (pathEdit_.key(sym, mods, 0)) {
            pathError_.clear();
            wake();
            return true;
        }
        return false;
    }
    if (!changePwOpen_) return false;
    if (sym == XKB_KEY_Tab) {
        settingsFocus_ = (settingsFocus_ % 3) + 1;
        wake();
        return true;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        confirmChangePassword();
        return true;
    }
    kit::LineEdit *active = settingsFocus_ == 1 ? &currentPwEdit_ : settingsFocus_ == 2 ? &newPwEdit_ : &repeatPwEdit_;
    if (active->key(sym, mods, 0)) {
        changePwError_.clear();
        wake();
        return true;
    }
    return false;
}

bool VaultPlugin::settingsTextInput(const std::string &text, const std::string &pageId) {
    if (pageId != "vault" || settingsFocus_ == 0) return false;
    if (settingsFocus_ == 4) {
        pathEdit_.insert(text, 0);
        pathError_.clear();
        wake();
        return true;
    }
    if (!changePwOpen_) return false;
    kit::LineEdit *active = settingsFocus_ == 1 ? &currentPwEdit_ : settingsFocus_ == 2 ? &newPwEdit_ : &repeatPwEdit_;
    active->insert(text, 0);
    changePwError_.clear();
    wake();
    return true;
}

}  // namespace files
