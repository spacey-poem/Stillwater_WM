#pragma once

#include "include/core/SkImage.h"
#include "include/core/SkRect.h"
#include "include/core/SkRefCnt.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::ui {

struct Storyboard {
    int cols = 0, rows = 0;
    int frameW = 0, frameH = 0;
    int frames = 0;
    std::vector<int64_t> timesMs;
    sk_sp<SkImage> sprite;

    bool valid() const {
        return cols > 0 && rows > 0 && frameW > 0 && frameH > 0 && frames > 0 && sprite != nullptr;
    }

    SkIRect frameRect(int i) const {
        if (i < 0 || i >= frames || cols <= 0 || rows <= 0) return SkIRect::MakeEmpty();
        return SkIRect::MakeXYWH((i % cols) * frameW, (i / cols) * frameH, frameW, frameH);
    }
};

struct ThumbInfo {
    sk_sp<SkImage> image;                  // poster or image thumbnail
    std::shared_ptr<Storyboard> story;     // video storyboard (if available)
    bool isVideo = false;
    bool checked = false;
};

class ThumbnailCache {
public:
    ThumbnailCache();
    ~ThumbnailCache();

    // Reset budget at start of paint frame
    void frame(int budget = 6);

    // Set callback to wake event loop when background thumbnail generation completes
    void setWakeCallback(std::function<void()> cb);

    // Look up or load/generate thumbnail for file at path.
    // needWake is set to true if loading is in progress and another frame should be drawn.
    ThumbInfo get(const std::string &path, const std::string &mime, int64_t mtime, int64_t size, bool &needWake);

    // Check if thumbnail generation for path is currently pending in background
    bool isPending(const std::string &path);

    // Render an icon or image directly with Skia (SVGs via SkSVGDOM, rasters via SkImages::DeferredFromEncodedData)
    sk_sp<SkImage> loadIconOrImage(const std::string &path, int targetSize = 96);

    // Freedesktop specification helpers
    static std::string canonicalUri(const std::string &path);
    static std::string uriMd5(const std::string &uri);
    static std::string cacheRoot();
    // A thumbnail just landed in cacheRoot() from elsewhere (another account's agent, phase 7):
    // every cache forgets its misses and failures and looks again.
    static void retryMisses();
    static void setVaultThumbnailsEnabled(bool on);
    static bool vaultThumbnailsEnabled();
    void invalidatePrefix(const std::string &prefix);
    static bool isVideoMime(const std::string &mime, const std::string &path);
    static bool isImageMime(const std::string &mime, const std::string &path);
    static bool isPdfMime(const std::string &mime, const std::string &path);
    static bool isAudioMime(const std::string &mime, const std::string &path);
    // An AppImage: its thumbnail is its own icon, read from its image (never run)
    static bool isAppImageMime(const std::string &mime, const std::string &path);
    // A Windows program (.exe): its thumbnail is the icon in its resources (util/pe_icon, never run)
    static bool isWindowsExeMime(const std::string &mime, const std::string &path);

    // Freedesktop thumbnail writer (public static helper)
    static bool contributeFreedesktop(const std::string &path, const std::string &uri, const std::string &md5,
                                      const std::string &mime, int64_t mtime, int64_t size,
                                      const sk_sp<SkImage> &image);

    // myshell-v2 CBOR metadata writer
    static bool writeV2Cbor(const std::string &uri, const std::string &md5,
                            int64_t mtime, int64_t size,
                            int cols, int rows, int fw, int fh,
                            const std::vector<int64_t> &timesMs);

private:
    struct Job {
        std::string path;
        std::string mime;
        int64_t mtime = 0;
        int64_t size = 0;
    };

    struct CacheEntry {
        ThumbInfo info;
        int64_t mtime = 0;
        int64_t size = 0;
    };

    ThumbInfo loadThumbnail(const std::string &path, const std::string &mime, int64_t mtime, int64_t size);
    ThumbInfo loadVaultThumbnail(const std::string &vMount, const std::string &vRel,
                                 const std::string &path, const std::string &mime);
    sk_sp<SkImage> lookupFreedesktop(const std::string &uri, const std::string &md5, int64_t mtime, int64_t size);
    std::shared_ptr<Storyboard> loadStoryboard(const std::string &uri, const std::string &md5, int64_t mtime);

    void requestGeneration(const std::string &path, const std::string &mime, int64_t mtime, int64_t size);
    void requestDriveThumbnail(const std::string &path, const std::string &mime, int64_t mtime, int64_t size);
    void workerLoop();
    void driveWorkerLoop();
    void processJob(const Job &job);
    void processDriveJob(const Job &job);
    void processBatch(std::vector<Job> &batch);
    void processAppImageJob(const Job &job);
    void processExeJob(const Job &job);
    bool ensureWorker();
    void closeWorker();
    void drainCompleted();

    pid_t workerPid_ = -1;
    int workerFd_ = -1;
    int64_t nextJobId_ = 1;

    std::map<std::string, CacheEntry> cache_;
    std::map<std::string, sk_sp<SkImage>> iconImages_;
    int budget_ = 6;

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    std::set<std::string> pending_;
    std::set<std::string> failed_;
    uint64_t retrySeen_ = 0;  // retryMisses()' count when the misses were last forgotten
    std::vector<std::string> completed_;
    std::map<std::string, CacheEntry> readyAsync_;
    // Vault files the vault was asked to thumbnail: path -> {mime, mtime, size, give-up time}.
    struct VaultWatchEntry {
        std::string vMount;
        std::string vRel;
        std::string mime;
        int64_t mtime = 0;
        int64_t size = 0;
        std::chrono::steady_clock::time_point deadline;
    };
    std::map<std::string, VaultWatchEntry> vaultWatch_;
    std::thread worker_;
    std::condition_variable driveCv_;
    std::deque<Job> driveQueue_;
    std::vector<std::thread> driveWorkers_;
    std::atomic<bool> stopWorker_{false};
    std::function<void()> wakeCb_;
};

}  // namespace stillwater::ui
