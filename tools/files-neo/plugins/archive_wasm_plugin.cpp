#include "plugins/archive_wasm_plugin.hpp"

#include "file_mime.hpp"
#include "file_ops.hpp"
#include "plugins/checked_code.hpp"
#include "plugins/storage_client.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/openat2.h>
#endif

namespace files {
namespace {

namespace fs = std::filesystem;
namespace plugins = stillwater::plugins;

constexpr const char *kCompiledDir = "/var/cache/stillwater-wasm";
constexpr uint32_t kMaxReadChunk = 4u * 1024u * 1024u;

swr_str S(std::string_view v) {
    return {v.data(), v.size()};
}

std::string fromBuf(swr_buf &b) {
    std::string s = b.ptr ? std::string(b.ptr, b.len) : std::string();
    swr_buf_free(&b);
    return s;
}

std::string toLower(std::string_view s) {
    std::string out(s);
    for (char &c : out) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return out;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

std::string stemName(const std::string &archivePath) {
    std::string name = fs::path(archivePath).filename().string();
    const std::string low = toLower(name);
    for (const char *suf : {".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tgz", ".txz", ".cbz", ".cb7", ".cbt", ".zip", ".7z", ".tar"}) {
        const size_t n = std::strlen(suf);
        if (endsWith(low, suf) && name.size() > n) return name.substr(0, name.size() - n);
    }
    return fs::path(name).stem().string();
}

// Strict relative path split for extraction: rejects empty, absolute, NUL, backslash, "." or "..".
bool splitSafeRel(std::string_view rel, std::vector<std::string> &parts, std::string &err) {
    parts.clear();
    if (rel.empty()) {
        err = "empty path";
        return false;
    }
    if (rel[0] == '/' || rel.find('\0') != std::string_view::npos || rel.find('\\') != std::string_view::npos) {
        err = "unsafe path";
        return false;
    }
    size_t pos = 0;
    while (pos < rel.size()) {
        size_t slash = rel.find('/', pos);
        std::string_view seg = slash == std::string_view::npos ? rel.substr(pos) : rel.substr(pos, slash - pos);
        if (seg.empty()) {
            if (slash == std::string_view::npos) break;
            pos = slash + 1;
            continue;
        }
        if (seg == "." || seg == "..") {
            err = "unsafe path segment";
            return false;
        }
        parts.emplace_back(seg);
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    if (parts.empty()) {
        err = "empty path";
        return false;
    }
    return true;
}

int openBeneath(int dirFd, const char *name, int flags, mode_t mode) {
#ifdef __linux__
#ifdef SYS_openat2
    struct open_how how{};
    how.flags = uint64_t(flags | O_CLOEXEC);
    how.mode = uint64_t(mode);
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS;
    long fd = ::syscall(SYS_openat2, dirFd, name, &how, sizeof(how));
    if (fd >= 0 || errno != ENOSYS) return int(fd);
#endif
#endif
    return ::openat(dirFd, name, flags | O_NOFOLLOW | O_CLOEXEC, mode);
}

std::string cacheBase() {
    if (const char *rt = std::getenv("XDG_RUNTIME_DIR"); rt && *rt == '/') {
        return std::string(rt) + "/stillwater/archive-cache";
    }
    return "/tmp/stillwater-archive-cache-" + std::to_string(::geteuid());
}

void cbLog(void *ctx, uint32_t level, swr_str msg) {
    (void)ctx;
    static const char *kLvl[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    const char *l = level < 4 ? kLvl[level] : "INFO";
    std::fprintf(stderr, "[%s] archive-wasm: %.*s\n", l, int(msg.len), msg.ptr ? msg.ptr : "");
}

int32_t cbArchiveHost(void *ctx, uint32_t op, uint32_t id, uint64_t offset, uint32_t len, int32_t flag,
                      swr_str path, swr_bytes data, swr_out *out, swr_out *err) {
    return static_cast<ArchiveWasmHost *>(ctx)->handleArchiveHost(op, id, offset, len, flag, path, data, out, err);
}

bool isFallbackErr(const std::string &msg) {
    return msg.rfind("fallback:", 0) == 0;
}

std::string stripFallback(const std::string &msg) {
    return isFallbackErr(msg) ? msg.substr(9) : msg;
}

}  // namespace

ArchiveWasmHost::ArchiveWasmHost(std::function<void()> wake,
                                 std::string targetPackageId,
                                 std::vector<std::string> defaultExts,
                                 bool allowDirs)
    : wake_(std::move(wake)),
      targetPackageId_(std::move(targetPackageId)),
      allowDirs_(allowDirs),
      exts_(std::move(defaultExts)) {
    if (exts_.empty() && targetPackageId_ == "dev.stillwater.archive") {
        exts_ = {".zip", ".cbz", ".tar", ".tar.gz", ".tgz", ".tar.xz", ".txz", ".7z", ".cb7"};
    }
    discoverPackage();
}

ArchiveWasmHost::~ArchiveWasmHost() {
    stopping_.store(true);
    {
        std::lock_guard<std::mutex> lk(cmdMu_);
        cmds_.push_back({Cmd::Quit});
    }
    cmdCv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ArchiveWasmHost::discoverPackage() {
    plugins::EnabledList enabled;
    enabled.load();
    auto pkgs = plugins::discover();
    if (enabled.adoptDefaults(pkgs)) {
        enabled.save();
    }
    for (auto &pkg : pkgs) {
        if (!pkg.error.empty() || pkg.manifest.archivePart.empty()) continue;
        if (!targetPackageId_.empty() && pkg.manifest.id != targetPackageId_) continue;
        if (!enabled.enabled(pkg.manifest.id)) continue;
        if (enabled.classChanged(pkg)) {
            std::fprintf(stderr, "files-neo: refused archive plugin %s: plugin class changed\n",
                         pkg.manifest.id.c_str());
            continue;
        }
        if (enabled.pluginClass(pkg.manifest.id).empty()) {
            const std::string cls = plugins::packageClass(pkg.manifest, pkg.system);
            if (!cls.empty()) enabled.setPluginClass(pkg.manifest.id, cls), enabled.save();
        }
        grantedPerms_ = pkg.manifest.permissions & enabled.granted(pkg.manifest.id);
        pkg_ = std::move(pkg);
        hasPkg_ = true;
        break;
    }
}

bool ArchiveWasmHost::isUri(const std::string &path) {
    return path.rfind(kScheme, 0) == 0;
}

bool ArchiveWasmHost::parseUri(const std::string &uri, uint32_t *handle, std::string *inner) {
    if (!isUri(uri)) return false;
    std::string rest = uri.substr(std::strlen(kScheme));
    const size_t slash = rest.find('/');
    const std::string hStr = slash == std::string::npos ? rest : rest.substr(0, slash);
    if (hStr.empty()) return false;
    uint32_t h = 0;
    for (char c : hStr) {
        if (c < '0' || c > '9') return false;
        h = h * 10u + uint32_t(c - '0');
    }
    if (h == 0) return false;
    std::string sub = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
    while (!sub.empty() && sub.front() == '/') sub.erase(0, 1);
    while (!sub.empty() && sub.back() == '/') sub.pop_back();
    if (handle) *handle = h;
    if (inner) *inner = std::move(sub);
    return true;
}

std::string ArchiveWasmHost::makeUri(uint32_t handle, const std::string &inner) {
    std::string sub = inner;
    while (!sub.empty() && sub.front() == '/') sub.erase(0, 1);
    while (!sub.empty() && sub.back() == '/') sub.pop_back();
    return std::string(kScheme) + std::to_string(handle) + "/" + sub;
}

bool ArchiveWasmHost::available() const {
    return hasPkg_ && !quarantined_;
}

bool ArchiveWasmHost::supports(const std::string &archivePath) const {
    if (!available()) return false;
    if (allowDirs_) return true;
    const std::string low = toLower(archivePath);
    std::lock_guard<std::mutex> lk(stateMu_);
    for (const auto &ext : exts_) {
        if (endsWith(low, ext)) return true;
    }
    return false;
}

void ArchiveWasmHost::ensureWorker() {
    std::lock_guard<std::mutex> lk(cmdMu_);
    if (workerStarted_) return;
    workerStarted_ = true;
    worker_ = std::thread([this] { workerLoop(); });
}

void ArchiveWasmHost::enqueue(Cmd cmd) {
    ensureWorker();
    {
        std::lock_guard<std::mutex> lk(cmdMu_);
        cmds_.push_back(std::move(cmd));
    }
    cmdCv_.notify_one();
}

void ArchiveWasmHost::emit(Result r) {
    {
        std::lock_guard<std::mutex> lk(outMu_);
        out_.push_back(std::move(r));
    }
    if (wake_) wake_();
}

void ArchiveWasmHost::open(const std::string &archivePath, PendingAction action) {
    Cmd c;
    c.kind = Cmd::Open;
    c.archive = archivePath;
    c.action = std::move(action);
    enqueue(std::move(c));
}

void ArchiveWasmHost::listDir(uint32_t handle, const std::string &inner, bool showHidden) {
    Cmd c;
    c.kind = Cmd::List;
    c.handle = handle;
    c.inner = inner;
    c.showHidden = showHidden;
    enqueue(std::move(c));
}

void ArchiveWasmHost::peekToTemp(uint32_t handle, const std::string &inner, const std::string &name, uint32_t maxBytes) {
    Cmd c;
    c.kind = Cmd::Peek;
    c.handle = handle;
    c.inner = inner;
    c.name = name;
    c.maxBytes = maxBytes;
    enqueue(std::move(c));
}

void ArchiveWasmHost::extract(const std::string &archivePath, const std::string &inner, const std::string &destDir, bool toFolder) {
    Cmd c;
    c.kind = Cmd::Extract;
    c.archive = archivePath;
    c.inner = inner;
    c.dest = destDir;
    c.toFolder = toFolder;
    enqueue(std::move(c));
}

void ArchiveWasmHost::verify(const std::string &archivePath) {
    Cmd c;
    c.kind = Cmd::Verify;
    c.archive = archivePath;
    enqueue(std::move(c));
}

void ArchiveWasmHost::inspect(const std::string &archivePath) {
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        if (inspectors_.count(archivePath) || inspectorFallback_.count(archivePath)) return;
    }
    Cmd c;
    c.kind = Cmd::Inspect;
    c.archive = archivePath;
    enqueue(std::move(c));
}

std::optional<InspectorDoc> ArchiveWasmHost::inspectorFor(const std::string &archivePath, bool *failed) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    if (failed) *failed = inspectorFallback_.count(archivePath) != 0;
    auto it = inspectors_.find(archivePath);
    if (it == inspectors_.end()) return std::nullopt;
    return it->second;
}

void ArchiveWasmHost::forceFallback(const std::string &archivePath) {
    std::lock_guard<std::mutex> lk(stateMu_);
    inspectorFallback_[archivePath] = true;
}

void ArchiveWasmHost::close(uint32_t handle) {
    Cmd c;
    c.kind = Cmd::Close;
    c.handle = handle;
    enqueue(std::move(c));
}

bool ArchiveWasmHost::hasSnapshot(const std::string &uri) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    return snapshots_.count(uri) != 0;
}

std::vector<FileItem> ArchiveWasmHost::snapshotItems(const std::string &uri) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    auto it = snapshots_.find(uri);
    return it == snapshots_.end() ? std::vector<FileItem>{} : it->second;
}

std::string ArchiveWasmHost::sourcePathFor(uint32_t handle) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    auto it = handlePaths_.find(handle);
    return it == handlePaths_.end() ? std::string() : it->second;
}

