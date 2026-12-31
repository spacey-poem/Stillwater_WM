#include "plugins/wasm_plugin.hpp"

#include "net.hpp"
#include "plugins/storage_client.hpp"
#include "spawn.hpp"
#include "ui/kit/controls.hpp"
#include "util/json.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace files {
namespace {

namespace fs = std::filesystem;
namespace plugins = stillwater::plugins;
namespace draw = stillwater::plugins::draw;

swr_str S(std::string_view v) {
    return {v.data(), v.size()};
}

std::string fromBuf(swr_buf &b) {
    std::string s = b.ptr ? std::string(b.ptr, b.len) : std::string();
    swr_buf_free(&b);
    return s;
}

// "" without one: no mounts then (never a folder others can write in).
std::string runtimeDir() {
    const char *x = std::getenv("XDG_RUNTIME_DIR");
    return x && *x == '/' ? x : "";
}

std::string mountBase() {
    const std::string r = runtimeDir();
    return r.empty() ? std::string() : r + "/myshell-drive";
}

constexpr std::string_view kMountType = "fuse.myshell-drive";

std::string homeDir() {
    if (const char *h = std::getenv("HOME"); h && *h) return h;
    return "/tmp";
}

std::string cacheBaseDir() {
    if (const char *c = std::getenv("XDG_CACHE_HOME"); c && *c) return std::string(c) + "/myshell/drive";
    return homeDir() + "/.cache/myshell/drive";
}

std::string configBaseDir() {
    if (const char *c = std::getenv("XDG_CONFIG_HOME"); c && *c) return std::string(c) + "/myshell/drive";
    return homeDir() + "/.config/myshell/drive";
}

std::string findMountHelper(const std::string &helper) {
    if (helper != "myshell-drive") return {};
    const char *candidates[] = {
        "/usr/local/bin/myshell-drive",
        "/usr/bin/myshell-drive",
    };
    for (const char *p : candidates) {
        if (::access(p, X_OK) == 0) return p;
    }
    std::string local = homeDir() + "/.local/bin/myshell-drive";
    if (::access(local.c_str(), X_OK) == 0) return local;
    return {};
}

void writeStartError(const std::string &id, const std::string &code, const std::string &msg) {
    std::error_code ec;
    std::string dir = cacheBaseDir() + "/" + id;
    fs::create_directories(dir, ec);
    std::ofstream out(dir + "/start-error", std::ios::trunc);
    if (out) out << code << "\n" << msg << "\n";
}

void clearStartError(const std::string &id) {
    std::error_code ec;
    fs::remove(cacheBaseDir() + "/" + id + "/start-error", ec);
}

std::string readStartError(const std::string &id) {
    std::ifstream in(cacheBaseDir() + "/" + id + "/start-error");
    if (!in) return {};
    std::string code, msg;
    std::getline(in, code);
    std::getline(in, msg);
    if (code.empty() && msg.empty()) return {};
    return code + "\n" + msg;
}

// /proc/self/mounts' first field after the device writes a space, tab, newline and backslash as \\ooo;
// a mount point of ours has none of them (cloud::validMountpoint).
bool isPathMounted(const std::string &path) {
    std::ifstream mounts("/proc/self/mounts");
    std::string line;
    while (std::getline(mounts, line)) {
        std::istringstream iss(line);
        std::string dev, mp, type;
        if (iss >> dev >> mp >> type && mp == path && type == kMountType) return true;
    }
    return false;
}

void lockVaultsOnMount(const std::string &mp) {
    std::string vaultDir = runtimeDir() + "/myshell-vault";
    std::error_code ec;
    if (!fs::is_directory(vaultDir, ec)) return;
    std::string prefix = mp;
    if (!prefix.empty() && prefix.back() != '/') prefix += '/';

    std::string vaultBin = findExecutable("myshell-vault");
    if (vaultBin.empty()) {
        std::string local = homeDir() + "/.local/bin/myshell-vault";
        if (::access(local.c_str(), X_OK) == 0) vaultBin = local;
    }
    if (vaultBin.empty()) return;

    for (const auto &entry : fs::directory_iterator(vaultDir, ec)) {
        std::string statusPath = entry.path().string() + "/status.json";
        std::string raw;
        if (!plugins::readFile(statusPath, raw, 64 * 1024)) continue;
        auto j = stillwater::json::parse(raw);
        if (!j.isObject()) continue;
        std::string cipher = j.str("cipher");
        if (cipher.rfind(prefix, 0) != 0 && cipher != mp) continue;
        std::string id = j.str("id");
        if (id.empty()) id = entry.path().filename().string();
        std::string res;
        runWait({vaultBin, "lock", id}, &res);
    }
}

bool unmountPath(const std::string &mp, std::string &err) {
    lockVaultsOnMount(mp);
    std::string out;
    if (runWait({"fusermount3", "-u", mp}, &out) == 0) return true;
    if (runWait({"fusermount", "-u", mp}, &out) == 0) return true;
    if (!isPathMounted(mp)) return true;
    err = out.empty() ? "could not unmount" : out;
    return false;
}

WasmFilesPlugin *ownerFrom(void *ctx) {
    return static_cast<WasmFilesPlugin *>(static_cast<draw::Owner *>(ctx));
}

void cbLog(void *ctx, uint32_t level, swr_str msg) {
    ownerFrom(ctx)->log(int(level), std::string(msg.ptr, msg.len));
}

uint64_t cbNowMs(void *) {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

int32_t cbOpenUrl(void *ctx, swr_str url, swr_out *err) {
    std::string msg;
    if (!ownerFrom(ctx)->openUrl(std::string_view(url.ptr, url.len), msg)) {
        swr_out_str(err, S(msg));
        return -1;
    }
    return 0;
}

int32_t cbFilesHost(void *ctx, uint32_t op, const swr_str *args, size_t nArgs, uint32_t limit,
                    swr_out *out, swr_out *err) {
    return ownerFrom(ctx)->handleFilesHost(op, args, nArgs, limit, out, err);
}

} // namespace

WasmFilesPlugin::WasmFilesPlugin(plugins::Package pkg,
                                 uint32_t grantedPerms,
                                 std::vector<plugins::NetRule> netRules)
    : pkg_(std::move(pkg)),
      grantedPerms_(grantedPerms),
      netRules_(std::move(netRules)),
      startTime_(std::chrono::steady_clock::now()),
      claims_(fs::path(plugins::dataDir(pkg_.manifest.id)).parent_path().string(), pkg_.manifest.id) {
    id_ = pkg_.manifest.id;
    displayName_ = pkg_.manifest.name.empty() ? id_ : pkg_.manifest.name;
    settings_ = std::make_unique<plugins::SettingsStore>(
        pkg_.manifest, plugins::settingsPath(pkg_.manifest.id));
    settings_->load();
    if (!netRules_.empty()) {
        std::string cacheDir = plugins::dataDir(pkg_.manifest.id) + "/http-cache";
        net_ = std::make_unique<swapp::Net>(netRules_, pkg_.manifest.id, cacheDir);
    }
    initHostCallbacks();
    {
        plugins::EnabledList enabled;
        enabled.load();
        if (enabled.classChanged(pkg_)) {
            const std::string was = enabled.pluginClass(pkg_.manifest.id);
            const std::string now = plugins::packageClass(pkg_.manifest, pkg_.system);
            loadError_ = "class changed (" + was + " -> " + now + "): open Settings > Plugins to wipe its storage and continue, or remove it and preserve its storage";
            std::fprintf(stderr, "files-neo: refused WASM plugin %s: %s\n", pkg_.manifest.id.c_str(), loadError_.c_str());
            return;
        }
        if (enabled.pluginClass(pkg_.manifest.id).empty()) {
            const std::string cls = plugins::packageClass(pkg_.manifest, pkg_.system);
            if (!cls.empty()) enabled.setPluginClass(pkg_.manifest.id, cls), enabled.save();
        }
    }
    loadWasm();
}

WasmFilesPlugin::~WasmFilesPlugin() {
    shuttingDown_.store(true);
    oauth_.stop();
    {
        std::vector<std::thread> threads;
        {
            std::lock_guard<std::mutex> lk(helperMu_);
            threads = std::move(helperThreads_);
        }
        for (auto &t : threads) {
            if (t.joinable()) t.join();
        }
    }
    pages_.clear();
    if (plugin_) {
        swr_plugin_free(plugin_);
        plugin_ = nullptr;
        draw::Owner::p = nullptr;
    }
    ::explicit_bzero(kvKey_, sizeof kvKey_);
    haveKvKey_ = false;
}

void WasmFilesPlugin::initHostCallbacks() {
    host_.struct_size = sizeof(swr_host);
    draw::fillCallbacks(host_);
    host_.log = &cbLog;
    host_.open_url = &cbOpenUrl;
    host_.files_host = &cbFilesHost;

    host_.timer_start = [](void *ctx, uint32_t ms, int32_t repeat) -> uint32_t {
        auto *self = ownerFrom(ctx);
        uint32_t tid = self->nextTimerId_++;
        auto due = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        self->timers_.push_back({tid, ms, repeat != 0, due});
        return tid;
    };
    host_.timer_cancel = [](void *ctx, uint32_t id) {
        auto *self = ownerFrom(ctx);
        std::erase_if(self->timers_, [id](const Timer &t) { return t.id == id; });
    };

    host_.settings_get = [](void *ctx, swr_str key, swr_out *out) -> int32_t {
        auto *self = ownerFrom(ctx);
        if (!self->settings_) return 0;
        auto v = self->settings_->get(std::string_view(key.ptr, key.len));
        if (!v) return 0;
        swr_value sv{};
        sv.kind = uint32_t(v->kind);
        sv.boolean = v->b ? 1 : 0;
        sv.integer = v->i;
        sv.number = v->n;
        sv.text = S(v->s);
        swr_out_value(out, &sv);
        return 1;
    };
    host_.settings_set = [](void *ctx, swr_str key, const swr_value *v, swr_out *err) -> int32_t {
        auto *self = ownerFrom(ctx);
        if (!self->settings_ || !v) {
            swr_out_str(err, S("no settings store"));
            return -1;
        }
        plugins::Value pv;
        pv.kind = plugins::Value::Kind(v->kind);
        pv.b = v->boolean != 0;
        pv.i = v->integer;
        pv.n = v->number;
        pv.s = std::string(v->text.ptr, v->text.len);
        std::string msg = self->settings_->set(std::string_view(key.ptr, key.len), pv);
        if (!msg.empty()) {
            swr_out_str(err, S(msg));
            return -1;
        }
        return 0;
    };

    host_.http = [](void *ctx, const swr_http_call *call, swr_out *out, swr_out *err) -> int32_t {
        auto *self = ownerFrom(ctx);
        if (!self->net_ || !call) {
            swr_out_str(err, S("network permission not granted"));
            return -1;
        }
        return self->net_->call(*call, out, err);
    };

    host_.clipboard = [](void *ctx, uint32_t op, swr_bytes data, swr_out *, swr_out *err) -> int32_t {
        if (op == SWR_CLIP_WRITE_TEXT) {
            ownerFrom(ctx)->copyText(std::string(reinterpret_cast<const char *>(data.ptr), data.len));
            return 0;
        }
        swr_out_str(err, S("unsupported clipboard operation"));
        return -1;
    };
    host_.storage_key = [](void *ctx, uint8_t *out) -> int32_t {
        if (!out) return 0;
        auto *self = ownerFrom(ctx);
        if (!self->haveKvKey_) {
            const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
            if (now < self->kvRetryAt_) return 0;
            std::string why;
            if (!stillwater::storage::kvKey(self->pkg_.manifest.id, false, self->kvKey_, why)) {
                self->kvRetryAt_ = now + 10000;
                return 0;
            }
            self->haveKvKey_ = true;
        }
        std::memcpy(out, self->kvKey_, sizeof self->kvKey_);
        return 1;
    };
}

void WasmFilesPlugin::loadWasm() {
    std::string wasmPath = pkg_.dir + "/" + pkg_.manifest.filesPart;
    std::string dataDir = plugins::dataDir(pkg_.manifest.id);
    std::string assetsDir = pkg_.dir + "/assets";

    swr_plugin_config cfg{};
    cfg.struct_size = sizeof(swr_plugin_config);
    cfg.id = S(pkg_.manifest.id);
    cfg.world = SWR_WORLD_FILES_PLUGIN;
    cfg.wasm_path = S(wasmPath);
    cfg.data_dir = S(dataDir);
    cfg.assets_dir = S(assetsDir);
    cfg.permissions = grantedPerms_;
    cfg.memory_mib = pkg_.manifest.memoryMiB;
    cfg.deadline_ms = pkg_.manifest.callMs ? pkg_.manifest.callMs : 250;

    // What the compile service made ahead: compiling it here costs time, and memory for as long as Files runs.
    swr_set_compiled_dir(S("/var/cache/stillwater-wasm"));
    swr_buf err{};
    plugin_ = swr_plugin_load(&cfg, &host_, static_cast<draw::Owner *>(this), &err);
    if (!plugin_) {
        loadError_ = fromBuf(err);
        std::fprintf(stderr, "files-neo: failed to load WASM plugin %s: %s\n",
                     pkg_.manifest.id.c_str(), loadError_.c_str());
        return;
    }

    if (swr_plugin_init(plugin_, nullptr, &err) != SWR_OK) {
        loadError_ = fromBuf(err);
        std::fprintf(stderr, "files-neo: init failed for WASM plugin %s: %s\n",
                     pkg_.manifest.id.c_str(), loadError_.c_str());
        swr_plugin_free(plugin_);
        plugin_ = nullptr;
        return;
    }
    draw::Owner::p = plugin_;
    draw::Owner::packageDir = pkg_.dir;

    swr_buf buf{};
    if (swr_files_id(plugin_, &buf) == SWR_OK) {
        std::string s = fromBuf(buf);
        if (!s.empty()) id_ = s;
    }
    if (swr_files_display_name(plugin_, &buf) == SWR_OK) {
        std::string s = fromBuf(buf);
        if (!s.empty()) displayName_ = s;
    }
    if (swr_files_sidebar_section(plugin_, &buf) == SWR_OK) {
        std::string s = fromBuf(buf);
        if (!s.empty()) sidebarSection_ = s;
    }
}

draw::Surface *WasmFilesPlugin::surface(uint64_t cookie) const {
    for (const auto &[_, ps] : pages_) {
        if (ps.surface && reinterpret_cast<uint64_t>(ps.surface.get()) == cookie) {
            return ps.surface.get();
        }
    }
    return nullptr;
}

const stillwater::ui::Theme &WasmFilesPlugin::theme() const {
    return lastTheme_ ? *lastTheme_ : defaultTheme_;
}

uint64_t WasmFilesPlugin::nowMs() const {
    return cbNowMs(nullptr);
}

swr_status WasmFilesPlugin::call(const char *, const std::function<swr_status()> &f) {
    if (!plugin_ || inCall_) return SWR_DEAD;
    inCall_ = true;
    swr_status st = f();
    inCall_ = false;
    return st;
}

void WasmFilesPlugin::log(int level, const std::string &msg) {
    static const char *kLvl[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    const char *l = (level >= 0 && level < 4) ? kLvl[level] : "INFO";
    std::fprintf(stderr, "[%s] %s: %s\n", l, id_.c_str(), msg.c_str());
}

void WasmFilesPlugin::copyText(const std::string &text) {
    ::files::copyText(text);
}

bool WasmFilesPlugin::openUrl(std::string_view url, std::string &err) {
    std::string u(url);
    if (u.rfind("https://", 0) == 0 || u.rfind("http://", 0) == 0) {
        spawnDetached({"xdg-open", u});
        return true;
    }
    err = "only http/https URLs are allowed";
    return false;
}

int32_t WasmFilesPlugin::handleFilesHost(uint32_t op, const swr_str *args, size_t nArgs,
                                         uint32_t limit, swr_out *out, swr_out *err) {
    auto arg = [&](size_t i) -> std::string {
        return (i < nArgs && args[i].ptr) ? std::string(args[i].ptr, args[i].len) : std::string();
    };

    auto fail = [&](std::string_view why) -> int32_t {
        swr_out_str(err, S(why));
        return -1;
    };
    // The runtime checks it too. Everything below takes the plugin's arguments as untrusted.
    if (op != SWR_FH_WAKE && op != SWR_FH_NAVIGATE && !(grantedPerms_ & plugins::PermMounts))
        return fail("not allowed (the mounts permission isn't granted)");

    switch (op) {
    case SWR_FH_WAKE:
        wake();
        return 0;

    case SWR_FH_NAVIGATE:
        navigate(arg(0));
        return 0;

    case SWR_FH_OAUTH_LISTEN: {
        std::string why;
        const uint16_t port = oauth_.start([this] { wake(); }, why);
        return port ? int32_t(port) : fail(why);
    }

    case SWR_FH_OAUTH_POLL: {
        std::string text;
        switch (oauth_.poll(text)) {
        case cloud::OAuthListener::State::Done: swr_out_str(out, S(text)); return 1;
        case cloud::OAuthListener::State::Failed: swr_out_str(err, S(text)); return 2;
        default: return 0;
        }
    }

    case SWR_FH_OAUTH_CANCEL:
        oauth_.stop();
        return 0;

    case SWR_FH_MOUNT_BASE:
        swr_out_str(out, S(mountBase()));
        return 0;

    case SWR_FH_FUSE_MOUNTS: {
        // This plugin's own accounts only.
        const std::string fstype = arg(0), prefix = arg(1);
        std::string packed;
        if (fstype == kMountType)
            for (const cloud::Claim &c : claims_.all())
                if (c.mountpoint.rfind(prefix, 0) == 0 && isPathMounted(c.mountpoint)) packed.append(c.mountpoint).push_back('\0');
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(packed.data()), packed.size()});
        return 0;
    }

    case SWR_FH_FUSE_UNMOUNT: {
        const std::string mp = arg(0);
        if (!cloud::validMountpoint(mountBase(), mp) || !claims_.owns(mp)) return fail("not one of this plugin's mounts");
        std::string msg;
        return unmountPath(mp, msg) ? 0 : fail(msg);
    }

    case SWR_FH_MOUNT_HELPER_START: {
        const std::string helper = arg(0), accountId = arg(1), mp = arg(2), tokenJson = arg(3);
        std::string why;
        if (helper != "myshell-drive") return fail("unknown mount helper");
        if (!cloud::validAccountId(accountId)) return fail("not an account id");
        if (!cloud::validMountpoint(mountBase(), mp)) return fail("not a folder in the mount base");
        if (!cloud::validToken(tokenJson, why)) return fail(why);
        if (!claims_.add({accountId, mp}, why)) return fail(why);
        const std::string bin = findMountHelper(helper);
        if (bin.empty()) {
            writeStartError(accountId, "missing", "The Drive helper (myshell-drive) isn't installed.");
            return fail("myshell-drive not installed");
        }
        // Running already (Files started again): its token file is the helper's to keep fresh.
        if (isPathMounted(mp)) return 0;
        {
            std::lock_guard<std::mutex> lk(helperMu_);
            if (!helperStarting_.insert(accountId).second) return 0;
            helperErrors_.erase(accountId);
        }
        startHelper(bin, accountId, mp, tokenJson);
        return 0;
    }

    case SWR_FH_MOUNT_HELPER_FORGET: {
        const std::string helper = arg(0), accountId = arg(1);
        if (helper != "myshell-drive") return fail("unknown mount helper");
        if (!cloud::validAccountId(accountId) || !claims_.account(accountId)) return fail("not one of this plugin's accounts");
        std::error_code ec;
        fs::remove(configBaseDir() + "/" + accountId + ".json", ec);
        clearStartError(accountId);
        claims_.remove(accountId);
        return 0;
    }

    case SWR_FH_MOUNT_HELPER_STATUS: {
        const std::string accountId = arg(0);
        if (!cloud::validAccountId(accountId) || !claims_.account(accountId)) return 0;
        bool starting = false;
        std::string msg;
        {
            std::lock_guard<std::mutex> lk(helperMu_);
            starting = helperStarting_.count(accountId) != 0;
            auto it = helperErrors_.find(accountId);
            if (it != helperErrors_.end()) msg = it->second;
        }
        if (msg.empty()) msg = readStartError(accountId);
        swr_out_str(out, S(msg));
        return starting ? 1 : 0;
    }

    case SWR_FH_READ_MOUNTED_FILE: {
        const std::string path = arg(0);
        for (const cloud::Claim &c : claims_.all()) {
            if (path.rfind(c.mountpoint + "/", 0) != 0) continue;
            std::string bytes;
            if (!isPathMounted(c.mountpoint) || !cloud::readBeneath(c.mountpoint, path, limit ? limit : 65536, bytes)) break;
            swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()});
            return 0;
        }
        return fail("not a readable file in this plugin's mounts");
    }

    default:
        return fail("unknown files-host op");
    }
}

