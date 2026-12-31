// The sealed settings, from the asking side (docs/storage.md "Sealed settings"): kept by root's stillwater-storaged, encrypted, given only to
// the programs they are for (system/storage/settings.hpp says which). Each had a plain file before, `plain`: it is taken in once, the first
// time there is no sealed one, and never looked at again.
//
// Without the service (or with one from before this), and in tests (STILLWATER_STORAGE_DIR), the plain file is it, as before. With it, a
// program that can't show who it is, or before storage is unlocked, gets Shut: never the plain file, or anything could put one there.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::sealed {

enum class Got { Ok, None, Shut };  // Shut: `why` says it to the person

Got read(const std::string &name, const std::string &plain, std::string &text, std::string &why, int timeoutMs = 3000);
bool write(const std::string &name, const std::string &plain, const std::string &text, std::string &why, int timeoutMs = 3000);

// Many small ones under `prefix` ("agent-history/"), one a file in the folder `plain`; `tail`: how their names end.
// `taken`: the setting that says that the plain ones came in.
struct Shelf {
    std::string prefix, plain, tail, taken;
    std::vector<std::pair<std::string, size_t>> list(std::string &why) const;  // names without the prefix, sizes
    Got read(const std::string &name, std::string &text) const;
    bool begin(const std::string &name, const std::string &line) const;
    bool add(const std::string &name, const std::string &line) const;  // false when it was dropped meanwhile
    bool drop(const std::string &name) const;
};

// Whether the service is there: else what is said to be sealed is in plain files.
bool there();

// A process of this account that can't be looked into (mode 711): Settings' or the web agent's path, "" if it is neither.
std::string exeOf(uint32_t pid, int timeoutMs = 250);

}  // namespace stillwater::sealed
