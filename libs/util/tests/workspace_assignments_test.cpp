#include "util/workspace_assignments.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <unistd.h>

using namespace stillwater::util;

int main() {
    // 1. Round-trip JSON + sanitization.
    std::vector<WorkspaceAssignment> items{
        {"  org.mozilla.firefox.desktop ", "Firefox", "", 2, true, true},
        {"notepad.exe", "Notepad", "*Untitled*", 5, false, true},
        {"", "Empty", "", 3, false, true},
        {"steam_app_*", "Steam Games", "", 99, true, false},
    };
    const auto clean = sanitizeWorkspaceAssignments(items);
    assert(clean.size() == 3);
    assert(clean[0].appId == "org.mozilla.firefox.desktop");
    assert(clean[0].workspace == 2);
    assert(clean[0].firstOnly);
    assert(clean[2].workspace == kMaxAssignedWorkspace);
    assert(!clean[2].enabled);

    const std::string encoded = encodeWorkspaceAssignmentsJson(clean);
    assert(encoded.find('\n') == std::string::npos);
    bool ok = false;
    const auto decoded = parseWorkspaceAssignmentsJson(encoded, &ok);
    assert(ok);
    assert(decoded == clean);

    // 2. Disk load/save round-trip.
    const std::string tmpDir = "/tmp/sw-ws-assign-test-" + std::to_string(::getpid());
    const std::string file = tmpDir + "/workspace_assignments.json";
    assert(saveWorkspaceAssignments(file, clean));
    const auto fromDisk = loadWorkspaceAssignments(file);
    assert(fromDisk == clean);
    std::filesystem::remove_all(tmpDir);

    // 3. Matching behavior (Linux .desktop, reverse-DNS short app_id, Wine .exe, globs, title, enabled).
    const WorkspaceAssignment firefox{"org.mozilla.firefox.desktop", "Firefox", "", 2, true, true};
    assert(assignmentMatchesWindow(firefox, "org.mozilla.firefox", "Mozilla Firefox"));
    assert(assignmentMatchesWindow(firefox, "firefox", "Mozilla Firefox"));
    assert(!assignmentMatchesWindow(firefox, "chromium", "Chromium"));

    const WorkspaceAssignment wineApp{"notepad.exe", "Notepad", "notes", 4, false, true};
    assert(assignmentMatchesWindow(wineApp, "Notepad.exe", "My Notes - Notepad"));
    assert(!assignmentMatchesWindow(wineApp, "Notepad.exe", "Untitled - Notepad"));
    assert(!assignmentMatchesWindow(wineApp, "explorer.exe", "My Notes"));

    const WorkspaceAssignment steamGlob{"steam_app_*", "Steam", "", 8, true, true};
    assert(assignmentMatchesWindow(steamGlob, "steam_app_1091500", "Cyberpunk 2077"));

    const WorkspaceAssignment disabledRule{"org.gnome.Calculator", "Calc", "", 3, false, false};
    assert(!assignmentMatchesWindow(disabledRule, "org.gnome.Calculator", "Calculator"));

    // Ensure .exe does NOT match bare "exe".
    const WorkspaceAssignment fooExe{"foo.exe", "Foo", "", 3, false, true};
    assert(!assignmentMatchesWindow(fooExe, "exe", "Something"));

    // Reserved workspaces: a bit per number, a JSON array of numbers on disk.
    const uint32_t reserved = reservedBit(3) | reservedBit(10);
    assert(encodeReservedWorkspacesJson(reserved) == "[3,10]");
    assert(encodeReservedWorkspacesJson(0) == "[]");
    bool rok = false;
    assert(parseReservedWorkspacesJson("[3, 10, 0, 11, \"x\"]", &rok) == reserved && rok);
    assert(parseReservedWorkspacesJson("{}", &rok) == 0 && !rok);
    assert(reservedBit(0) == 0 && reservedBit(11) == 0);
    const std::string rfile = file + ".reserved";
    assert(saveReservedWorkspaces(rfile, reserved | 1u));  // bit 0 is no workspace: dropped
    assert(loadReservedWorkspaces(rfile) == reserved);

    // Numbers on monitors: one monitor each way, kept across a save.
    MonitorWorkspaces mons;
    assert(setMonitorWorkspace(mons, "DP-2", 3) && setMonitorWorkspace(mons, "HDMI-A-1", 5));
    assert(encodeMonitorWorkspacesJson(mons) == "{\"DP-2\":3,\"HDMI-A-1\":5}");
    assert(setMonitorWorkspace(mons, "HDMI-A-1", 3) && mons.size() == 1 && mons["HDMI-A-1"] == 3);
    assert(!setMonitorWorkspace(mons, "DP-2", 11) && !setMonitorWorkspace(mons, "", 2));
    assert(saveMonitorWorkspaces(file + ".monitors", mons) && loadMonitorWorkspaces(file + ".monitors") == mons);
    assert(setMonitorWorkspace(mons, "HDMI-A-1", 0) && mons.empty());
    assert(parseMonitorWorkspacesJson("{\"a\":0,\"b\":12,\"c\":\"x\",\"d\":10}", &rok).size() == 1 && rok);
    assert(parseMonitorWorkspacesJson("[1]", &rok).empty() && !rok);
    std::filesystem::remove_all(tmpDir);

    std::cout << "workspace_assignments_test passed\n";
    return 0;
}