// The helper, on its own thread: it answers once it's mounted or has failed. The arguments are checked.
void WasmFilesPlugin::startHelper(const std::string &bin, const std::string &accountId, const std::string &mp,
                                  const std::string &tokenJson) {
    std::thread worker([this, bin, accountId, mp, tokenJson] {
        std::error_code ec;
        const std::string confDir = configBaseDir(), cacheDir = cacheBaseDir() + "/" + accountId;
        fs::create_directories(confDir, ec);
        ::chmod(confDir.c_str(), 0700);
        fs::create_directories(cacheDir, ec);
        fs::create_directories(mp, ec);
        clearStartError(accountId);
        const std::string tokenPath = confDir + "/" + accountId + ".json";
        if (!cloud::writePrivate(tokenPath, tokenJson)) {
            writeStartError(accountId, "io", "The sign-in couldn't be saved in " + confDir + ".");
        } else {
            std::string out;
            const int rc = runWait({bin, "--token", tokenPath, "--mountpoint", mp, "--cache-dir", cacheDir, "--cache-max", "4096"}, &out);
            while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
            if (out.rfind("ok", 0) == 0 && rc == 0) {
                clearStartError(accountId);
            } else if (out.rfind("error ", 0) == 0) {
                const size_t colon = out.find(':');
                const std::string code = out.substr(6, colon == std::string::npos ? std::string::npos : colon - 6);
                std::string msg = colon == std::string::npos ? std::string() : out.substr(colon + 1);
                while (!msg.empty() && msg.front() == ' ') msg.erase(0, 1);
                if (msg.empty()) msg = "Google Drive didn't start (" + code + ").";
                writeStartError(accountId, code, msg);
            } else if (rc == 127 || rc < 0) {
                writeStartError(accountId, "missing", "The Drive helper (" + bin + ") couldn't be started.");
            } else {
                writeStartError(accountId, "io", "The Drive helper quit without saying why (its log: " + cacheDir + "/drive.log).");
            }
        }
        {
            std::lock_guard<std::mutex> lk(helperMu_);
            helperStarting_.erase(accountId);
            const std::string e = readStartError(accountId);
            if (!e.empty()) helperErrors_[accountId] = e;
        }
        wake();
    });
    std::lock_guard<std::mutex> lk(helperMu_);
    helperThreads_.push_back(std::move(worker));
}

