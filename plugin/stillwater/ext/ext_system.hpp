// Who may read the system's parts and act on them (ext_system.cpp; WIT sdk/wit/system.wit).
#pragma once

#include "ext/ext_internal.hpp"

namespace stillwater::ext {

struct SystemAct {
    std::string action, target;
    double value = 0;
};

// swr_host.system for one plugin; an accepted action is put in `acts`, for after the call. < 0 refused.
int32_t systemOp(Instance &inst, std::vector<SystemAct> &acts, uint32_t op, std::string_view in, swr_out *out);
bool actionAllowed(const Instance &inst, const std::string &action);

}  // namespace stillwater::ext