std::optional<ArchiveWasmHost::Meta> ArchiveWasmHost::metaFor(uint32_t handle) const {
    std::lock_guard<std::mutex> lk(stateMu_);
    auto it = handleMetas_.find(handle);
    if (it == handleMetas_.end()) return std::nullopt;
    return it->second;
}

ArchiveWasmHost::Progress ArchiveWasmHost::progress() const {
    std::lock_guard<std::mutex> lk(stateMu_);
    return progress_;
}

std::vector<Crumb> ArchiveWasmHost::crumbsFor(const std::string &uri) const {
    std::vector<Crumb> out;
    uint32_t h = 0;
    std::string inner;
    if (!parseUri(uri, &h, &inner)) return out;
    const std::string src = sourcePathFor(h);
    if (src.empty()) {
        out.push_back({"Archive", makeUri(h, "")});
    } else {
        const fs::path sp(src);
        const std::string home = FsModel::getHomeDir();
        const std::string parent = sp.parent_path().string();
        if (!home.empty() && (parent == home || parent.rfind(home + "/", 0) == 0)) {
            out.push_back({"Home", home});
            if (parent.size() > home.size()) {
                std::string sub = parent.substr(home.size() + 1);
                std::string accum = home;
                size_t pos = 0;
                while (pos < sub.size()) {
                    size_t next = sub.find('/', pos);
                    std::string seg = next == std::string::npos ? sub.substr(pos) : sub.substr(pos, next - pos);
                    accum += "/" + seg;
                    out.push_back({seg, accum});
                    if (next == std::string::npos) break;
                    pos = next + 1;
                }
            }
        } else if (!parent.empty()) {
            out.push_back({"Computer", "/"});
            if (parent != "/") {
                std::string sub = parent[0] == '/' ? parent.substr(1) : parent;
                std::string accum;
                size_t pos = 0;
                while (pos < sub.size()) {
                    size_t next = sub.find('/', pos);
                    std::string seg = next == std::string::npos ? sub.substr(pos) : sub.substr(pos, next - pos);
                    accum += "/" + seg;
                    out.push_back({seg, accum});
                    if (next == std::string::npos) break;
                    pos = next + 1;
                }
            }
        }
        out.push_back({sp.filename().string(), makeUri(h, "")});
    }
    if (!inner.empty()) {
        std::string accum;
        size_t pos = 0;
        while (pos < inner.size()) {
            size_t next = inner.find('/', pos);
            std::string seg = next == std::string::npos ? inner.substr(pos) : inner.substr(pos, next - pos);
            accum = accum.empty() ? seg : (accum + "/" + seg);
            out.push_back({seg, makeUri(h, accum)});
            if (next == std::string::npos) break;
            pos = next + 1;
        }
    }
    return out;
}