std::vector<PlaceItem> WasmFilesPlugin::sidebarPlaces() {
    std::vector<PlaceItem> out;
    if (!plugin_) return out;
    swr_files_sidebar_places(plugin_, [](void *ud, const swr_files_place *items, size_t n) {
        auto *v = static_cast<std::vector<PlaceItem> *>(ud);
        v->reserve(n);
        for (size_t i = 0; i < n; ++i) {
            PlaceItem p;
            p.id = std::string(items[i].id.ptr, items[i].id.len);
            p.section = std::string(items[i].section.ptr, items[i].section.len);
            p.name = std::string(items[i].name.ptr, items[i].name.len);
            p.icon = std::string(items[i].icon.ptr, items[i].icon.len);
            p.path = std::string(items[i].path.ptr, items[i].path.len);
            p.subtitle = std::string(items[i].subtitle.ptr, items[i].subtitle.len);
            p.ejectable = items[i].ejectable != 0;
            p.removable = items[i].removable != 0;
            p.busy = items[i].busy != 0;
            v->push_back(std::move(p));
        }
    }, &out);
    return out;
}

std::vector<NamedRoot> WasmFilesPlugin::namedRoots() const {
    std::vector<NamedRoot> out;
    if (!plugin_) return out;
    swr_files_named_roots(plugin_, [](void *ud, const swr_files_named_root *items, size_t n) {
        auto *v = static_cast<std::vector<NamedRoot> *>(ud);
        v->reserve(n);
        for (size_t i = 0; i < n; ++i) {
            NamedRoot r;
            r.path = std::string(items[i].path.ptr, items[i].path.len);
            r.name = std::string(items[i].name.ptr, items[i].name.len);
            r.icon = std::string(items[i].icon.ptr, items[i].icon.len);
            v->push_back(std::move(r));
        }
    }, &out);
    return out;
}

