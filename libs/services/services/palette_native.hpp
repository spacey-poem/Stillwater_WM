#pragma once
// The command palette's native providers: the plugin's own sources of rows, in place of the
// shell's (MyShell repo: apps/*provider.cpp, system/*provider.cpp, which push into
// CommandPaletteManager over Qt and come here as SHELL_PALETTE lines).
//
// A native provider speaks the same push the shell does: its whole state as one SHELL_PALETTE
// `provider` line (services/palette_model.cpp has the format), built here from plain structs.
// It takes its group over: the shell's line for that group is dropped from then on
// (ipc/palette_native.cpp), so the two run side by side while providers move one at a time.
//
// No host calls and no Skia: the owners (ipc/palette_native.cpp) gather the rows and act on picks.

#include <map>
#include <string>
#include <vector>

namespace stillwater::svc {

// An item, context menu entry or child: the D-Bus (sssssb) struct.
struct NativeEntry {
    std::string id, text, desc, icon, action;  // icon: a theme or app icon name, image://appicon/<name>, symbol:<glyph>
    bool compact = false;
};

struct NativeRows {
    std::vector<NativeEntry> items;
    std::map<std::string, std::vector<NativeEntry>> ctx;       // by item id
    std::map<std::string, std::vector<NativeEntry>> children;  // by parent item id
};

// encodeURIComponent's encoding (what every field of a SHELL_PALETTE line is in).
std::string paletteEnc(const std::string &s);
// `provider <pid> <group> <items> <ctx> <children>` (without the SHELL_PALETTE word).
std::string paletteProviderLine(const std::string &pid, const std::string &group, const NativeRows &rows);

}  // namespace stillwater::svc
