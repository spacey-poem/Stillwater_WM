// Where the keyboard goes in a window: made from what a frame said about itself (kit/access.hpp), so a
// control that can be pressed can be reached, with nothing said twice. No drawing, no state of an app.
//
// As in toolkits and on the web: Tab goes from stop to stop, and a toolbar, list, tree or menu is one
// stop, with the arrows inside it. Text fields, sliders and terminals keep their own keys, so each is a
// stop of its own, in a toolbar too. Elsewhere (a page, a dialog) every control is a stop, but a run of
// alike ones ("page/child/0", "page/child/1", ...; rows; radio buttons) is one, with the arrows inside.
#pragma once

#include "ui/kit/access.hpp"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace stillwater::ui::kit {

class FocusMap {
public:
    struct Rules {
        std::vector<std::string> itemsAsDrawn;  // lists whose rows come before the buttons on them: their items stay as drawn
        std::string scope;                // only what is in this group (a dialog, a menu); "": all but those
        std::vector<std::string> order;   // the regions (groups' keys) as Tab and F6 go through them
        std::vector<std::string> asDrawn; // regions whose stops go as they were drawn (columns); the rest by place
        std::vector<std::string> under;   // regions that scroll out from under what floats over them: covered, still a stop
        std::function<bool(const AccessNode &)> skip;
    };
    // The control each stop was left on: Tab comes back to it.
    using Memory = std::unordered_map<std::string, std::string>;

    FocusMap(std::vector<AccessNode> nodes, const Rules &rules);

    // Everything below speaks of nodes by their index; -1: none.
    const AccessNode &operator[](int i) const { return nodes_[size_t(i)]; }
    int size() const { return int(nodes_.size()); }
    bool empty() const { return stops_.empty(); }
    int find(const std::string &key) const;
    int findId(const std::string &id) const;
    // The text field that has the keyboard, by what it says.
    int typing() const;
    // Tab (dir 1) or Shift+Tab (-1), round at the ends. From nowhere: into `home`, the region where the
    // keyboard is when no control has it.
    int tab(int from, int dir, const std::string &home, const Memory &last) const;
    // F6: the next region's first stop.
    int region(int from, int dir, const std::string &home, const Memory &last) const;
    // An arrow, in a stop with several controls: to the nearest that way. `wrap`: round at the ends (a menu).
    int arrow(int from, int dx, int dy, bool wrap) const;
    // The same past the stop's end: to the nearest of any stop in its region.
    int beyond(int from, int dx, int dy) const;
    int end(int from, bool last) const;
    // The next one (round) in the same stop whose name begins with `prefix`, in any case.
    int named(int from, const std::string &prefix) const;
    // Where the keyboard goes when its control has gone: the nearest in the same region, in the same stop while there is one (`stop`: stopOf()).
    int nearest(const std::string &region, float x, float y, const std::string &stop = {}) const;
    // The first stop's control: what is checked or selected in it, else the first (the last).
    int entry(bool last = false) const;

    bool roves(int i) const;  // it is in a stop with several
    const std::string &regionOf(int i) const;
    const std::string &groupOf(int i) const;  // the key of the group right around it
    const std::string &stopOf(int i) const;   // for Memory

    static bool isField(Role r) { return r == Role::Entry || r == Role::Password; }

private:
    struct Stop {
        std::string key, region;
        int rank = 0, order = 0;
        bool series = false;  // read on past a row's end
        std::vector<int> items;
    };
    int nearestThat(int from, int dx, int dy, const std::vector<int> &among) const;
    int into(const Stop &s, const Memory &last) const;
    int stopIndex(int node) const { return node < 0 || size_t(node) >= in_.size() ? -1 : in_[size_t(node)]; }

    std::vector<AccessNode> nodes_;
    std::vector<int> in_;             // node -> stop
    std::vector<std::string> group_;  // node -> its group's key
    std::vector<Stop> stops_;
    std::vector<std::string> order_;
};

}  // namespace stillwater::ui::kit
