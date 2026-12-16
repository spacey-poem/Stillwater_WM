// Small helpers: $XDG_CONFIG_HOME/stillwater paths (migrating once from myshell), JSON strings.
#pragma once

#include <string>
#include <string_view>

namespace stillwater::iface {

// One-time copy from legacyDir to targetDir when targetDir does not exist yet.
void migrateDirOnce(std::string_view legacyDir, std::string_view targetDir);

// $XDG_CONFIG_HOME/stillwater/<file> (created if missing; migrated once from myshell), "" without a home.
std::string configPath(std::string_view file);
// The same under the account on screen's config folder (util/account.hpp): for that account's
// own files (app_theme.json, skia_bar.conf, ...). The primary's own path while it's on screen.
std::string accountConfigPath(std::string_view file);

std::string jsonEscape(std::string_view s);

}  // namespace stillwater::iface