bool WasmFilesPlugin::canHandle(const std::string &path) const {
    if (!plugin_) return false;
    int32_t res = 0;
    swr_files_can_handle(plugin_, S(path), &res);
    return res != 0;
}

bool WasmFilesPlugin::load(const std::string &path, bool showHidden) {
    if (!plugin_) return false;
    items_.clear();
    int32_t handled = 0;
    swr_files_load(plugin_, S(path), showHidden ? 1 : 0, &handled,
                   [](void *ud, const swr_files_item *items, size_t n) {
                       auto *v = static_cast<std::vector<FileItem> *>(ud);
                       v->reserve(n);
                       for (size_t i = 0; i < n; ++i) {
                           FileItem f;
                           f.name = std::string(items[i].name.ptr, items[i].name.len);
                           f.displayName = std::string(items[i].display_name.ptr, items[i].display_name.len);
                           f.path = std::string(items[i].path.ptr, items[i].path.len);
                           f.icon = std::string(items[i].icon.ptr, items[i].icon.len);
                           f.isDir = items[i].is_dir != 0;
                           f.isLink = items[i].is_link != 0;
                           f.isHidden = items[i].is_hidden != 0;
                           f.kind = std::string(items[i].kind.ptr, items[i].kind.len);
                           f.mime = std::string(items[i].mime.ptr, items[i].mime.len);
                           f.size = std::string(items[i].size.ptr, items[i].size.len);
                           f.sizeBytes = items[i].size_bytes;
                           f.modified = std::string(items[i].modified.ptr, items[i].modified.len);
                           f.mtimeSec = items[i].mtime_sec;
                           f.permissions = std::string(items[i].permissions.ptr, items[i].permissions.len);
                           f.source = std::string(items[i].source.ptr, items[i].source.len);
                           f.sourceIcon = std::string(items[i].source_icon.ptr, items[i].source_icon.len);
                           v->push_back(std::move(f));
                       }
                   },
                   &items_);
    return handled != 0;
}

