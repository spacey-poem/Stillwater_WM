#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::util {

// A rule that auto-places matching app windows into a numbered workspace (1..10).
struct WorkspaceAssignment {
    std::string appId;          // app_id, .desktop id, or glob pattern (e.g. "notepad.exe", "steam_app_*")
    std::string label;          // human-readable display name (defaults to appId when empty)
    std::string title;          // optional window title filter (glob or substring, case-insensitive)
    uint32_t workspace = 1;     // numbered workspace 1..10
    bool firstOnly = false;     // true: only assign the first running instance to the designated workspace
    bool enabled = true;

    bool operator==(const WorkspaceAssignment &) const = default;
};

inline constexpr uint32_t kMinAssignedWorkspace = 1;
inline constexpr uint32_t kMaxAssignedWorkspace = 10;
// The game workspace (Super+-): kept with the numbered ones as number 11, always the strip's
// last; shown only while a game is on it. The bars draw a gamepad for it, not the number.
inline constexpr uint32_t kGameWorkspace = 11;
// The agent's (plugin/stillwater/roles/agent_workspace.cpp), after that one: there while it works. The bars draw its icon.
inline constexpr uint32_t kAgentWorkspace = 12;

// Normalize workspace to 1..10, trim fields, drop empty appId entries.
std::vector<WorkspaceAssignment> sanitizeWorkspaceAssignments(std::vector<WorkspaceAssignment> items);

// Single-line JSON array encoding (safe for line-based IPC and disk storage).
std::string encodeWorkspaceAssignmentsJson(const std::vector<WorkspaceAssignment> &items);
std::vector<WorkspaceAssignment> parseWorkspaceAssignmentsJson(std::string_view text, bool *ok = nullptr);

std::vector<WorkspaceAssignment> loadWorkspaceAssignments(const std::string &path);
bool saveWorkspaceAssignments(const std::string &path, const std::vector<WorkspaceAssignment> &items);

// True if `rule` is enabled and matches a window with `winAppId`, `winTitle`, and optional
// resolved desktop catalog key `catalogAppKey` (e.g. "org.mozilla.firefox").
bool assignmentMatchesWindow(const WorkspaceAssignment &rule,
                             std::string_view winAppId,
                             std::string_view winTitle,
                             std::string_view catalogAppKey = {});

// Reserved numbered workspaces: a new window opens on one only if a rule assigns it there;
// any other spawns outside it, on the strip. The person may still drag a window in or move
// it with Super+Shift+N. A bit per number: bit n (1..10) set = reserved.
// Kept in workspace_reserved.json as a JSON array of numbers ("[3,5]").
inline constexpr uint32_t reservedBit(uint32_t n) {
    return n >= kMinAssignedWorkspace && n <= kMaxAssignedWorkspace ? (1u << n) : 0u;
}
inline constexpr uint32_t kReservedMask = ((1u << (kMaxAssignedWorkspace + 1)) - 1) & ~1u;
std::string encodeReservedWorkspacesJson(uint32_t mask);
uint32_t parseReservedWorkspacesJson(std::string_view text, bool *ok = nullptr);
uint32_t loadReservedWorkspaces(const std::string &path);
bool saveReservedWorkspaces(const std::string &path, uint32_t mask);

// Numbered workspaces that live on an extra monitor: connector name -> number (1..10), a number
// on one monitor only. Kept in workspace_monitors.json as a JSON object ({"DP-2":3}).
using MonitorWorkspaces = std::map<std::string, uint32_t>;
std::string encodeMonitorWorkspacesJson(const MonitorWorkspaces &map);
MonitorWorkspaces parseMonitorWorkspacesJson(std::string_view text, bool *ok = nullptr);
MonitorWorkspaces loadMonitorWorkspaces(const std::string &path);
bool saveMonitorWorkspaces(const std::string &path, const MonitorWorkspaces &map);
// `name` gets number `n` (0: none); another monitor that had it loses it. False: no such number.
bool setMonitorWorkspace(MonitorWorkspaces &map, const std::string &name, uint32_t n);

}  // namespace stillwater::util