std::vector<ArchiveWasmHost::Result> ArchiveWasmHost::poll() {
    std::lock_guard<std::mutex> lk(outMu_);
    std::vector<Result> r;
    r.swap(out_);
    return r;
}

bool ArchiveWasmHost::ensureLoaded() {
    if (plugin_) return true;
    if (loadAttempted_ || quarantined_ || !hasPkg_) return false;
    loadAttempted_ = true;

    std::string wasmPath, publisher;
    if (const std::string why = plugins::checkedCode(pkg_, &plugins::Manifest::archivePart, wasmPath, publisher); !why.empty()) {
        std::fprintf(stderr, "files-neo: archive plugin %s rejected: %s\n", pkg_.manifest.id.c_str(), why.c_str());
        quarantined_ = true;
        return false;
    }
    if (!publisher.empty()) stillwater::storage::setPublisher(publisher);

    swr_set_compiled_dir(S(kCompiledDir));

    host_ = {};
    host_.struct_size = sizeof(swr_host);
    host_.log = &cbLog;
    host_.archive_host = &cbArchiveHost;

    const std::string dataDir = plugins::dataDir(pkg_.manifest.id);
    const std::string assetsDir = pkg_.dir + "/assets";
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof(swr_plugin_config);
    cfg.id = S(pkg_.manifest.id);
    cfg.world = SWR_WORLD_FILES_ARCHIVE;
    cfg.wasm_path = S(wasmPath);
    cfg.data_dir = S(dataDir);
    cfg.assets_dir = S(assetsDir);
    cfg.permissions = grantedPerms_;
    cfg.memory_mib = pkg_.manifest.memoryMiB ? pkg_.manifest.memoryMiB : 128;
    cfg.deadline_ms = pkg_.manifest.callMs ? pkg_.manifest.callMs : 60000;

    swr_buf err{};
    plugin_ = swr_plugin_load(&cfg, &host_, this, &err);
    if (!plugin_) {
        std::fprintf(stderr, "files-neo: failed to load archive plugin %s: %s\n",
                     pkg_.manifest.id.c_str(), fromBuf(err).c_str());
        quarantined_ = true;
        return false;
    }
    if (swr_plugin_init(plugin_, nullptr, &err) != SWR_OK) {
        std::fprintf(stderr, "files-neo: init failed for archive plugin %s: %s\n",
                     pkg_.manifest.id.c_str(), fromBuf(err).c_str());
        swr_plugin_free(plugin_);
        plugin_ = nullptr;
        quarantined_ = true;
        return false;
    }

    std::vector<std::string> exts;
    swr_archive_extensions(plugin_, [](void *ud, const swr_str *arr, size_t n) {
        auto *v = static_cast<std::vector<std::string> *>(ud);
        for (size_t i = 0; i < n; ++i) {
            if (arr[i].ptr && arr[i].len > 0) v->push_back(toLower(std::string_view(arr[i].ptr, arr[i].len)));
        }
    }, &exts);
    if (!exts.empty()) {
        std::lock_guard<std::mutex> lk(stateMu_);
        exts_ = std::move(exts);
    }
    return true;
}

void ArchiveWasmHost::quarantine(const char *what, swr_status st) {
    if (st != SWR_TRAP && st != SWR_DEAD) return;
    swr_buf msg{};
    if (plugin_) swr_plugin_last_error(plugin_, &msg);
    const std::string why = fromBuf(msg);
    std::fprintf(stderr, "files-neo: archive plugin trapped in %s: %s\n", what, why.c_str());
    quarantined_ = true;
    Result r;
    r.kind = Result::Toast;
    r.severity = 2;
    r.message = "Archive plugin stopped; falling back to myshell-archive.";
    emit(std::move(r));
}

bool ArchiveWasmHost::openDirBeneath(int rootFd, const std::vector<std::string> &parts, bool create, int *outFd, std::string &err) {
    int cur = ::dup(rootFd);
    if (cur < 0) {
        err = std::strerror(errno);
        return false;
    }
    for (const auto &seg : parts) {
        if (create) {
            if (::mkdirat(cur, seg.c_str(), 0755) != 0 && errno != EEXIST) {
                err = std::strerror(errno);
                ::close(cur);
                return false;
            }
        }
        int next = openBeneath(cur, seg.c_str(), O_RDONLY | O_DIRECTORY, 0);
        ::close(cur);
        if (next < 0) {
            err = std::strerror(errno);
            return false;
        }
        cur = next;
    }
    *outFd = cur;
    return true;
}

