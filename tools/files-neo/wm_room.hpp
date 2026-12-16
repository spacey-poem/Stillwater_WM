#pragma once
// What myshell-wm.sock says about room on the current workspace, and the placement of the
// next window this program starts (LAUNCH_PLACEMENT, used once by the compositor).
#include <string>

namespace files {

struct WorkspaceRoom {
    bool known = false;  // false: the compositor didn't answer (not running, or another one)
    int count = 0;       // windows tiled on the active workspace
    int spawnLimit = 0;  // a plain new window opens here below this, on a new workspace from it
    int max = 0;         // the most a workspace holds
};

WorkspaceRoom queryWorkspaceRoom();
// where: "here" | "new" | "auto". False when the socket isn't there.
bool setLaunchPlacement(const std::string &where);

}  // namespace files