std::vector<Crumb> WasmFilesPlugin::crumbs(const std::string &path) const {
    std::vector<Crumb> out;
    if (!plugin_) return out;
    swr_files_crumbs(plugin_, S(path), [](void *ud, const swr_files_crumb *items, size_t n) {
        auto *v = static_cast<std::vector<Crumb> *>(ud);
        v->reserve(n);
        for (size_t i = 0; i < n; ++i) {
            v->push_back({std::string(items[i].name.ptr, items[i].name.len),
                          std::string(items[i].path.ptr, items[i].path.len)});
        }
    }, &out);
    return out;
}

bool WasmFilesPlugin::refresh() {
    if (!plugin_) return false;
    int32_t res = 0;
    swr_files_refresh(plugin_, &res);
    return res != 0;
}

void WasmFilesPlugin::panelExtras(kit::Ui &ui, const FileItem &item, float &y, float panelX, float pad, float innerW) {
    if (!plugin_) return;
    struct Extra {
        std::string section, actionId, label, icon;
    };
    std::vector<Extra> extras;
    swr_files_panel_extras(plugin_, S(item.path), [](void *ud, const swr_files_panel_extra *items, size_t n) {
        auto *v = static_cast<std::vector<Extra> *>(ud);
        v->reserve(n);
        for (size_t i = 0; i < n; ++i) {
            v->push_back({std::string(items[i].section.ptr, items[i].section.len),
                          std::string(items[i].action_id.ptr, items[i].action_id.len),
                          std::string(items[i].label.ptr, items[i].label.len),
                          std::string(items[i].icon.ptr, items[i].icon.len)});
        }
    }, &extras);

    if (extras.empty()) return;
    const auto &P = ui.pal();
    std::string lastSection;
    for (const auto &ex : extras) {
        if (!ex.section.empty() && ex.section != lastSection) {
            lastSection = ex.section;
            kit::fill(ui, {panelX + pad, y, innerW, 1.f}, 0, kit::fade(P.outlineVariant, 0.35f));
            y += 14.f;
            kit::label(ui, ex.section, {panelX + pad, y, innerW, 20.f}, kit::type::titleSmall, P.primary);
            y += 24.f;
        }
        if (!ex.actionId.empty()) {
            kit::pillButton(ui, ex.actionId, panelX + pad, y, {
                .text = ex.label,
                .icon = ex.icon,
                .variant = kit::PillVariant::Tonal,
                .zoomHover = true,
            });
            y += 34.f + 14.f;
        }
    }
}