bool ArchiveWasmHost::openFileBeneath(int rootFd, const std::vector<std::string> &parts, bool truncate, int *outFd, std::string &err) {
    if (parts.empty()) {
        err = "empty path";
        return false;
    }
    std::vector<std::string> dirs(parts.begin(), parts.end() - 1);
    int dirFd = -1;
    if (!openDirBeneath(rootFd, dirs, true, &dirFd, err)) return false;
    int flags = O_WRONLY | O_CREAT | (truncate ? O_TRUNC : 0);
    int fd = openBeneath(dirFd, parts.back().c_str(), flags, 0644);
    ::close(dirFd);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    *outFd = fd;
    return true;
}

int32_t ArchiveWasmHost::handleArchiveHost(uint32_t op, uint32_t id, uint64_t offset, uint32_t len, int32_t flag,
                                           swr_str path, swr_bytes data, swr_out *out, swr_out *err) {
    auto fail = [&](std::string_view why) -> int32_t {
        swr_out_str(err, S(why));
        return -1;
    };
    const std::string pStr = path.ptr ? std::string(path.ptr, path.len) : std::string();

    switch (op) {
    case SWR_AH_HANDLE_STAT: {
        auto it = handles_.find(id);
        if (it == handles_.end()) return fail("unknown handle");
        std::string packed;
        packed.resize(16);
        std::memcpy(packed.data(), &it->second.size, 8);
        std::memcpy(packed.data() + 8, &it->second.mtimeSec, 8);
        packed.append(it->second.name);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(packed.data()), packed.size()});
        return 0;
    }
    case SWR_AH_HANDLE_READ: {
        auto it = handles_.find(id);
        if (it == handles_.end()) return fail("unknown handle");
        if (len > kMaxReadChunk) return fail("read exceeds 4 MiB limit");
        if (offset >= it->second.size || len == 0) {
            swr_out_bytes(out, {nullptr, 0});
            return 0;
        }
        const size_t want = size_t(std::min<uint64_t>(len, it->second.size - offset));
        std::vector<uint8_t> buf(want);
        size_t got = 0;
        while (got < want) {
            const ssize_t n = ::pread(it->second.fd, buf.data() + got, want - got, off_t(offset + got));
            if (n < 0) {
                if (errno == EINTR) continue;
                return fail(std::strerror(errno));
            }
            if (n == 0) break;
            got += size_t(n);
        }
        swr_out_bytes(out, {buf.data(), got});
        return 0;
    }
    case SWR_AH_EXTRACT_MKDIR: {
        auto it = jobs_.find(id);
        if (it == jobs_.end()) return fail("unknown job");
        std::vector<std::string> parts;
        std::string why;
        if (!splitSafeRel(pStr, parts, why)) return fail(why);
        int fd = -1;
        if (!openDirBeneath(it->second.destFd, parts, true, &fd, why)) return fail(why);
        ::close(fd);
        return 0;
    }
    case SWR_AH_EXTRACT_WRITE: {
        auto it = jobs_.find(id);
        if (it == jobs_.end()) return fail("unknown job");
        if (data.len > kMaxReadChunk) return fail("write exceeds 4 MiB limit");
        std::vector<std::string> parts;
        std::string why;
        if (!splitSafeRel(pStr, parts, why)) return fail(why);
        int fd = -1;
        if (!openFileBeneath(it->second.destFd, parts, flag != 0, &fd, why)) return fail(why);
        size_t written = 0;
        while (written < data.len) {
            const ssize_t n = ::pwrite(fd, data.ptr + written, data.len - written, off_t(offset + written));
            if (n < 0) {
                if (errno == EINTR) continue;
                why = std::strerror(errno);
                ::close(fd);
                return fail(why);
            }
            written += size_t(n);
        }
        ::close(fd);
        return 0;
    }
    case SWR_AH_EXTRACT_PROGRESS: {
        uint64_t total = 0;
        if (data.ptr && data.len >= 8) std::memcpy(&total, data.ptr, 8);
        auto it = jobs_.find(id);
        {
            std::lock_guard<std::mutex> lk(stateMu_);
            progress_.active = true;
            progress_.job = id;
            progress_.done = offset;
            progress_.total = total;
            progress_.current = pStr;
            progress_.archive = it == jobs_.end() ? std::string() : it->second.archive;
        }
        if (wake_) wake_();
        return 0;
    }
    case SWR_AH_TOAST: {
        Result r;
        r.kind = Result::Toast;
        r.severity = int(id);
        r.message = pStr;
        emit(std::move(r));
        return 0;
    }
    case SWR_AH_DIR_LIST: {
        auto it = handles_.find(id);
        if (it == handles_.end() || !allowDirs_) return fail("unknown dir handle");
        int dirFd = -1;
        if (pStr.empty() || pStr == ".") {
            dirFd = ::dup(it->second.fd);
            if (dirFd < 0) return fail(std::strerror(errno));
        } else {
            std::vector<std::string> parts;
            std::string why;
            if (!splitSafeRel(pStr, parts, why)) return fail(why);
            if (!openDirBeneath(it->second.fd, parts, false, &dirFd, why)) return fail(why);
        }
        DIR *dp = ::fdopendir(dirFd);
        if (!dp) {
            const int e = errno;
            ::close(dirFd);
            return fail(std::strerror(e));
        }
        ::rewinddir(dp);
        std::string packed;
        size_t count = 0;
        while (struct dirent *de = ::readdir(dp)) {
            const char *nm = de->d_name;
            if (nm[0] == '.' && (nm[1] == '\0' || (nm[1] == '.' && nm[2] == '\0'))) continue;
            struct stat st{};
            if (::fstatat(dirFd, nm, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            if (S_ISLNK(st.st_mode)) continue;  // never follow links out of the folder
            const uint32_t nlen = uint32_t(std::strlen(nm));
            const uint8_t isDir = S_ISDIR(st.st_mode) ? 1 : 0;
            const uint64_t sz = isDir ? 0 : uint64_t(st.st_size);
            const size_t base = packed.size();
            packed.resize(base + 13 + nlen);
            std::memcpy(packed.data() + base, &nlen, 4);
            packed[base + 4] = char(isDir);
            std::memcpy(packed.data() + base + 5, &sz, 8);
            std::memcpy(packed.data() + base + 13, nm, nlen);
            if (++count >= 512) break;
        }
        ::closedir(dp);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(packed.data()), packed.size()});
        return 0;
    }
    case SWR_AH_DIR_READ: {
        auto it = handles_.find(id);
        if (it == handles_.end() || !allowDirs_) return fail("unknown dir handle");
        if (len > kMaxReadChunk) return fail("read exceeds 4 MiB limit");
        std::vector<std::string> parts;
        std::string why;
        if (!splitSafeRel(pStr, parts, why)) return fail(why);
        std::vector<std::string> dirs(parts.begin(), parts.end() - 1);
        int parentFd = -1;
        if (dirs.empty()) {
            parentFd = ::dup(it->second.fd);
            if (parentFd < 0) return fail(std::strerror(errno));
        } else if (!openDirBeneath(it->second.fd, dirs, false, &parentFd, why)) {
            return fail(why);
        }
        const int fd = openBeneath(parentFd, parts.back().c_str(), O_RDONLY, 0);
        ::close(parentFd);
        if (fd < 0) return fail(std::strerror(errno));
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            ::close(fd);
            return fail("not a regular file");
        }
        const uint64_t fsz = uint64_t(st.st_size);
        if (offset >= fsz || len == 0) {
            ::close(fd);
            swr_out_bytes(out, {nullptr, 0});
            return 0;
        }
        const size_t want = size_t(std::min<uint64_t>(len, fsz - offset));
        std::vector<uint8_t> buf(want);
        size_t got = 0;
        while (got < want) {
            const ssize_t n = ::pread(fd, buf.data() + got, want - got, off_t(offset + got));
            if (n < 0) {
                if (errno == EINTR) continue;
                why = std::strerror(errno);
                ::close(fd);
                return fail(why);
            }
            if (n == 0) break;
            got += size_t(n);
        }
        ::close(fd);
        swr_out_bytes(out, {buf.data(), got});
        return 0;
    }
    default:
        return fail("unknown archive-host op");
    }
}

