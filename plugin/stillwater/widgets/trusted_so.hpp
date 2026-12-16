#pragma once
// The trust rules for the .so files the interface layer loads on its own (bar widgets, bar
// styles, desktop widgets): owned by you or root, in a folder owned by you or root, neither
// group- nor other-writable, a regular file (no symlinks).
#include <filesystem>
#include <functional>
#include <string>

namespace stillwater::trusted {

bool isSafeId(const std::string &s, size_t maxLen = 64);
bool isTrustedPluginFile(const std::filesystem::path &soPath);

// Each .so to try, in order: the colon-separated files or folders in $envVar (only when the
// process isn't setuid), then <data home>/stillwater/<subdir>, /usr/local/lib/stillwater/<subdir>
// and /usr/lib/stillwater/<subdir>. Canonical duplicates are skipped; untrusted files are
// reported (with `tag`) and skipped.
void forEachTrustedSo(const char *envVar, const std::string &subdir, const char *tag,
                      const std::function<void(const std::string &canonicalPath)> &f);

}  // namespace stillwater::trusted
