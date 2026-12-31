#pragma once
// Background app parts (docs/plugins.md "Background apps"): `stillwater-app --service <package>` for
// packages whose manifest has "background" and that were granted it. "always" is kept running (a crash:
// again after 5 s, doubling to 10 min); "interval" is started when its time comes. The core keeps the
// processes over a hot reload (Host::processOpen brings them back).
#include "stillwater/plugin.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace stillwater::ext {

class Env;

class Background {
public:
    struct Want {
        std::string id, dir;  // dir: the package's folder; another one is another version
        bool always = false;
        uint64_t everyMs = 0;
    };
    explicit Background(Env &env);
    // Every second while waiting(), else now and then: starts what is due (one at a time), tells what isn't wanted any more to leave (it
    // goes when it has no window open).
    void sync(const std::vector<Want> &wants);
    bool waiting() const;  // sync() has something to start in the next seconds, or to look at again
    void opened(ms_handle process, const std::string &id);  // after a reload
    bool exited(ms_handle process, int32_t status);         // false: not one of these
    std::string describe(const std::string &id) const;      // for `msg plugin pkg info`

private:
    struct Job {
        Want want;
        ms_handle process = 0;
        uint64_t startedMs = 0, dueMs = 0;  // Env::nowMs
        uint32_t delayMs = 0;
        bool leaving = false;  // told to go
        bool done = false;     // an "always" one that quit by itself: not again until turned on again
        uint32_t runs = 0;
        int32_t lastStatus = 0;
    };
    Env &env_;
    uint64_t bornMs_;
    bool changed_ = false;  // one ended since the last sync()
    std::map<std::string, Job> jobs_;
    bool due(const Job &j, uint64_t now) const;
};

}  // namespace stillwater::ext