void ArchiveWasmHost::doOpen(const Cmd &c) {
    auto fallback = [&](const std::string &why) {
        Result r;
        r.kind = Result::Fallback;
        r.archive = c.archive;
        r.action = c.action;
        r.message = why;
        emit(std::move(r));
    };

    if (!ensureLoaded()) {
        fallback("archive plugin unavailable");
        return;
    }

    // Reuse an existing handle if this exact archive is already open.
    for (const auto &[h, oh] : handles_) {
        if (oh.path == c.archive) {
            Result r;
            r.kind = Result::Opened;
            r.handle = h;
            r.archive = c.archive;
            r.inner = c.action.inner;
            r.uri = makeUri(h, c.action.inner);
            r.action = c.action;
            r.meta = oh.meta;
            emit(std::move(r));
            // Refresh the requested listing immediately.
            Cmd lc;
            lc.kind = Cmd::List;
            lc.handle = h;
            lc.inner = c.action.inner;
            lc.showHidden = false;
            doList(lc);
            return;
        }
    }

    const int fd = ::open(c.archive.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        Result r;
        r.kind = Result::Error;
        r.archive = c.archive;
        r.message = "Couldn’t open “" + fs::path(c.archive).filename().string() + "”: " + std::strerror(errno);
        emit(std::move(r));
        return;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        fallback("not a regular file");
        return;
    }

    const uint32_t h = nextHandle_++;
    OpenHandle oh;
    oh.fd = fd;
    oh.path = c.archive;
    oh.name = fs::path(c.archive).filename().string();
    oh.size = uint64_t(st.st_size);
    oh.mtimeSec = int64_t(st.st_mtime);
    handles_[h] = oh;

    Meta meta{};
    swr_buf err{};
    swr_status status = swr_archive_open(
        plugin_, h, S(oh.name), {nullptr, 0},
        [](void *ud, const swr_archive_meta *m) {
            auto *out = static_cast<Meta *>(ud);
            if (m->format.ptr) out->format.assign(m->format.ptr, m->format.len);
            if (m->method.ptr) out->method.assign(m->method.ptr, m->method.len);
            if (m->one_folder.ptr) out->oneFolder.assign(m->one_folder.ptr, m->one_folder.len);
            out->fileCount = m->file_count;
            out->folderCount = m->folder_count;
            out->unpackedBytes = m->unpacked_bytes;
            out->encrypted = m->encrypted != 0;
            out->hasUnsafePaths = m->has_unsafe_paths != 0;
        },
        &meta, &err);

    if (status == SWR_TRAP || status == SWR_DEAD) {
        ::close(fd);
        handles_.erase(h);
        quarantine("open-archive", status);
        fallback("plugin trapped");
        return;
    }
    if (status != SWR_OK) {
        const std::string why = fromBuf(err);
        ::close(fd);
        handles_.erase(h);
        if (isFallbackErr(why)) {
            fallback(stripFallback(why));
        } else {
            Result r;
            r.kind = Result::Error;
            r.archive = c.archive;
            r.message = why.empty() ? "Couldn’t read archive." : why;
            emit(std::move(r));
        }
        return;
    }

    handles_[h].meta = meta;
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        handlePaths_[h] = c.archive;
        handleMetas_[h] = meta;
    }

    // Pre-populate the initial folder listing before waking the UI so navigation feels instant.
    Cmd lc;
    lc.kind = Cmd::List;
    lc.handle = h;
    lc.inner = c.action.inner;
    lc.showHidden = false;
    doList(lc);

    Result r;
    r.kind = Result::Opened;
    r.handle = h;
    r.archive = c.archive;
    r.inner = c.action.inner;
    r.uri = makeUri(h, c.action.inner);
    r.action = c.action;
    r.meta = meta;
    emit(std::move(r));
}

