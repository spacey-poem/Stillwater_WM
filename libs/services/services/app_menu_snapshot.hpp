#pragma once
// Compact, privacy-safe JSON snapshot of an application's exposed controls, menus, and shortcuts,
// designed to be fed to an LLM (cloud or local) to produce a curated AppMenuConfig JSON file.
//
// Privacy rules enforced here (docs/app-automation.md):
//   - Password controls are omitted / redacted.
//   - Document/page contents are never included.
//   - Short UI text previews (valueText) are capped at 120 chars.
//
// Pure C++20, no D-Bus: tests/app_menu_test.cpp.

#include "services/app_menu_config.hpp"
#include "services/atspi_reader.hpp"
#include "services/dbusmenu.hpp"

#include <string>

namespace stillwater::svc {

struct AppMenuSnapshotInput {
    std::string appId;
    std::string appName;
    std::string appClass;
    std::string windowTitle;
    int windowW = 0;
    int windowH = 0;
    const MenuTree *dbus = nullptr;
    const AtspiTree *atspi = nullptr;
    const AppMenuConfig *config = nullptr;  // optional: includes already-scanned shortcuts
    int maxControls = 200;
    int maxMenuEntries = 250;
};

// Serializes the snapshot as structured JSON ("stillwater.app-menu-snapshot/v1").
std::string buildAppMenuSnapshotJson(const AppMenuSnapshotInput &in);

// Writes the snapshot JSON atomically to `path`.
bool saveAppMenuSnapshot(const std::string &path, const AppMenuSnapshotInput &in);

}  // namespace stillwater::svc
