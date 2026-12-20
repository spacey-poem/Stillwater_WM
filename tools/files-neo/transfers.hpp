#pragma once
// Copy and move jobs, run on worker threads; the window shows them as cards (sections.cpp,
// toasts()). The original Files app's FileTransfers (files/filetransfers.cpp) is the reference.
//
// Nothing is ever overwritten: an item whose name is taken lands as "name (2).ext" (also how a
// copy into the same folder duplicates). A move within a filesystem is a rename; across
// filesystems, a copy, then each original file is removed once it was copied (a folder goes
// when it's empty, so anything skipped stays where it was). Copies within a filesystem try a
// reflink (FICLONE: shared data on btrfs/XFS), then copy_file_range; across filesystems, reads
// and writes a MiB at a time. Permissions, times and xattrs (where file comments live) come along.
//
// Trouble is asked about on the job's card, never fatal on its own:
//   an error (a file that can't be read, a full disk) pauses the job with
//     Retry / Skip / Skip all / Stop;
//   a stall (a read or write that doesn't come back for 15 s: a failing or unplugged disk, a
//     network mount gone quiet) asks Wait / Skip / Stop. Skip and Stop leave the stuck thread
//     behind: the job goes on, or ends, on a thread of its own, and the window never waits on a
//     call that may never return.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace files {

class Transfers {
public:
    struct Prompt {
        enum Kind { None, Error, Stall } kind = None;
        std::string title, message;
        std::vector<std::string> choices;  // of "retry", "skip", "skipAll", "wait", "stop"
    };
    enum class State { Running, Done, Partial, Stopped, Cancelled };
    // A job as the window shows it (a snapshot)
    struct View {
        uint64_t id = 0;
        bool move = false;
        bool extract = false;            // a copy out of an archive (said so on the card)
        std::string dest;
        State state = State::Running;
        uint64_t done = 0;
        int64_t total = -1;              // bytes; -1 still adding up, 0 unknown
        int copied = 0;                  // files and links done
        size_t items = 0;                // top-level items asked for
        std::string current;             // the file it's on (a name)
        Prompt prompt;
        std::vector<std::string> skipped;  // names
        std::vector<std::string> created;  // where the top-level items ended up
    };

    struct ItemOptions {
        std::string targetName;  // empty = keep source filename
        bool replace = false;    // true = remove existing target before copying/moving
    };

    explicit Transfers(std::function<void()> wake);  // wake: any thread, wakes the window's loop
    ~Transfers();
    Transfers(const Transfers &) = delete;

    uint64_t copy(std::vector<std::string> sources, std::string dest, bool extract = false,
                  std::unordered_map<std::string, ItemOptions> itemOptions = {}) {
        return start(false, std::move(sources), std::move(dest), extract, std::move(itemOptions));
    }
    uint64_t move(std::vector<std::string> sources, std::string dest,
                  std::unordered_map<std::string, ItemOptions> itemOptions = {}) {
        return start(true, std::move(sources), std::move(dest), false, std::move(itemOptions));
    }
    void cancel(uint64_t id);
    // The job's question answered with one of its prompt's choices.
    void answer(uint64_t id, const std::string &choice);
    // Drops a finished job's card.
    void dismiss(uint64_t id);

    std::vector<View> jobs() const;
    // Each loop turn (UI thread): stall checks; the jobs that ended since the last call.
    std::vector<View> tick(uint64_t nowMs);
    bool running() const;

    struct Control;  // shared with the workers (transfers.cpp)

private:
    uint64_t start(bool move, std::vector<std::string> sources, std::string dest, bool extract = false,
                   std::unordered_map<std::string, ItemOptions> itemOptions = {});
    std::function<void()> wake_;
    std::vector<std::shared_ptr<Control>> jobs_;
    uint64_t nextId_ = 1;
};

const char *choiceLabel(const std::string &choice);

}  // namespace files
