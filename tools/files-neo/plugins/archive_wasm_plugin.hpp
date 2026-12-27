#pragma once
// Lazy off-thread host for `world files-archive` (packages/archive, archive.wasm).
//
// Design:
//   - Discovery reads only manifests at startup: zero WASM is loaded or compiled until a user
//     actually opens, peeks, or extracts a matching archive.
//   - One dedicated worker thread owns the single-threaded `swr_plugin*` instance (honouring
//     swr.h's single-thread rule). The UI thread never calls into WASM directly.
//   - The plugin has NO ambient filesystem access: it reads bytes only through host-issued
//     O_RDONLY handles (<= 4 MiB/call) and extracts only beneath a user-chosen destination dir
//     enforced via openat2(RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS) (with O_NOFOLLOW fallback).
//   - Any unsupported format, encryption, missing/disabled plugin, or trap emits Result::Fallback
//     so Files seamlessly delegates to `myshell-archive`.
#include "fs_model.hpp"
#include "inspector_doc.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace files {

class ArchiveWasmHost {
public:
    struct Meta {
        std::string format, method, oneFolder;
        uint64_t fileCount = 0, folderCount = 0, unpackedBytes = 0;
        bool encrypted = false, hasUnsafePaths = false;
    };

    struct PendingAction {
        enum Kind { Browse, Extract } kind = Browse;
        std::string inner;
        bool toFolder = true;
        std::string dest;
    };

    struct Result {
        enum Kind {
            Opened,
            Listed,
            Peeked,
            Extracted,
            Verified,
            Inspected,
            Fallback,
            Error,
            Toast,
        } kind = Opened;
        uint32_t handle = 0;
        std::string archive;       // source archive path on disk
        std::string uri;           // archive-wasm://<handle>/<inner>
        std::string inner;
        PendingAction action;
        Meta meta;
        std::vector<FileItem> items;
        std::string bytes;         // peeked file contents (or written temp path)
        std::string message;
        int severity = 1;          // 0 debug, 1 info, 2 warn, 3 error
        std::vector<std::string> created;
        std::vector<std::string> skipped;
        bool ok = false;
        InspectorDoc doc;
    };

    struct Progress {
        uint32_t job = 0;
        uint64_t done = 0;
        uint64_t total = 0;
        std::string current;
        std::string archive;
        bool active = false;
    };

    static constexpr const char *kScheme = "archive-wasm://";

    explicit ArchiveWasmHost(std::function<void()> wake,
                             std::string targetPackageId = "dev.stillwater.archive",
                             std::vector<std::string> defaultExts = {},
                             bool allowDirs = false);
    ~ArchiveWasmHost();
    ArchiveWasmHost(const ArchiveWasmHost &) = delete;
    ArchiveWasmHost &operator=(const ArchiveWasmHost &) = delete;

    // URI helpers (cheap, UI-thread safe, no WASM calls)
    static bool isUri(const std::string &path);
    static bool parseUri(const std::string &uri, uint32_t *handle, std::string *inner);
    static std::string makeUri(uint32_t handle, const std::string &inner);

    // True when an enabled archive.wasm package claims this archive's extension (manifest/cache only).
    bool available() const;
    bool supports(const std::string &archivePath) const;

    // Async requests (UI thread -> worker thread; results arrive via poll() + wake())
    void open(const std::string &archivePath, PendingAction action);
    void listDir(uint32_t handle, const std::string &inner, bool showHidden);
    void peekToTemp(uint32_t handle, const std::string &inner, const std::string &name, uint32_t maxBytes = 64u << 20);
    void extract(const std::string &archivePath, const std::string &inner, const std::string &destDir, bool toFolder);
    void verify(const std::string &archivePath);
    void inspect(const std::string &archivePath);
    void forceFallback(const std::string &archivePath);
    void close(uint32_t handle);

    // UI-thread snapshot & metadata reads (lock-light, never call WASM)
    bool hasSnapshot(const std::string &uri) const;
    std::vector<FileItem> snapshotItems(const std::string &uri) const;
    std::string sourcePathFor(uint32_t handle) const;
    std::vector<Crumb> crumbsFor(const std::string &uri) const;
    std::optional<Meta> metaFor(uint32_t handle) const;
    // Returns cached InspectorDoc; sets *failed = true if this archive fell back (use built-in page).
    std::optional<InspectorDoc> inspectorFor(const std::string &archivePath, bool *failed = nullptr) const;
    Progress progress() const;

    // Drain completed results on the UI thread.
    std::vector<Result> poll();

    // Host callback trampoline (worker thread only).
    int32_t handleArchiveHost(uint32_t op, uint32_t id, uint64_t offset, uint32_t len, int32_t flag,
                              swr_str path, swr_bytes data, swr_out *out, swr_out *err);

private:
    struct Cmd {
        enum Kind { Open, List, Peek, Extract, Verify, Inspect, Close, Quit } kind = Quit;
        uint32_t handle = 0;
        std::string archive;
        std::string inner;
        std::string name;
        std::string dest;
        bool toFolder = true;
        bool showHidden = false;
        uint32_t maxBytes = 0;
        PendingAction action;
    };

    struct OpenHandle {
        int fd = -1;
        std::string path;
        std::string name;
        uint64_t size = 0;
        int64_t mtimeSec = 0;
        Meta meta;
    };

    struct Job {
        int destFd = -1;
        std::string destPath;
        std::string archive;
    };

    void discoverPackage();
    void ensureWorker();
    void workerLoop();
    bool ensureLoaded();
    void quarantine(const char *what, swr_status st);
    void enqueue(Cmd cmd);
    void emit(Result r);

    void doOpen(const Cmd &c);
    void doList(const Cmd &c);
    void doPeek(const Cmd &c);
    void doExtract(const Cmd &c);
    void doVerify(const Cmd &c);
    void doInspect(const Cmd &c);
    void doClose(const Cmd &c);

    bool openDirBeneath(int rootFd, const std::vector<std::string> &parts, bool create, int *outFd, std::string &err);
    bool openFileBeneath(int rootFd, const std::vector<std::string> &parts, bool truncate, int *outFd, std::string &err);
    void closeAllHandles();

    std::function<void()> wake_;
    std::string targetPackageId_;
    bool allowDirs_ = false;

    // Package metadata (discovered once, never loads WASM eagerly)
    bool hasPkg_ = false;
    stillwater::plugins::Package pkg_;
    uint32_t grantedPerms_ = 0;
    std::vector<std::string> exts_;

    // Worker thread state
    std::mutex cmdMu_;
    std::condition_variable cmdCv_;
    std::deque<Cmd> cmds_;
    bool workerStarted_ = false;
    std::atomic<bool> stopping_{false};
    std::thread worker_;

    // Owned exclusively by worker thread once started:
    swr_plugin *plugin_ = nullptr;
    swr_host host_{};
    bool loadAttempted_ = false;
    bool quarantined_ = false;
    uint32_t nextHandle_ = 1;
    uint32_t nextJob_ = 1;
    std::map<uint32_t, OpenHandle> handles_;
    std::map<uint32_t, Job> jobs_;

    // Shared UI-readable state (tiny mutexes)
    mutable std::mutex stateMu_;
    std::map<uint32_t, std::string> handlePaths_;
    std::map<uint32_t, Meta> handleMetas_;
    std::map<std::string, std::vector<FileItem>> snapshots_;
    std::map<std::string, InspectorDoc> inspectors_;
    std::map<std::string, bool> inspectorFallback_;
    Progress progress_;

    std::mutex outMu_;
    std::vector<Result> out_;
};

}  // namespace files
