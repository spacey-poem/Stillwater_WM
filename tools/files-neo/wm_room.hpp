#pragma once
// What myshell-wm.sock says about room on the current workspace, and the placement of the
// next window this program starts (LAUNCH_PLACEMENT, used once by the compositor).
#include <string>

namespace files {

struct WorkspaceRoom {
    bool known = false;  // false: the compositor didn't answer (not running, or another one)
    int count = 0;       // windows tiled on the active workspace
    int max = 0;         // the most it takes: the next window opens here below this, else on a new workspace
};

WorkspaceRoom queryWorkspaceRoom();
// where: "here" | "new" | "auto". False when the socket isn't there.
bool setLaunchPlacement(const std::string &where);

}  // namespace files