std::vector<MenuItem> WasmFilesPlugin::contextMenuItems(const std::vector<std::string> &paths, const std::string &currentDir) {
    std::vector<MenuItem> out;
    if (!plugin_) return out;
    std::vector<swr_str> sPaths;
    sPaths.reserve(paths.size());
    for (const auto &p : paths) sPaths.push_back(S(p));

    swr_files_context_menu_items(plugin_, sPaths.data(), sPaths.size(), S(currentDir),
                                 [](void *ud, const swr_files_menu_item *items, size_t n) {
                                     auto *v = static_cast<std::vector<MenuItem> *>(ud);
                                     v->reserve(n);
                                     for (size_t i = 0; i < n; ++i) {
                                         MenuItem m;
                                         m.id = std::string(items[i].id.ptr, items[i].id.len);
                                         m.label = std::string(items[i].label.ptr, items[i].label.len);
                                         m.icon = std::string(items[i].icon.ptr, items[i].icon.len);
                                         m.shortcut = std::string(items[i].shortcut.ptr, items[i].shortcut.len);
                                         m.destructive = items[i].destructive != 0;
                                         m.separator = items[i].separator != 0;
                                         m.checked = items[i].checked != 0;
                                         v->push_back(std::move(m));
                                     }
                                 },
                                 &out);
    return out;
}

