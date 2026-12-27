// The right end of the built-in bars, from the system's state: which status icons show (each one the
// person's choice: always, when needed, hidden: Settings > Desktop > Bar), with the glyphs and words
// they carry, what stands beside the group (tray icons, privacy, a recording), the bell. A plugin's
// bar gets the whole list and does this itself.
#ifndef STILLWATER_PARTS_BAR_RIGHT_HPP
#define STILLWATER_PARTS_BAR_RIGHT_HPP

#ifdef MYSHELL_HAVE_SKIA

#include "services/ui_service.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/bar/topbar.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace stillwater::iface {

struct BarRight {
    std::map<std::string, std::string> modes;  // by svc::launcher::statusItems() id, as stored
    int warmthK = 6500;
    int64_t recordingSec = -1;                 // -1: nothing is recorded
    bool unread = false, dnd = false;
    uint32_t rings = 0, clips = 0;
    bool moreOpen = false, bellOpen = false;
};

// `m.status` is the full list (statusIcons and what the glue adds).
void barRight(ui::BarModel &m, const svc::Status &s, const BarRight &r, const ui::Theme &t);

}  // namespace stillwater::iface

#endif
#endif