void ArchiveWasmHost::doList(const Cmd &c) {
    if (!plugin_) return;
    auto hit = handles_.find(c.handle);
    if (hit == handles_.end()) return;

    struct Ctx {
        uint32_t handle = 0;
        std::vector<FileItem> items;
    } ctx{c.handle, {}};

    swr_buf err{};
    swr_status st = swr_archive_list_dir(
        plugin_, c.handle, S(c.inner), c.showHidden ? 1 : 0,
        [](void *ud, const swr_archive_entry *arr, size_t n) {
            auto *ctx = static_cast<Ctx *>(ud);
            ctx->items.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                FileItem f;
                f.name = arr[i].name.ptr ? std::string(arr[i].name.ptr, arr[i].name.len) : std::string();
                const std::string inner = arr[i].path.ptr ? std::string(arr[i].path.ptr, arr[i].path.len) : std::string();
                f.path = makeUri(ctx->handle, inner);
                f.isDir = arr[i].is_dir != 0;
                f.isHidden = arr[i].is_hidden != 0;
                f.sizeBytes = int64_t(arr[i].size_bytes);
                f.size = FsModel::formatSize(f.sizeBytes, f.isDir);
                f.mtimeSec = arr[i].mtime_sec;
                f.modified = f.mtimeSec > 0 ? FsModel::formatModified(f.mtimeSec) : std::string();
                if (f.isDir) {
                    f.icon = "folder";
                    f.kind = "Folder";
                    f.mime = "inode/directory";
                } else {
                    f.mime = mime::byName(f.name);
                    if (f.mime.empty()) f.mime = "application/octet-stream";
                    f.icon = mime::genericIcon(f.mime);
                    if (f.icon.empty()) f.icon = "draft";
                    f.kind = mime::comment(f.mime);
                    if (f.kind.empty()) f.kind = "File";
                }
                ctx->items.push_back(std::move(f));
            }
        },
        &ctx, &err);

    if (st == SWR_TRAP || st == SWR_DEAD) {
        quarantine("list-dir", st);
        return;
    }
    if (st != SWR_OK) {
        Result r;
        r.kind = Result::Error;
        r.handle = c.handle;
        r.archive = hit->second.path;
        r.message = fromBuf(err);
        emit(std::move(r));
        return;
    }

    const std::string uri = makeUri(c.handle, c.inner);
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        snapshots_[uri] = ctx.items;
    }
    Result r;
    r.kind = Result::Listed;
    r.handle = c.handle;
    r.archive = hit->second.path;
    r.inner = c.inner;
    r.uri = uri;
    r.items = std::move(ctx.items);
    emit(std::move(r));
}

void ArchiveWasmHost::doPeek(const Cmd &c) {
    if (!plugin_) return;
    auto hit = handles_.find(c.handle);
    if (hit == handles_.end()) return;

    swr_buf out{}, err{};
    swr_status st = swr_archive_peek_entry(plugin_, c.handle, S(c.inner), c.maxBytes, &out, &err);
    if (st == SWR_TRAP || st == SWR_DEAD) {
        quarantine("peek-entry", st);
        Result fb;
        fb.kind = Result::Fallback;
        fb.archive = hit->second.path;
        fb.action = {PendingAction::Browse, "/" + c.inner, true, {}};
        emit(std::move(fb));
        return;
    }
    if (st != SWR_OK) {
        const std::string why = fromBuf(err);
        Result r;
        r.kind = Result::Error;
        r.handle = c.handle;
        r.archive = hit->second.path;
        r.message = why.empty() ? "Couldn’t preview “" + c.name + "”." : stripFallback(why);
        emit(std::move(r));
        return;
    }

    std::string bytes = fromBuf(out);
    std::error_code ec;
    const std::string dir = cacheBase() + "/" + std::to_string(c.handle);
    fs::create_directories(dir, ec);
    const std::string safeName = fs::path(c.name).filename().string();
    const std::string tmpPath = dir + "/" + (safeName.empty() ? "entry" : safeName);
    {
        std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), std::streamsize(bytes.size()));
    }
    Result r;
    r.kind = Result::Peeked;
    r.handle = c.handle;
    r.archive = hit->second.path;
    r.inner = c.inner;
    r.bytes = tmpPath;
    r.ok = true;
    emit(std::move(r));
}