bool WasmFilesPlugin::executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) {
    if (!plugin_) return false;
    std::vector<swr_str> sPaths;
    sPaths.reserve(paths.size());
    for (const auto &p : paths) sPaths.push_back(S(p));
    int32_t handled = 0;
    swr_files_execute_action(plugin_, S(actionId), sPaths.data(), sPaths.size(), S(currentDir), &handled);
    return handled != 0;
}

void WasmFilesPlugin::pumpTimers() {
    auto now = std::chrono::steady_clock::now();
    std::vector<uint32_t> due;
    for (auto it = timers_.begin(); it != timers_.end();) {
        if (now >= it->due) {
            due.push_back(it->id);
            if (it->repeat) {
                it->due = now + std::chrono::milliseconds(it->intervalMs);
                ++it;
            } else {
                it = timers_.erase(it);
            }
        } else {
            ++it;
        }
    }
    for (uint32_t id : due) {
        if (plugin_) swr_plugin_timer(plugin_, id);
    }
}

void WasmFilesPlugin::pumpHttp() {
    if (!net_ || !plugin_) return;
    for (auto &[id, ok] : net_->finished()) {
        std::string key = "http:" + std::to_string(id);
        swr_value v{};
        v.kind = SWR_VALUE_BOOLEAN;
        v.boolean = ok ? 1 : 0;
        swr_plugin_setting_changed(plugin_, S(key), &v);
    }
}

