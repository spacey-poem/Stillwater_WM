// What a frame says to assistive technology: the tree AT-SPI publishes (libs/a11y), made from what
// the frame drew. No D-Bus here.
//
// The kit is immediate mode, so there are no widgets to ask. While someone reads the window
// (Ui::setAccess), a frame also notes its regions (hit()), the text it draws (text(), label()), and
// what components say about themselves (describe(): a switch that is on, a slider's range).
// buildAccess() makes nodes of that: a region is a control named by what its component said, else by
// the text drawn in it, else by its tooltip, the text beside it, or its glyph; text in no control is
// a label. So a component that says nothing is still there, as a button with its text for a name.
//
// Off (nobody reads), all of it is one test of a pointer per call.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stillwater::ui::kit {

enum class Role : uint8_t {
    None,  // told from the region: a button
    Panel, ToolBar, List, Tree, TabList, Menu, Dialog, Status,                             // groups
    Label, Heading, Image,                                                                 // said, not pressed
    Button, Toggle, CheckBox, Radio, Tab, Link, ListItem, TreeItem, MenuItem, CheckItem,   // pressed
    Slider, ScrollBar, Progress, Entry, Password, Terminal,
};

enum AccessState : uint32_t {
    kAccDisabled = 1,
    kAccCheckable = 2,
    kAccChecked = 4,
    kAccSelectable = 8,
    kAccSelected = 16,
    kAccExpandable = 32,
    kAccExpanded = 64,
    kAccFocused = 128,
    kAccPopup = 256,       // a press opens a menu
    kAccMultiLine = 512,
    kAccHidden = 1024,     // set by buildAccess: scrolled out of view, or covered
    kAccPressable = 2048,  // set by buildAccess: a press does something
    kAccScrolled = 4096,   // set by buildAccess, with kAccHidden: only scrolled out of view, not covered
    kAccFocusable = 8192,  // set by Ui: Tab reaches it
};
// `on` as the state(s) `s`, or none.
constexpr uint32_t accIf(bool on, uint32_t s) { return on ? s : 0u; }

// What else can be done with a control beside pressing it.
enum AccessAction : uint8_t { kAccOpen = 1, kAccMenu = 2 };

struct AccessRange {
    float from = 0, to = 0, step = 0, value = 0;
    // Where along the region the ends are: px kept free at either side (sliderValue's).
    float inset = 0;
    bool vertical = false;
    bool any() const { return to != from; }
    bool operator==(const AccessRange &) const = default;
};

// What a component says about one of its regions.
struct Access {
    Role role = Role::None;
    std::string name, description;
    uint32_t states = 0;
    AccessRange range;
    // An Entry's text, its caret and selection (bytes). A Password's is its dots: the secret stays here.
    std::string text;
    size_t caret = 0, selFrom = 0, selTo = 0;
    uint8_t actions = 0;     // AccessAction
    int pos = 0, of = 0;     // "3 of 120", in a list that is only partly drawn
    // Who it is, where the region's id only says which place it has ("file/3"): a file's path. What a
    // reader asked of one then never lands on the other that has come into its place.
    std::string key;
};

struct AccessNode {
    std::string key;  // the same from frame to frame
    int parent = -1;  // an index before this one; -1: the window
    float x = 0, y = 0, w = 0, h = 0;  // the window's logical px
    Access is;
    std::string id;   // the region's ("" for a label or a group)
    float seenX = 0, seenY = 0, seenW = 0, seenH = 0;  // a control's: what it is clipped to (its list), for scrolling it into view
};
bool operator==(const Access &a, const Access &b);
bool operator==(const AccessNode &a, const AccessNode &b);

// What a frame noted, in the order it was drawn.
struct AccessLog {
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        float right() const { return x + w; }
        float bottom() const { return y + h; }
        float cx() const { return x + w / 2; }
        float cy() const { return y + h / 2; }
        bool holds(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };
    struct Region {
        std::string id;
        Rect box, clip;
        uint32_t flags = 0;
        int group = -1, order = 0;
    };
    struct Said {
        std::string id;
        Rect box, clip;
        Access is;
        bool part = false;  // drawn in a region that takes its press (a row's switch): said of that one
        int group = -1, order = 0;
    };
    struct Run {
        std::string text;
        Rect box, clip;
        float size = 0;
        int group = -1, order = 0;
        bool heading = false, glyph = false;
    };
    struct Group {
        std::string key;
        Role role = Role::Panel;
        std::string name;
        int parent = -1, order = 0;
        bool area = false;  // where a part of the window is: what lies there and is in no group is in this one
        Rect box;
        std::vector<std::pair<int, int>> lies = {};  // of one in no other: how much of it lies in which area
    };
    std::vector<Region> regions;
    std::vector<Said> said;
    std::vector<Run> runs;
    std::vector<Group> groups;
    std::unordered_map<std::string, std::string> tips;   // region -> its tooltip
    std::unordered_map<std::string, std::string> whole;  // "Quarterly rep…" -> the text it was cut from
    std::unordered_map<std::string, std::pair<std::string, std::string>> names;  // region -> what it is called, and says
    int group = -1, quiet = 0, order = 0;
    bool heading = false;

    // The group of something drawn at `box` now: the open one, else the area it lies in.
    int groupAt(const Rect &box);

    void clear();
};

// The window's nodes, parents before their children, in drawing order.
std::vector<AccessNode> buildAccess(const AccessLog &log, float width, float height);

}  // namespace stillwater::ui::kit