void ArchiveWasmHost::doExtract(const Cmd &c) {
    auto fallback = [&](const std::string &why) {
        Result r;
        r.kind = Result::Fallback;
        r.archive = c.archive;
        r.action = {PendingAction::Extract, c.inner, c.toFolder, c.dest};
        r.message = why;
        emit(std::move(r));
    };
    if (!ensureLoaded()) {
        fallback("archive plugin unavailable");
        return;
    }

    bool tempHandle = false;
    uint32_t h = 0;
    for (const auto &[k, oh] : handles_) {
        if (oh.path == c.archive) {
            h = k;
            break;
        }
    }
    if (h == 0) {
        const int fd = ::open(c.archive.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            Result r;
            r.kind = Result::Error;
            r.archive = c.archive;
            r.message = "Couldn’t open archive: " + std::string(std::strerror(errno));
            emit(std::move(r));
            return;
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            ::close(fd);
            fallback("not a regular file");
            return;
        }
        h = nextHandle_++;
        OpenHandle oh;
        oh.fd = fd;
        oh.path = c.archive;
        oh.name = fs::path(c.archive).filename().string();
        oh.size = uint64_t(st.st_size);
        oh.mtimeSec = int64_t(st.st_mtime);
        handles_[h] = oh;
        tempHandle = true;

        swr_buf err{};
        swr_status openSt = swr_archive_open(plugin_, h, S(oh.name), {nullptr, 0}, nullptr, nullptr, &err);
        if (openSt == SWR_TRAP || openSt == SWR_DEAD) {
            ::close(fd);
            handles_.erase(h);
            quarantine("open-archive", openSt);
            fallback("plugin trapped");
            return;
        }
        if (openSt != SWR_OK) {
            const std::string why = fromBuf(err);
            ::close(fd);
            handles_.erase(h);
            if (isFallbackErr(why)) fallback(stripFallback(why));
            else {
                Result r;
                r.kind = Result::Error;
                r.archive = c.archive;
                r.message = why;
                emit(std::move(r));
            }
            return;
        }
    }

    const std::string parent = !c.dest.empty() ? c.dest : fs::path(c.archive).parent_path().string();
    std::string target = parent;
    if (c.toFolder) {
        std::string made;
        if (std::string err = ops::makeFolder(parent, stemName(c.archive), &made); !err.empty()) {
            if (tempHandle) {
                swr_archive_close(plugin_, h);
                ::close(handles_[h].fd);
                handles_.erase(h);
            }
            Result r;
            r.kind = Result::Error;
            r.archive = c.archive;
            r.message = err;
            emit(std::move(r));
            return;
        }
        target = made;
    }

    const int destFd = ::open(target.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (destFd < 0) {
        if (tempHandle) {
            swr_archive_close(plugin_, h);
            ::close(handles_[h].fd);
            handles_.erase(h);
        }
        Result r;
        r.kind = Result::Error;
        r.archive = c.archive;
        r.message = "Couldn’t open destination folder: " + std::string(std::strerror(errno));
        emit(std::move(r));
        return;
    }

    const uint32_t jid = nextJob_++;
    jobs_[jid] = {destFd, target, c.archive};

    struct JRes {
        bool ok = false;
        std::vector<std::string> created;
        std::vector<std::string> skipped;
        std::string message;
    } jr;

    swr_status st = swr_archive_extract(
        plugin_, h, S(c.inner), jid,
        [](void *ud, const swr_archive_job_result *res) {
            auto *out = static_cast<JRes *>(ud);
            out->ok = res->ok != 0;
            if (res->message.ptr) out->message.assign(res->message.ptr, res->message.len);
            for (size_t i = 0; i < res->n_created; ++i)
                if (res->created[i].ptr) out->created.emplace_back(res->created[i].ptr, res->created[i].len);
            for (size_t i = 0; i < res->n_skipped; ++i)
                if (res->skipped[i].ptr) out->skipped.emplace_back(res->skipped[i].ptr, res->skipped[i].len);
        },
        &jr);

    ::close(destFd);
    jobs_.erase(jid);
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        progress_.active = false;
    }
    if (tempHandle) {
        swr_archive_close(plugin_, h);
        ::close(handles_[h].fd);
        handles_.erase(h);
    }

    if (st == SWR_TRAP || st == SWR_DEAD) {
        quarantine("extract", st);
        fallback("plugin trapped during extract");
        return;
    }
    if (!jr.ok && isFallbackErr(jr.message)) {
        fallback(stripFallback(jr.message));
        return;
    }

    Result r;
    r.kind = Result::Extracted;
    r.ok = jr.ok;
    r.archive = c.archive;
    r.bytes = target;
    r.created = std::move(jr.created);
    r.skipped = std::move(jr.skipped);
    r.message = std::move(jr.message);
    emit(std::move(r));
}

void ArchiveWasmHost::doVerify(const Cmd &c) {
    const std::string name = fs::path(c.archive).filename().string();
    if (!ensureLoaded()) {
        Result r;
        r.kind = Result::Verified;
        r.ok = false;
        r.archive = c.archive;
        r.message = "Archive plugin unavailable to verify “" + name + "”.";
        emit(std::move(r));
        return;
    }

    bool tempHandle = false;
    uint32_t h = 0;
    for (const auto &[k, oh] : handles_) {
        if (oh.path == c.archive) { h = k; break; }
    }
    if (h == 0) {
        const int fd = ::open(c.archive.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            Result r;
            r.kind = Result::Error;
            r.archive = c.archive;
            r.message = "Couldn’t open “" + name + "”: " + std::strerror(errno);
            emit(std::move(r));
            return;
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            ::close(fd);
            return;
        }
        h = nextHandle_++;
        OpenHandle oh;
        oh.fd = fd;
        oh.path = c.archive;
        oh.name = name;
        oh.size = uint64_t(st.st_size);
        oh.mtimeSec = int64_t(st.st_mtime);
        handles_[h] = oh;
        tempHandle = true;

        swr_buf err{};
        swr_status openSt = swr_archive_open(plugin_, h, S(oh.name), {nullptr, 0}, nullptr, nullptr, &err);
        if (openSt == SWR_TRAP || openSt == SWR_DEAD) {
            ::close(fd);
            handles_.erase(h);
            quarantine("open-archive", openSt);
            return;
        }
        if (openSt != SWR_OK) {
            const std::string why = stripFallback(fromBuf(err));
            ::close(fd);
            handles_.erase(h);
            Result r;
            r.kind = Result::Error;
            r.archive = c.archive;
            r.message = why.empty() ? ("Couldn’t verify “" + name + "”.") : why;
            emit(std::move(r));
            return;
        }
    }

    const uint32_t jid = nextJob_++;
    jobs_[jid] = {-1, {}, c.archive};
    struct JRes { bool ok = false; std::string message; } jr;
    swr_status st = swr_archive_verify(
        plugin_, h, jid,
        [](void *ud, const swr_archive_job_result *res) {
            auto *out = static_cast<JRes *>(ud);
            out->ok = res->ok != 0;
            if (res->message.ptr) out->message.assign(res->message.ptr, res->message.len);
        },
        &jr);
    jobs_.erase(jid);
    {
        std::lock_guard<std::mutex> lk(stateMu_);
        progress_.active = false;
    }
    if (tempHandle) {
        swr_archive_close(plugin_, h);
        ::close(handles_[h].fd);
        handles_.erase(h);
    }
    if (st == SWR_TRAP || st == SWR_DEAD) {
        quarantine("verify", st);
        return;
    }
    Result r;
    r.kind = Result::Verified;
    r.ok = jr.ok;
    r.archive = c.archive;
    r.severity = jr.ok ? 1 : 3;
    r.message = "“" + name + "”: " + (jr.message.empty() ? (jr.ok ? "OK" : "failed verification") : stripFallback(jr.message));
    emit(std::move(r));
}

