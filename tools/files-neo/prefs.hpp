#pragma once
// The window's view preferences, kept across starts (the original Files app's Settings
// "View" category): $XDG_CONFIG_HOME/myshell/files-neo.conf, one key=value per line.
// Unknown keys and bad values are ignored, so an old or hand-edited file never fails a start.
#include <string>

namespace files {

struct Prefs {
    std::string viewMode = "grid";        // grid | list
    std::string recentViewMode = "list";  // Recent's own
    float zoom = 1.f;                     // 0.6 .. 2.4 (Ctrl +/-)
    bool showHidden = false;
    std::string sortKey = "name";         // name | modified | size | kind
    bool sortDescending = false;
    std::string groupBy = "none";         // none | modified | size | type
    bool detailsPane = true;
    std::string paneTab = "details";      // details | tree
    float paneWidth = 280.f;
    bool sidebar = true;                  // the shelf open (when the window is wide enough)
    bool toggleSelect = true;             // click: true = the new method (adds/toggles one item), false = regular (only that item)
    bool extractToFolder = true;          // the Extract dialog's last pick: "Extract to “name/”" over "Extract here"
    std::string windowsRunner = "auto";   // auto | wine | proton: what opens a Windows program (windows_apps.hpp)
    std::string currentStack;             // the file stack last shown or made (stacks.hpp): its id

    std::string serialize() const;
    static Prefs parse(const std::string &text);
    static std::string path();
    static Prefs load();
    bool save() const;  // written to a temporary file, then renamed over: never half a file
};

}  // namespace files
