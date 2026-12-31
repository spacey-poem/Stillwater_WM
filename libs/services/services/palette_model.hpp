#pragma once
// The command palette's items and search, in the compositor: a port of the
// search half of the shell's CommandPaletteManager (MyShell repo,
// core/commandpalette.cpp) over a mirror of its providers' items, so a
// keystroke never waits on telemetry-service. The providers stay the
// shell's; it pushes each one's whole state as a SHELL_PALETTE line (format
// in palette_model.cpp) and hears back what was chosen.
//
// No Skia and no host calls: shell_ui/launcher/command_palette.cpp draws it, and
// services/palette_controller.hpp holds what PaletteBody.qml held (the typed
// text per level, the context menu, the space rules).

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace stillwater::svc {

// An item, context menu entry or child, as a provider pushed it: the D-Bus
// (sssssb) struct.
struct PaletteEntry {
    std::string id, text, desc, icon, action;
    bool compact = false;
    std::u32string foldText, foldDesc;  // lower-cased code points, for the matcher
    std::vector<bool> starts;           // which of foldText's begin a word ("LibreOffice": two)
};

struct PaletteProvider {
    std::string id, group;  // "provider_3", "Settings"
    std::vector<PaletteEntry> items;
    std::unordered_map<std::string, std::vector<PaletteEntry>> ctx;       // by item id
    std::unordered_map<std::string, std::vector<PaletteEntry>> children;  // by parent item id
    std::string raw;  // the line it came in, carried across a reload

    const std::vector<PaletteEntry> *contextOf(const std::string &id) const;
    const std::vector<PaletteEntry> *childrenOf(const std::string &id) const;
};

// One result row. The pointers stay valid until the next search or push.
struct PaletteRow {
    const PaletteEntry *e = nullptr;
    const PaletteProvider *p = nullptr;  // null for a Categories row
    const std::string *group = nullptr;  // its section title
    int score = 0;
    bool descOnly = false;  // matched on its description only
    int groupBest = 0;      // its provider's best score (the grouping sort's first key)

    const std::string &providerId() const;
    bool hasContext() const { return p && p->contextOf(e->id); }
    bool hasChildren() const { return p && p->childrenOf(e->id); }
};

struct PaletteRecent {
    std::string providerId, itemId;
    int64_t ms = 0;  // wall clock
};

// What a module does in the search (the manager's scopedOnly, searchesTree,
// keepsRecents), and the word `>` offers it under.
struct PaletteGroup {
    std::string title, abbr;
    bool scopedOnly = false, searchesTree = false, keepsRecents = true;
};

struct PaletteChip {
    std::string title;
    int count = 0;
    bool operator==(const PaletteChip &) const = default;
};

// A percent-encoded field (encodeURIComponent's), decoded.
std::string pctDecodeField(std::string_view s);

// The manager's matcher, verbatim: every query character in order, +10
// each, +5 when the one before matched too, +15 at the start or after a
// non-alphanumeric. 0 = no match; an empty query scores 1.
int fuzzyScore(std::u32string_view q, std::u32string_view t);
// The code point indices of `t` the matcher above took (empty: no match).
std::vector<int> fuzzyPositions(std::u32string_view q, std::u32string_view t);

// A query that is a key combination ("ctrl+shift+t", "ctrl shift t", "f5", "ctrl+" while typing),
// against the one a row's description carries ("button · Ctrl+Shift+T"). 0 = no match; the exact
// combination scores above any other. Not the manager's: the search tries it before the texts.
struct PaletteKeys {
    std::vector<std::string> held;  // the modifiers, and the key once it is followed by something
    std::string last;               // still being typed: a prefix
    bool complete = false;          // has a key, not only modifiers
    explicit operator bool() const { return !held.empty() || !last.empty(); }
};
PaletteKeys paletteKeysOf(std::string_view query);
int paletteKeysScore(const PaletteKeys &q, std::string_view desc);

class PaletteModel {
public:
    PaletteModel();

    // ---- the shell's pushes ----
    // One SHELL_PALETTE line without the command word: meta, provider,
    // drop, reset or recent. False if it isn't one of those.
    bool feed(std::string_view line);
    size_t providerCount() const { return providers_.size(); }
    size_t itemCount() const;
    bool hasData() const { return !providers_.empty(); }
    // Every line it holds, to feed back after a reload.
    std::vector<std::string> stash() const;

    // ---- the search (the manager's Q_INVOKABLEs) ----
    void search(std::string_view query);
    const std::vector<PaletteRow> &rows() const { return filtered_; }
    const PaletteRow *row(int i) const { return i >= 0 && i < int(filtered_.size()) ? &filtered_[size_t(i)] : nullptr; }
    std::vector<PaletteChip> availableGroups() const;
    void setGroupFilter(const std::string &title);
    // With no prefix typed only the everyday things are listed: apps, open windows, browser tabs and the front app's
    // menus. The rest is a row that says where there is more, and comes by itself when nothing everyday has the words.
    bool isEveryday(int row) const;
    void setWide(bool on);  // that row, chosen: all of it, until the box is empty
    // The window in front, as its row's id: no use switching to it, so not in the empty box.
    void setFront(const std::string &item) { front_ = item; }
    bool prefixScoped() const { return prefixScoped_; }

    std::vector<std::string> treePath() const;
    int treeDepth() const { return int(tree_.size()); }
    bool descend(int row);
    void ascend();
    void resetTree();
    const std::string &scope() const { return scope_; }
    std::string scopeFor(std::string_view word) const;
    // The open level takes a sentence, not a filter: its one entry is a query row.
    bool levelAsks() const;
    void setScope(const std::string &group);

    const PaletteGroup *group(const std::string &title) const;
    // A third-party plugin's group (docs/plugins.md, palette.wit): its title and the word that scopes
    // the palette to it ("" none). Kept across the shell's meta line; removeGroup takes it away.
    // `own`: found by its word only, and never in Recent.
    void addGroup(const std::string &title, const std::string &abbr, bool own = false);
    void addWord(const std::string &word, const std::string &group);  // another word for it
    void removeGroup(const std::string &title);
    // The system's group titles and typed words (every one a plugin didn't add): plugins keep off.
    std::vector<std::string> systemTitles() const;
    std::vector<std::string> systemWords() const;
    bool keepsRecents(const std::string &providerId) const;
    // What Recent records for an activation: the item, or for a tree leaf
    // the tree's root (the manager's activateItem).
    std::string recentIdFor(const std::string &providerId, const std::string &itemId) const;

    // Bumped by every search and push.
    uint64_t revision() const { return revision_; }
    // Changes when the rows are different items (not just new texts).
    uint64_t identity() const { return identity_; }

    // For tests: the wall clock Recent's two days count from.
    std::function<int64_t()> clock;

private:
    struct Level {
        std::string providerId;
        PaletteEntry entry;
    };

    void update(std::string_view query);
    void everyday(const std::u32string &query, const std::string &category);
    void emptyBox();
    void applyGroupFilter();
    void finish();
    void validateTree();
    const PaletteProvider *provider(const std::string &id) const;
    PaletteGroup &groupRef(const std::string &title);

    std::vector<std::unique_ptr<PaletteProvider>> providers_;  // least recently pushed first, as m_allItems
    std::vector<PaletteGroup> groups_;                         // ordered: `>` lists them in this order
    std::map<std::string, std::string> categories_;            // typed word -> group
    std::map<std::string, std::string> pluginGroups_;          // a plugin's group title -> its word
    std::vector<PaletteRecent> recent_;
    std::string metaRaw_, recentRaw_;

    std::vector<Level> tree_;
    std::string scope_, lastQuery_, groupFilter_, front_;
    bool wide_ = false;
    bool prefixScoped_ = false;
    std::vector<PaletteRow> scored_, filtered_;
    std::set<std::string> ownGroups_;           // addGroup's `own`
    std::map<std::string, std::string> words_;  // addWord's
    std::deque<PaletteEntry> synth_;  // rows made by the search (query rows, categories, deep tree rows)
    uint64_t revision_ = 0, identity_ = 0;
};

}  // namespace stillwater::svc