void ArchiveWasmHost::doInspect(const Cmd &c) {
    auto markFallback = [&](const std::string &why) {
        std::lock_guard<std::mutex> lk(stateMu_);
        inspectorFallback_[c.archive] = true;
        if (wake_) wake_();
        (void)why;
    };
    if (!ensureLoaded()) {
        markFallback("archive plugin unavailable");
        return;
    }

    bool tempHandle = false;
    uint32_t h = 0;
    for (const auto &[k, oh] : handles_) {
        if (oh.path == c.archive) { h = k; break; }
    }
    if (h == 0) {
        const int fd = ::open(c.archive.c_str(), (allowDirs_ ? O_RDONLY | O_DIRECTORY : O_RDONLY) | O_CLOEXEC);
        if (fd < 0) {
            markFallback(std::strerror(errno));
            return;
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0 || (allowDirs_ ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))) {
            ::close(fd);
            markFallback(allowDirs_ ? "not a directory" : "not a regular file");
            return;
        }
        h = nextHandle_++;
        OpenHandle oh;
        oh.fd = fd;
        oh.path = c.archive;
        oh.name = fs::path(c.archive).filename().string();
        oh.size = uint64_t(st.st_size);
        oh.mtimeSec = int64_t(st.st_mtime);
        handles_[h] = oh;
        tempHandle = true;

        swr_buf err{};
        swr_status openSt = swr_archive_open(plugin_, h, S(oh.name), {nullptr, 0}, nullptr, nullptr, &err);
        if (openSt == SWR_TRAP || openSt == SWR_DEAD) {
            ::close(fd);
            handles_.erase(h);
            quarantine("open-archive", openSt);
            markFallback("plugin trapped");
            return;
        }
        if (openSt != SWR_OK) {
            const std::string why = fromBuf(err);
            ::close(fd);
            handles_.erase(h);
            markFallback(why);
            return;
        }
    }

    auto readStr = [](swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); };
    InspectorDoc doc;
    swr_buf err{};
    swr_status st = swr_archive_inspect(
        plugin_, h,
        [](void *ud, const swr_inspector_doc *d) {
            auto *out = static_cast<InspectorDoc *>(ud);
            auto rs = [](swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); };
            out->format = rs(d->format);
            out->subtitle = rs(d->subtitle);
            for (size_t i = 0; i < d->n_stats; ++i)
                out->stats.push_back({rs(d->stats[i].label), rs(d->stats[i].value)});
            for (size_t i = 0; i < d->n_actions; ++i)
                out->actions.push_back({rs(d->actions[i].id), rs(d->actions[i].label), rs(d->actions[i].icon), d->actions[i].primary != 0});
            for (size_t i = 0; i < d->n_cards; ++i) {
                const auto &sc = d->cards[i];
                InspectorCard card;
                card.title = rs(sc.title);
                card.icon = rs(sc.icon);
                card.tone = rs(sc.tone);
                card.body = rs(sc.body);
                for (size_t j = 0; j < sc.n_rows; ++j)
                    card.rows.push_back({rs(sc.rows[j].label), rs(sc.rows[j].value), rs(sc.rows[j].tone)});
                for (size_t j = 0; j < sc.n_actions; ++j)
                    card.actions.push_back({rs(sc.actions[j].id), rs(sc.actions[j].label), rs(sc.actions[j].icon), sc.actions[j].primary != 0});
                out->cards.push_back(std::move(card));
            }
        },
        &doc, &err);
    (void)readStr;

    if (tempHandle) {
        swr_archive_close(plugin_, h);
        ::close(handles_[h].fd);
        handles_.erase(h);
    }
    if (st == SWR_TRAP || st == SWR_DEAD) {
        quarantine("inspect", st);
        markFallback("plugin trapped");
        return;
    }
    if (st != SWR_OK) {
        markFallback(fromBuf(err));
        return;
    }

    {
        std::lock_guard<std::mutex> lk(stateMu_);
        inspectors_[c.archive] = doc;
        inspectorFallback_.erase(c.archive);
    }
    Result r;
    r.kind = Result::Inspected;
    r.ok = true;
    r.archive = c.archive;
    r.doc = std::move(doc);
    emit(std::move(r));
}

void ArchiveWasmHost::doClose(const Cmd &c) {
    auto it = handles_.find(c.handle);
    if (it == handles_.end()) return;
    if (plugin_) swr_archive_close(plugin_, c.handle);
    ::close(it->second.fd);
    handles_.erase(it);
    std::error_code ec;
    fs::remove_all(cacheBase() + "/" + std::to_string(c.handle), ec);

    const std::string prefix = makeUri(c.handle, "");
    std::lock_guard<std::mutex> lk(stateMu_);
    handlePaths_.erase(c.handle);
    handleMetas_.erase(c.handle);
    for (auto sit = snapshots_.begin(); sit != snapshots_.end();) {
        if (sit->first.rfind(prefix, 0) == 0) sit = snapshots_.erase(sit);
        else ++sit;
    }
}

void ArchiveWasmHost::closeAllHandles() {
    for (auto &[h, oh] : handles_) {
        if (plugin_) swr_archive_close(plugin_, h);
        if (oh.fd >= 0) ::close(oh.fd);
    }
    handles_.clear();
}

void ArchiveWasmHost::workerLoop() {
    while (true) {
        Cmd cmd;
        {
            std::unique_lock<std::mutex> lk(cmdMu_);
            cmdCv_.wait(lk, [&] { return !cmds_.empty(); });
            cmd = std::move(cmds_.front());
            cmds_.pop_front();
        }
        if (cmd.kind == Cmd::Quit) break;
        switch (cmd.kind) {
        case Cmd::Open: doOpen(cmd); break;
        case Cmd::List: doList(cmd); break;
        case Cmd::Peek: doPeek(cmd); break;
        case Cmd::Extract: doExtract(cmd); break;
        case Cmd::Verify: doVerify(cmd); break;
        case Cmd::Inspect: doInspect(cmd); break;
        case Cmd::Close: doClose(cmd); break;
        case Cmd::Quit: break;
        }
    }
    closeAllHandles();
    for (auto &[_, j] : jobs_) {
        if (j.destFd >= 0) ::close(j.destFd);
    }
    jobs_.clear();
    if (plugin_) {
        swr_plugin_free(plugin_);
        plugin_ = nullptr;
    }
}

}  // namespace files
