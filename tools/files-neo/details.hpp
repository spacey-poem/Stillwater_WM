#pragma once
// What the details pane shows that takes reading (the original Files app's FileDetails): the
// quick part from a stat (owner, times, link target, comment, trash record), then what takes
// longer from the same thread: an image's dimensions, a folder's total size and file count
// (filled in as it's counted). Nothing here runs on the window's thread; the pane asks every
// frame and gets what's known so far.
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace files {

class Details {
public:
    struct Info {
        std::string key;
        bool ready = false;          // the stat part is in
        bool stuck = false;          // its drive didn't answer
        // one item
        std::string owner, accessed, created, changed, linkTarget, dims;
        bool linkBroken = false;
        // owner and mode (the page's permissions card)
        bool haveMode = false;
        uint32_t mode = 0, uid = 0, gid = 0;  // st_mode & 07777
        bool isDir = false;
        std::string user, group;
        bool canComment = false;
        std::string comment;
        std::string trashFrom, trashDeleted;
        // folders (one, or among a selection): totals as they're counted
        bool counting = false, counted = false;
        bool shallow = false;        // a slow mount: its top level only
        bool truncated = false;      // stopped at kMaxEntries
        uint64_t bytes = 0, files = 0, folders = 0;
    };
    static constexpr uint64_t kMaxEntries = 500000;

    explicit Details(std::function<void()> wake);  // wake: any thread
    ~Details();
    Details(const Details &) = delete;

    // The info for paths (one item, or a selection); stamp changes (an mtime, a size) read it again.
    Info get(const std::vector<std::string> &paths, const std::string &mime, int64_t stamp);
    // Read it again on the next get() (a comment was written, the folder changed).
    void invalidate();

    struct Shared {
        std::mutex mu;
        std::atomic<uint64_t> gen{0};
        Info info;
        bool running = false;  // a read is in flight (under mu)
    };

private:
    std::function<void()> wake_;
    std::shared_ptr<Shared> sh_ = std::make_shared<Shared>();
    std::string key_;
    std::vector<std::string> paths_;  // what key_ was read for
};

}  // namespace files
