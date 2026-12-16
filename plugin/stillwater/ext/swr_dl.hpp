#pragma once
// libstillwater_wasm, opened at run time (swr_dl.cpp).
#include <string>

namespace stillwater::ext {
// True once the library is open and speaks this API.
bool runtimeLoaded();
// Why it isn't ("" when it is).
const std::string &runtimeError();
}  // namespace stillwater::ext
