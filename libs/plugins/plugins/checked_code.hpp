// A package's code as it may run in a process of its own (stillwater-app, stillwater-lock-view).
#pragma once

#include "plugins/package.hpp"

#include <string>

namespace stillwater::plugins {

// The folder the hosts read is a copy in the person's cache, where any program of theirs can write: a signed
// package's manifest and `part` are read again and checked against its signature, and the code runs from
// memory that can't change. `wasm`: its path ("" the package's own file). `publisher`: who signed it, "system",
// or "" for an unsigned one. A system package is root's, file by file. "" or why not.
std::string checkedCode(Package &pkg, std::string Manifest::*part, std::string &wasm, std::string &publisher);

}  // namespace stillwater::plugins
