#pragma once
// Shared wire model for context-aware internal application menus over myshell-wm.sock.
// Internal apps (files-neo, Settings, ...) send:
//   APP_MENU_STATE <json>
//   APP_MENU_CLEAR
// The plugin answers with:
//   EVENT:APP_MENU_ACTION <action_id>
//   EVENT:APP_MENU_FILTER <query>
//
// Pure C++20, no D-Bus / Wayland / Skia dependencies.

#include "services/dbusmenu.hpp"
#include "util/json.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct InternalMenuAction {
    std::string id;
    std::string label;
    std::string icon;
    std::string shortcut;
    bool enabled = true;
    bool destructive = false;
    bool separator = false;
    int toggleState = -1;  // -1 none, 0 off, 1 on
    bool operator==(const InternalMenuAction &) const = default;
};

struct InternalMenuGroup {
    std::string title;
    std::vector<InternalMenuAction> items;
    bool operator==(const InternalMenuGroup &) const = default;
};

struct InternalMenuFilter {
    bool supported = false;
    std::string value;
    std::string placeholder;
    bool operator==(const InternalMenuFilter &) const = default;
};

struct InternalMenuState {
    uint32_t pid = 0;
    std::string app;
    std::string context;  // "folder", "selection", "context", "viewer", "page", "settings", ...
    std::string title;
    InternalMenuFilter filter;
    std::vector<InternalMenuGroup> menus;
    bool operator==(const InternalMenuState &) const = default;
};

// Serializes/parses the single-line JSON payload for APP_MENU_STATE.
std::string dumpInternalMenuState(const InternalMenuState &st);
bool parseInternalMenuState(std::string_view jsonText, InternalMenuState &out);

// Converts an InternalMenuState into a MenuTree with deterministic ids (>= kInternalMenuFirstId)
// and records id -> actionId mapping for EVENT:APP_MENU_ACTION dispatch.
constexpr int kInternalMenuFirstId = 1 << 28;
MenuTree buildInternalMenuTree(const InternalMenuState &st, std::vector<std::string> &actionIds);

// True if `appId` is a known Stillwater internal app that supplies its own live menu.
bool isInternalMenuApp(std::string_view appId);

}  // namespace stillwater::svc
