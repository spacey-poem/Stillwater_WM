// Where the windows were on a core that is gone, for the interface on the one after it (docs/split-plan.md, section 18): the
// last interface's stash, kept by stillwater-person. Windows have new numbers there, so each is known by its process, or,
// where that ended, by its app id and title. Knows neither the core nor the interface.
#ifndef STILLWATER_PARTS_COMEBACK_HPP
#define STILLWATER_PARTS_COMEBACK_HPP

#include "roles/tile_tree.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace stillwater::iface {

class Comeback {
public:
    struct Was {
        uint64_t id = 0;     // then
        uint32_t pid = 0;
        uint64_t start = 0;  // of the process (procStart): numbers are used again
        uint32_t ws = 0;     // the workspace it is on, or comes back to
        uint32_t fixed = 0;  // its number, if it is a numbered one
        bool minimized = false, floating = false;
        std::string output;  // the extra monitor's name
        std::string app, title;
        std::vector<std::string> scopes;  // the systemd scopes its process and those that started it ran in
        uint64_t now = 0;  // its number here: it is back
    };
    static void save(std::ostream &o, const Was &w);
    static uint64_t procStart(uint32_t pid);  // 0: there is none

    // A line of that stash: false if it isn't about windows.
    bool line(const std::string &kind, std::istream &in);
    bool on() const { return !all_.empty(); }

    // Which one this is, if any: it is that one from here on.
    const Was *claim(uint64_t now, uint32_t pid, uint64_t start, const std::string &app, const std::string &title);
    const Was *of(uint64_t now) const;
    // Its workspace's tiles as they were, with those `there` says are there now, and it.
    tiling::Lanes lanes(const Was &w, const std::function<bool(uint64_t)> &there) const;
    // The apps whose windows aren't back and whose processes ended; each once, in their order.
    std::vector<std::string> ended() const;
    // The scopes of the windows whose app `is` says it is, where that has ended; they are forgotten here.
    std::vector<std::string> takeScopes(const std::function<bool(const Was &)> &is);
    // This app is being opened again: its next windows are the ones it had, whatever their titles.
    void reopening(const std::string &app) { reopened_[app] = true; }

    uint32_t active = 0;        // the workspace on screen then
    uint32_t activeFixed = 0;
    uint64_t focused = 0;
    std::map<uint64_t, ms_rect> floats;  // the person's (float-user), by their numbers then
    std::map<uint64_t, bool> onTop;
    std::set<uint32_t> floating;         // the workspaces whose windows floated
    std::map<uint64_t, ms_rect> frees;   // where the ones that float were (roles/floating.cpp)
    const std::vector<Was> &all() const { return all_; }
    // For tests: what procStart would say.
    std::function<uint64_t(uint32_t)> alive = procStart;

private:
    std::vector<Was> all_;
    std::vector<tiling::Lanes> trees_;
    std::map<std::string, bool> reopened_;
};

}  // namespace stillwater::iface

#endif