void WasmFilesPlugin::tick() {
    if (!plugin_) return;
    pumpHttp();
    pumpTimers();
    swr_files_tick(plugin_);
}

void WasmFilesPlugin::onServiceStart() {
    if (plugin_) swr_files_on_service_start(plugin_);
}

std::vector<SettingsPage> WasmFilesPlugin::settingsPages() const {
    if (!plugin_) return {};
    std::vector<SettingsPage> out;
    swr_files_settings_pages(plugin_, [](void *ud, const swr_files_settings_page *items, size_t n) {
        auto *v = static_cast<std::vector<SettingsPage> *>(ud);
        v->reserve(n);
        for (size_t i = 0; i < n; ++i) {
            v->push_back({std::string(items[i].id.ptr, items[i].id.len),
                          std::string(items[i].title.ptr, items[i].title.len),
                          std::string(items[i].icon.ptr, items[i].icon.len)});
        }
    }, &out);
    return out;
}

WasmFilesPlugin::PageState *WasmFilesPlugin::ensurePage(const std::string &pageId) {
    if (!plugin_) return nullptr;
    auto &ps = pages_[pageId];
    if (!ps.surface) {
        ps.surface = std::make_unique<draw::Surface>();
        ps.surface->kind = draw::Surface::Page;
        ps.surface->owner = this;
        ps.surface->widget = pageId;
        ps.surface->serial = draw::nextSurfaceSerial();
        ps.surface->wake = [this]() { wake(); };
        swr_cookie cookie = reinterpret_cast<swr_cookie>(ps.surface.get());
        swr_obj obj = 0;
        if (call("page-new", [&]() { return swr_page_new(plugin_, S(pageId), cookie, &obj); }) != SWR_OK || obj == 0) {
            pages_.erase(pageId);
            return nullptr;
        }
        ps.surface->obj = obj;
    }
    return &ps;
}

void WasmFilesPlugin::renderSettingsPage(kit::Ui &ui, const std::string &pageId, kit::Box b, float scrollY) {
    lastTheme_ = &ui.theme();
    lastGpu_ = &ui.gpu();
    auto *ps = ensurePage(pageId);
    if (!ps || !ps->surface) return;
    if (std::abs(ps->lastWidth - b.w) > 0.5f) {
        ps->lastWidth = b.w;
        call("page-height", [&]() { return swr_page_height(plugin_, ps->surface->obj, b.w, &ps->contentH); });
    }
    kit::Box translated{b.x, b.y - scrollY, b.w, std::max(b.h, ps->contentH)};
    draw::paintSurface(*ps->surface, ui, translated);
}

bool WasmFilesPlugin::handleSettingsEvent(const kit::Event &e, const std::string &pageId) {
    auto *ps = ensurePage(pageId);
    if (!ps || !ps->surface) return false;
    return draw::surfaceEvent(*ps->surface, e);
}

bool WasmFilesPlugin::settingsKey(uint32_t sym, uint32_t mods, const std::string &utf8, const std::string &pageId) {
    auto *ps = ensurePage(pageId);
    if (!ps || !ps->surface) return false;
    return draw::surfaceKey(*ps->surface, sym, mods, utf8);
}

bool WasmFilesPlugin::settingsTextInput(const std::string &text, const std::string &pageId) {
    auto *ps = ensurePage(pageId);
    if (!ps || !ps->surface) return false;
    draw::imeCommit(*ps->surface, text, 0, 0);
    return true;
}

} // namespace files
