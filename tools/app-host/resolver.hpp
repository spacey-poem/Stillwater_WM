// Host-brokered web embed resolver (sdk/wit/web-resolver.wit).
#pragma once

#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace swapp {

class Outside;

class Resolver {
public:
    Resolver(Outside &outside, std::string pkgId);
    ~Resolver();
    Resolver(const Resolver &) = delete;
    Resolver &operator=(const Resolver &) = delete;

    int32_t call(const swr_resolve_call &c, swr_out *out, swr_out *err);

    enum class Kind { Resolve, Auth, Extract };
    struct Finished {
        uint32_t id = 0;
        Kind kind = Kind::Resolve;
        bool ok = false;
    };

    std::vector<int> fds() const;
    void dispatch();
    std::vector<Finished> finished();
    bool hasFinished() const { return !told_.empty(); }

    struct Job;

private:
    void finishJob(Job &j);

    Outside &outside_;  // starts the helpers; learns where they found a stream
    std::string pkgId_;
    std::string helperPath_;
    std::string extractPath_;
    uint32_t nextId_ = 1;
    std::map<uint32_t, std::unique_ptr<Job>> running_;
    std::map<uint32_t, std::unique_ptr<Job>> done_;
    std::vector<Finished> told_;
};

}  // namespace swapp
