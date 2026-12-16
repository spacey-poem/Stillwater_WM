#pragma once
// The file picker apps get through xdg-desktop-portal (FileChooser), as the service
// (service.cpp) and the picker window (app.cpp, picker mode) pass it between them.
//
// The service takes the portal's call, starts `myshell-files-neo --pick 3` with the Request on
// its stdin, and reads the Result from fd 3 once the window is done: one process per dialog,
// so a dialog that hangs or crashes takes nothing else with it. Both travel as text, a line per
// field, tab-separated, with \\, \t and \n escaped.
//
// The reference is the original Files app's picker (files/portalfilechooser.cpp, PickerBar.qml).
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace files::picker {

struct Rule {
    uint32_t type = 0;          // 0 a glob ("*.png"), 1 a MIME type ("image/png", "image/*")
    std::string pattern;
};
struct Filter {
    std::string name;
    std::vector<Rule> rules;
};
struct Option {
    std::string id, label;
};
struct Choice {
    std::string id, label;
    std::vector<Option> options;  // none: a checkbox, values "true" / "false"
    std::string value;
};

struct Request {
    std::string mode = "open";     // open | save | folder (SaveFiles: a folder to save saveNames into)
    std::string title, acceptLabel;
    bool multiple = false;
    bool directory = false;        // open: folders, not files
    std::vector<Filter> filters;
    int currentFilter = -1;
    std::vector<Choice> choices;
    std::string currentName;       // save: the name offered
    std::string folder;            // where it starts ("recent:///" for Recent)
    std::vector<std::string> saveNames;
    std::string parent;            // the asking app's window, an xdg-foreign (v2) handle

    bool saving() const { return mode == "save"; }
    bool folderPick() const { return mode == "folder" || directory; }
    std::string serialize() const;
    static bool parse(const std::string &text, Request *out);
};

struct Result {
    bool accepted = false;
    std::vector<std::string> paths;
    int filter = -1;
    std::vector<std::pair<std::string, std::string>> choices;  // id, value

    std::string serialize() const;
    static bool parse(const std::string &text, Result *out);
};

// A name against a filter's rules: globs case-insensitively, MIME types by the type, its
// "major/*" or a type it inherits from (text/plain covers source code). No rules: everything.
bool matches(const Filter &f, const std::string &name, const std::string &mime);
bool globMatch(const std::string &pattern, const std::string &name);
// A save filter with one plain extension ("*.png"): ".png"; else "".
std::string plainExtension(const Filter &f);
// GTK mnemonics ("_Open") read as plain labels.
std::string label(const std::string &text);
// file:///a%20b -> /a b, trash:///x -> <trash>/files/x ("" for another scheme); /a b -> file:///a%20b
std::string pathFromUri(const std::string &uri);
std::string uriFromPath(const std::string &path);
// The trash's files folder ($XDG_DATA_HOME/Trash/files), made (with info/, 0700) when missing:
// an account that never trashed anything has none, and opening the trash must still work.
std::string trashFolder();

}  // namespace files::picker
