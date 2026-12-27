#pragma once
// The navigation tree's folders, read without ever making the window's thread wait. A folder is
// listed on a thread of its own when the tree first asks for it, and which of its subfolders
// have folders themselves (the disclosure arrows) is found out after that. One job at a time per
// mount, so a disk that stops answering holds up its own folders only.
//
// What was read is kept and watched (inotify, folders only): a change reads that folder again,
// and nothing else. The old answer is shown until the new one is there.
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace files {

class NavTree {
public:
    struct Entry {
        std::string name, path;
        bool known = false;          // its subfolders have been looked at
        bool visibleSubs = false;    // it has folders that aren't hidden
        bool hiddenSubs = false;     // it has hidden ones
    };

    explicit NavTree(std::function<void()> wake);  // wake: any thread, wakes the window's loop
    ~NavTree();
    NavTree(const NavTree &) = delete;

    // The folders in dir, sorted, hidden ones too. nullptr while they are being read for the first
    // time (asking is what starts it). Good until the next take().
    const std::vector<Entry> *children(const std::string &dir);
    // As children(), but never starts a read
    const std::vector<Entry> *cached(const std::string &dir) const;
    // A mount where each folder is slow to list: arrows aren't looked for (every folder has one)
    static bool slow(const std::string &dir);

    void changed(const std::string &dir);  // something in or about dir changed: read it again
    void changedAll();                     // the mounts changed

    // Results in from the threads. True when the tree looks different.
    bool take();
    bool busy() const;

    int watchFd() const { return fd_; }  // inotify, for the window's poll()
    void drainWatches();

private:
    struct Job {
        std::string dir, mount;
        std::vector<std::string> probe;  // empty: list dir; else look into these children of it
    };
    struct Result {
        Job job;
        std::vector<Entry> entries;
        int watch = -1;
    };
    struct Box {  // what the threads share; outlives the tree if one is stuck
        std::mutex mu;
        std::vector<Result> done;
        std::function<void()> wake;
        int fd = -1;  // inotify; closed with the last thread, which adds its watch without the lock
        ~Box();
    };
    struct Dir {
        std::vector<Entry> entries;
        bool listed = false, listing = false, stale = false;
    };

    void list(const std::string &dir);
    void probe(const std::string &dir, std::vector<std::string> names);
    void start();  // the queued jobs whose mount is free

    std::shared_ptr<Box> box_;
    int fd_ = -1;
    std::unordered_map<std::string, Dir> dirs_;
    std::unordered_multimap<int, std::string> watches_;  // one folder may be shown by two paths (a link)
    std::deque<Job> queue_;
    std::unordered_map<std::string, int> running_;  // by mount
};

}  // namespace files
