// The palette's mirror of the shell's providers, and the manager's search.
//
// SHELL_PALETTE lines (the shell's CommandPaletteManager::mirror*; every
// field percent-encoded as encodeURIComponent does, so no raw space, ',',
// ';', '/' or '=' is ever inside one; an empty list is "-"):
//
//   meta <word=group;...> <group,flags,abbr;...>
//        the typed category words, and per module its flags (s scopedOnly,
//        t searchesTree, r leaves Recent alone) and the word `>` fills in
//   provider <pid> <group> <items> <ctx> <children>
//        one provider's whole state; items are id,text,desc,icon,action,compact
//        records; ctx and children are parentId=entry/entry/...;... with
//        entries in the same fields
//   drop <pid>      the provider is gone
//   reset           every provider is gone (the shell restarted; a full
//                   sync follows)
//   recent <pid,itemId,ms;...>
//
// The search is CommandPaletteManager::updateFilteredItems line for line,
// so a query ranks the same in both; the one addition is key combinations
// (paletteKeysOf), which find the focused app's shortcuts.

#include "services/palette_model.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <unordered_set>
#include <utility>

namespace stillwater::svc {
namespace {

const std::string kRecent = "Recent";
const std::string kCategories = "Categories";
const std::string kUnifiedFiles = "Unified Files";

std::string pctDecode(std::string_view s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1]))
            && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            auto hex = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
            o += char(hex(s[i + 1]) * 16 + hex(s[i + 2]));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> v;
    if (s.empty() || s == "-") return v;
    size_t i = 0;
    while (true) {
        const size_t j = s.find(sep, i);
        v.push_back(s.substr(i, j == std::string_view::npos ? std::string_view::npos : j - i));
        if (j == std::string_view::npos) break;
        i = j + 1;
    }
    return v;
}

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string lowered(std::string_view s) { return utf8::encode(utf8::fold(s)); }

bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// A word begins after what is no letter or digit, and at a capital inside one: "LibreOffice", "GParted".
std::vector<bool> wordStarts(std::string_view text) {
    const std::u32string t = utf8::decode(text);
    const auto capital = [&](size_t i) { return utf8::lower(t[i]) != t[i]; };
    std::vector<bool> out(t.size());
    for (size_t i = 0; i < t.size(); ++i)
        out[i] = utf8::isLetterOrNumber(t[i])
                 && (!i || !utf8::isLetterOrNumber(t[i - 1]) || (capital(i) && (!capital(i - 1) || (i + 1 < t.size() && utf8::isLetterOrNumber(t[i + 1]) && !capital(i + 1)))));
    return out;
}

// Whether every word of the query begins one of the text's: "pri win" is in "New private window", "lock" isn't in "Clocks".
bool hasWords(std::u32string_view q, std::u32string_view t, const std::vector<bool> *starts = nullptr) {
    bool any = false;
    while (!q.empty()) {
        const size_t end = std::min(q.find(U' '), q.size());
        const std::u32string_view w = q.substr(0, end);
        q.remove_prefix(std::min(end + 1, q.size()));
        if (w.empty()) continue;
        bool found = false;
        for (size_t at = t.find(w); !found && at != std::u32string_view::npos; at = t.find(w, at + 1))
            found = starts ? at < starts->size() && (*starts)[at] : !at || !utf8::isLetterOrNumber(t[at - 1]);
        if (!found) return false;
        any = true;
    }
    return any;
}

PaletteEntry parseEntry(std::string_view rec) {
    PaletteEntry e;
    const auto f = split(rec, ',');
    if (f.size() > 0) e.id = pctDecode(f[0]);
    if (f.size() > 1) e.text = pctDecode(f[1]);
    if (f.size() > 2) e.desc = pctDecode(f[2]);
    if (f.size() > 3) e.icon = pctDecode(f[3]);
    if (f.size() > 4) e.action = pctDecode(f[4]);
    if (f.size() > 5) e.compact = f[5] == "1";
    e.foldText = utf8::fold(e.text);
    e.foldDesc = utf8::fold(e.desc);
    e.starts = wordStarts(e.text);
    return e;
}

void parseNested(std::string_view s, std::unordered_map<std::string, std::vector<PaletteEntry>> &out) {
    for (std::string_view rec : split(s, ';')) {
        const size_t eq = rec.find('=');
        if (eq == std::string_view::npos) continue;
        std::vector<PaletteEntry> entries;
        for (std::string_view e : split(rec.substr(eq + 1), '/')) entries.push_back(parseEntry(e));
        if (!entries.empty()) out[pctDecode(rec.substr(0, eq))] = std::move(entries);
    }
}

uint64_t mix(uint64_t h, std::string_view s) {
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return (h ^ 0xff) * 1099511628211ull;
}

int64_t wallMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace

namespace {
const std::string kOpenWindows = "Open windows", kMore = "More";
constexpr size_t kEmptyWindows = 5, kMenuRows = 8;

bool everydayGroup(const std::string &group) { return group == "AppLauncher" || group == "Running Apps" || group == "Chrome Tabs" || group == "This App"; }
}  // namespace

std::string pctDecodeField(std::string_view s) { return pctDecode(s); }

// ---- the matcher -----------------------------------------------------------

int fuzzyScore(std::u32string_view q, std::u32string_view t) {
    if (q.empty()) return 1;
    int score = 0;
    size_t qi = 0, ti = 0;
    bool prevMatched = false;
    while (qi < q.size() && ti < t.size()) {
        if (q[qi] == t[ti]) {
            score += 10;
            if (prevMatched) score += 5;                                  // consecutive
            if (ti == 0 || !utf8::isLetterOrNumber(t[ti - 1])) score += 15;  // start of the string or a word
            ++qi;
            prevMatched = true;
        } else {
            prevMatched = false;
        }
        ++ti;
    }
    return qi == q.size() ? score : 0;
}

std::vector<int> fuzzyPositions(std::u32string_view q, std::u32string_view t) {
    std::vector<int> at;
    if (q.empty()) return at;
    size_t qi = 0;
    for (size_t ti = 0; qi < q.size() && ti < t.size(); ++ti)
        if (q[qi] == t[ti]) at.push_back(int(ti)), ++qi;
    if (qi < q.size()) at.clear();
    return at;
}

// ---- key combinations ----

namespace {

bool isModifier(const std::string &k) { return k == "ctrl" || k == "shift" || k == "alt" || k == "super"; }

bool isFunctionKey(const std::string &k) {
    return k.size() >= 2 && k.size() <= 3 && k[0] == 'f' && k[1] >= '1' && k[1] <= '9' && (k.size() == 2 || (k[2] >= '0' && k[2] <= '9'));
}

// One spelling for each key: menus say Control or Ctrl, "," or comma.
std::string keyName(std::string k) {
    static const std::map<std::string, std::string> same{
        {"control", "ctrl"}, {"meta", "super"}, {"win", "super"}, {"option", "alt"}, {"+", "plus"}, {"-", "minus"}, {"=", "equal"},
        {",", "comma"}, {".", "period"}, {"/", "slash"}, {"\\", "backslash"}, {"`", "grave"}, {"[", "bracketleft"}, {"]", "bracketright"},
        {"del", "delete"}, {"esc", "escape"}, {"enter", "return"}, {"pgup", "page_up"}, {"pgdn", "page_down"}, {"ins", "insert"}};
    const auto it = same.find(k);
    return it == same.end() ? k : it->second;
}

// "Ctrl+Shift++" -> ctrl, shift, plus. `spaces`: they part keys too (a typed query).
std::vector<std::string> splitKeys(std::string_view s, bool spaces) {
    std::vector<std::string> out;
    std::string cur;
    const auto flush = [&] {
        if (!cur.empty()) out.push_back(keyName(std::exchange(cur, {})));
    };
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        // A "+" with nothing before it is the key, not the join.
        if (c == '+' && cur.empty() && i > 0 && s[i - 1] == '+') out.push_back("plus");
        else if (c == '+' || (spaces && c == ' ')) flush();
        else cur += c;
    }
    flush();
    return out;
}

}  // namespace

PaletteKeys paletteKeysOf(std::string_view query) {
    PaletteKeys q;
    const std::string s = lowered(trim(query));
    std::vector<std::string> keys = splitKeys(s, true);
    if (keys.empty() || keys.size() > 5) return q;
    int plain = 0;
    bool modifier = false;
    for (const std::string &k : keys) isModifier(k) ? void(modifier = true) : void(++plain);
    // "ctrl" and "f5" are; "t", "alt text here" and "shift the row" aren't. A half-typed modifier
    // ("ctrl+shi") is the one plain word.
    if (plain > 1 || (!modifier && !isFunctionKey(keys[0]))) return q;
    if (!isModifier(keys.back()) && s.back() != '+') {
        q.last = keys.back();
        keys.pop_back();
    } else if (s.size() >= 2 && s.back() == '+' && s[s.size() - 2] == '+') {
        q.last = "plus";
        keys.pop_back();
    }
    for (const std::string &k : keys)
        if (!isModifier(k)) return {};  // a key before a modifier: words
    q.held = std::move(keys);
    q.complete = !q.last.empty();
    return q;
}

int paletteKeysScore(const PaletteKeys &q, std::string_view desc) {
    if (!q) return 0;
    int best = 0;
    constexpr std::string_view kSep = " · ";
    while (!desc.empty()) {
        const size_t at = desc.find(kSep);
        std::vector<std::string> keys = splitKeys(lowered(desc.substr(0, at)), false);
        desc = at == std::string_view::npos ? std::string_view{} : desc.substr(at + kSep.size());
        // A combination: a modifier, or a function key alone. "Tab" or "Window" is text.
        if (keys.empty() || !(isModifier(keys[0]) ? keys.size() > 1 : keys.size() == 1 && isFunctionKey(keys[0]))) continue;
        const auto take = [&](auto &&match) {
            const auto it = std::find_if(keys.begin(), keys.end(), match);
            if (it == keys.end()) return false;
            keys.erase(it);
            return true;
        };
        bool all = true;
        for (const std::string &h : q.held) all = all && take([&](const std::string &k) { return k == h; });
        if (!all) continue;
        bool exact = true;
        if (!q.last.empty() && !take([&](const std::string &k) { return k == q.last; })) {
            exact = false;
            if (!take([&](const std::string &k) { return startsWith(k, q.last); })) continue;
        }
        best = std::max(best, exact && keys.empty() ? 1000 : 500 - 20 * int(keys.size()) - (exact ? 0 : 10));
    }
    return best;
}

// ---- rows and providers ----------------------------------------------------

const std::vector<PaletteEntry> *PaletteProvider::contextOf(const std::string &id) const {
    auto it = ctx.find(id);
    return it == ctx.end() ? nullptr : &it->second;
}

const std::vector<PaletteEntry> *PaletteProvider::childrenOf(const std::string &id) const {
    auto it = children.find(id);
    return it == children.end() ? nullptr : &it->second;
}

const std::string &PaletteRow::providerId() const { return p ? p->id : kCategories; }

PaletteModel::PaletteModel() {
    // The manager's own tables, until the shell's meta line says otherwise.
    for (auto [word, group] : std::initializer_list<std::pair<const char *, const char *>>{
             {"apps", "AppLauncher"}, {"appn", "AppLauncher"}, {"download", "Downloads"}, {"dwnl", "Downloads"},
             {"running", "Running Apps"}, {"rung", "Running Apps"}, {"chrome", "Chrome Tabs"}, {"chrm", "Chrome Tabs"},
             {"setting", "Settings"}, {"settings", "Settings"}, {"stng", "Settings"}, {"timer", "Settings Timer"},
             {"timr", "Settings Timer"},
             {"calc", "Calculator"},
             {"this", "This App"}, {"file", "Unified Files"}})
        categories_[word] = group;
    for (auto [title, abbr] : std::initializer_list<std::pair<const char *, const char *>>{
             {"AppLauncher", "apps"}, {"Downloads", "dwnl"}, {"Running Apps", "rung"}, {"Chrome Tabs", "chrm"},
             {"Settings", "stng"}, {"Settings Timer", "timr"},
             {"Calculator", "calc"}, {"This App", "this"}})
        groups_.push_back({title, abbr});
    groupRef("Settings Timer").scopedOnly = true;
    PaletteGroup &app = groupRef("This App");
    app.scopedOnly = app.searchesTree = true;
    app.keepsRecents = false;
}

void PaletteModel::addGroup(const std::string &title, const std::string &abbr, bool own) {
    if (title.empty()) return;
    auto it = pluginGroups_.find(title);
    if (it != pluginGroups_.end() && it->second == abbr && group(title)) return;
    if (it != pluginGroups_.end() && !it->second.empty()) categories_.erase(it->second);
    pluginGroups_[title] = abbr;
    PaletteGroup &g = groupRef(title);
    g.abbr = abbr;
    if (own) {
        ownGroups_.insert(title);
        g.scopedOnly = true, g.keepsRecents = false;
    }
    if (!abbr.empty()) categories_[lowered(abbr)] = title;
}

void PaletteModel::addWord(const std::string &word, const std::string &group) { words_[lowered(word)] = categories_[lowered(word)] = group; }

void PaletteModel::removeGroup(const std::string &title) {
    auto it = pluginGroups_.find(title);
    if (it == pluginGroups_.end()) return;
    if (!it->second.empty()) categories_.erase(lowered(it->second));
    std::erase_if(groups_, [&](const PaletteGroup &g) { return g.title == title; });
    pluginGroups_.erase(it);
}

std::vector<std::string> PaletteModel::systemTitles() const {
    std::vector<std::string> out{kRecent, kCategories, kUnifiedFiles};
    for (const PaletteGroup &g : groups_)
        if (!pluginGroups_.count(g.title)) out.push_back(g.title);
    for (const auto &p : providers_)
        if (!pluginGroups_.count(p->group)) out.push_back(p->group);
    return out;
}

std::vector<std::string> PaletteModel::systemWords() const {
    std::vector<std::string> out;
    for (const auto &[word, group] : categories_)
        if (!pluginGroups_.count(group)) out.push_back(word);
    for (const PaletteGroup &g : groups_)
        if (!pluginGroups_.count(g.title) && !g.abbr.empty()) out.push_back(g.abbr);
    return out;
}

PaletteGroup &PaletteModel::groupRef(const std::string &title) {
    for (PaletteGroup &g : groups_)
        if (g.title == title) return g;
    groups_.push_back({title, {}});
    return groups_.back();
}

const PaletteGroup *PaletteModel::group(const std::string &title) const {
    for (const PaletteGroup &g : groups_)
        if (g.title == title) return &g;
    return nullptr;
}

const PaletteProvider *PaletteModel::provider(const std::string &id) const {
    for (const auto &p : providers_)
        if (p->id == id) return p.get();
    return nullptr;
}

size_t PaletteModel::itemCount() const {
    size_t n = 0;
    for (const auto &p : providers_) n += p->items.size();
    return n;
}

bool PaletteModel::keepsRecents(const std::string &providerId) const {
    const PaletteProvider *p = provider(providerId);
    const PaletteGroup *g = p ? group(p->group) : nullptr;
    return !g || g->keepsRecents;
}

std::string PaletteModel::recentIdFor(const std::string &providerId, const std::string &itemId) const {
    const PaletteProvider *p = provider(providerId);
    const bool topLevel = p && std::any_of(p->items.begin(), p->items.end(), [&](const PaletteEntry &e) { return e.id == itemId; });
    if (!topLevel && !tree_.empty() && tree_.front().providerId == providerId) return tree_.front().entry.id;
    return itemId;
}

// ---- the shell's pushes ----------------------------------------------------

bool PaletteModel::feed(std::string_view line) {
    const size_t sp = line.find(' ');
    const std::string_view verb = line.substr(0, sp);
    const std::string_view rest = sp == std::string_view::npos ? std::string_view{} : line.substr(sp + 1);
    const auto words = split(rest, ' ');

    if (verb == "meta") {
        metaRaw_ = std::string(line);
        categories_.clear();
        groups_.clear();
        if (words.size() > 0)
            for (std::string_view rec : split(words[0], ';')) {
                const size_t eq = rec.find('=');
                if (eq != std::string_view::npos) categories_[lowered(pctDecode(rec.substr(0, eq)))] = pctDecode(rec.substr(eq + 1));
            }
        if (words.size() > 1)
            for (std::string_view rec : split(words[1], ';')) {
                const auto f = split(rec, ',');
                if (f.empty()) continue;
                PaletteGroup &g = groupRef(pctDecode(f[0]));
                const std::string flags = f.size() > 1 ? pctDecode(f[1]) : "";
                g.scopedOnly = flags.find('s') != std::string::npos;
                g.searchesTree = flags.find('t') != std::string::npos;
                g.keepsRecents = flags.find('r') == std::string::npos;
                g.abbr = f.size() > 2 ? pctDecode(f[2]) : "";
            }
        // The plugins' groups outlive the shell's tables.
        for (const auto &[title, abbr] : pluginGroups_) {
            groupRef(title).abbr = abbr;
            if (!abbr.empty()) categories_[lowered(abbr)] = title;
        }
        for (const std::string &title : ownGroups_) {
            PaletteGroup &g = groupRef(title);
            g.scopedOnly = true, g.keepsRecents = false;
        }
        for (const auto &[word, group] : words_) categories_[word] = group;
    } else if (verb == "provider") {
        if (words.size() < 2) return true;
        auto p = std::make_unique<PaletteProvider>();
        p->id = pctDecode(words[0]);
        p->group = pctDecode(words[1]);
        p->raw = std::string(line);
        if (words.size() > 2)
            for (std::string_view rec : split(words[2], ';')) p->items.push_back(parseEntry(rec));
        if (words.size() > 3) parseNested(words[3], p->ctx);
        if (words.size() > 4) parseNested(words[4], p->children);
        // Pushed last = last in the item order, as PushItems appends.
        std::erase_if(providers_, [&](const auto &q) { return q->id == p->id; });
        providers_.push_back(std::move(p));
        groupRef(providers_.back()->group);
    } else if (verb == "drop") {
        if (words.empty()) return true;
        const std::string id = pctDecode(words[0]);
        std::erase_if(providers_, [&](const auto &q) { return q->id == id; });
    } else if (verb == "reset") {
        providers_.clear();
    } else if (verb == "recent") {
        recentRaw_ = std::string(line);
        recent_.clear();
        if (!words.empty())
            for (std::string_view rec : split(words[0], ';')) {
                const auto f = split(rec, ',');
                if (f.size() < 3) continue;
                recent_.push_back({pctDecode(f[0]), pctDecode(f[1]), std::atoll(std::string(f[2]).c_str())});
            }
    } else {
        return false;
    }
    // A push re-runs what's typed, keeping the tree where it still stands.
    validateTree();
    update(lastQuery_);
    return true;
}

std::vector<std::string> PaletteModel::stash() const {
    std::vector<std::string> lines;
    if (!metaRaw_.empty()) lines.push_back(metaRaw_);
    for (const auto &p : providers_)
        if (!pluginGroups_.count(p->group)) lines.push_back(p->raw);  // a plugin's group is fetched again on the next opening
    if (!recentRaw_.empty()) lines.push_back(recentRaw_);
    return lines;
}

// Each committed level must still be there: the root among its provider's
// items, every level below among the children of the one above. The first
// that's gone goes with everything under it; a gone root takes the whole
// tree, scope included (the manager's validateTree and PushChildItems).
void PaletteModel::validateTree() {
    if (tree_.empty()) return;
    const PaletteProvider *p = provider(tree_.front().providerId);
    const PaletteEntry *root = nullptr;
    if (p)
        for (const PaletteEntry &e : p->items)
            if (e.id == tree_.front().entry.id) root = &e;
    if (!root) {
        resetTree();
        return;
    }
    tree_.front().entry = *root;
    for (size_t i = 1; i < tree_.size(); ++i) {
        const PaletteEntry *found = nullptr;
        if (const auto *kids = p->childrenOf(tree_[i - 1].entry.id))
            for (const PaletteEntry &e : *kids)
                if (e.id == tree_[i].entry.id) found = &e;
        if (!found) {
            tree_.resize(i);
            break;
        }
        tree_[i].entry = *found;
    }
}

// ---- tree and scope --------------------------------------------------------

std::vector<std::string> PaletteModel::treePath() const {
    std::vector<std::string> path;
    if (tree_.empty()) {
        if (!scope_.empty()) path.push_back(scope_);
        return path;
    }
    const PaletteProvider *p = provider(tree_.front().providerId);
    path.push_back(p ? p->group : std::string());
    for (const Level &l : tree_) path.push_back(l.entry.text);
    return path;
}

bool PaletteModel::descend(int index) {
    const PaletteRow *r = row(index);
    if (!r || !r->hasChildren()) return false;
    tree_.push_back({r->p->id, *r->e});
    wide_ = false;
    lastQuery_.clear();
    update(lastQuery_);
    return true;
}

void PaletteModel::ascend() {
    if (tree_.empty()) return;
    tree_.pop_back();
    update(lastQuery_);
}

void PaletteModel::resetTree() {
    tree_.clear();
    scope_.clear();
}

std::string PaletteModel::scopeFor(std::string_view word) const {
    const std::string lower = lowered(trim(word));
    if (lower == "file") return {};
    auto it = categories_.find(lower);
    return it == categories_.end() ? std::string() : it->second;
}

bool PaletteModel::levelAsks() const {
    if (tree_.empty()) return false;
    const PaletteProvider *p = provider(tree_.back().providerId);
    const auto *kids = p ? p->childrenOf(tree_.back().entry.id) : nullptr;
    return kids && kids->size() == 1 && startsWith(kids->front().action, "query:");
}

void PaletteModel::setScope(const std::string &group) {
    if (scope_ == group && tree_.empty()) return;
    tree_.clear();
    wide_ = false;
    scope_ = group;
    lastQuery_.clear();
}

// ---- the search ------------------------------------------------------------

void PaletteModel::search(std::string_view query) {
    lastQuery_ = std::string(query);
    if (trim(query).empty()) wide_ = false;
    update(lastQuery_);
}

bool PaletteModel::isEveryday(int i) const {
    const PaletteRow *r = row(i);
    return r && everydayGroup(*r->group);
}

void PaletteModel::setWide(bool on) {
    if (wide_ == on) return;
    wide_ = on;
    update(lastQuery_);
}

void PaletteModel::setGroupFilter(const std::string &title) {
    if (groupFilter_ == title) return;
    groupFilter_ = title;
    applyGroupFilter();
    finish();
}

std::vector<PaletteChip> PaletteModel::availableGroups() const {
    std::vector<PaletteChip> out;
    if (tree_.empty() && scope_.empty() && trim(lastQuery_).empty()) return out;  // nothing to narrow down
    for (const PaletteRow &r : scored_) {
        if (!r.p && *r.group != kCategories) continue;  // a way elsewhere
        auto it = std::find_if(out.begin(), out.end(), [&](const PaletteChip &c) { return c.title == *r.group; });
        if (it == out.end()) out.push_back({*r.group, 1});
        else ++it->count;
    }
    return out;
}

void PaletteModel::applyGroupFilter() {
    filtered_.clear();
    for (const PaletteRow &r : scored_)
        if (groupFilter_.empty() || *r.group == groupFilter_) filtered_.push_back(r);
}

void PaletteModel::finish() {
    uint64_t h = 1469598103934665603ull;
    for (const PaletteRow &r : filtered_) h = mix(mix(mix(h, r.providerId()), r.e->id), r.e->action);
    identity_ = h;
    ++revision_;
}

void PaletteModel::update(std::string_view query) {
    scored_.clear();
    synth_.clear();
    groupFilter_.clear();
    prefixScoped_ = false;
    std::string active = trim(query);
    const auto byScore = [](const PaletteRow &a, const PaletteRow &b) { return a.score > b.score; };

    // Inside a tree: the query filters the shown level's children, with no
    // prefix parsing (the prefix was committed with the first level).
    if (!tree_.empty()) {
        const Level &top = tree_.back();
        const PaletteProvider *p = provider(top.providerId);
        if (const auto *kids = p ? p->childrenOf(top.entry.id) : nullptr) {
            const std::u32string q = utf8::fold(active);
            int order = int(kids->size());
            for (const PaletteEntry &c : *kids) {
                // A query row in a level: the text is for it, whatever it is.
                if (startsWith(c.action, "query:")) {
                    PaletteEntry &e = synth_.emplace_back(c);
                    if (!active.empty()) e.text = active, e.action += ":" + active;
                    scored_.push_back({&e, p, &top.entry.text, 1});
                    continue;
                }
                // Empty query keeps the provider's order (its first child is
                // the one it wants preselected).
                int score = active.empty() ? 1000 + order : fuzzyScore(q, c.foldText);
                bool descOnly = false;
                if (score == 0 && !c.desc.empty()) descOnly = (score = fuzzyScore(q, c.foldDesc) / 2) > 0;
                --order;
                if (score > 0) scored_.push_back({&c, p, &top.entry.text, score, descOnly});
            }
        }
        std::stable_sort(scored_.begin(), scored_.end(), byScore);
        applyGroupFilter();
        finish();
        return;
    }

    // Locked to a module: everything typed searches it, with no prefix or
    // category parsing (the query row and multi-word text included).
    if (!scope_.empty()) {
        groupFilter_ = scope_;
        prefixScoped_ = true;
    }
    std::string category;  // what the one word typed is the word of, when it is an app's name as well
    const size_t spaceIdx = active.find(' ');
    if (!scope_.empty()) {
        // (Scoped above.)
    } else if (spaceIdx != std::string::npos && spaceIdx > 0) {
        const std::string firstWord = lowered(active.substr(0, spaceIdx));
        if (auto it = categories_.find(firstWord); it != categories_.end()) {
            groupFilter_ = it->second;
            prefixScoped_ = true;
            active = trim(active.substr(spaceIdx + 1));
        } else if (startsWith(lowered(active), "file search ")) {
            groupFilter_ = kUnifiedFiles;
            active = trim(active.substr(12));
        }
    } else {
        const std::string lowerQuery = lowered(active);
        const auto it = categories_.find(lowerQuery);
        const auto anApp = [&] {
            const std::u32string w = utf8::fold(active);
            for (const auto &p : providers_)
                if (p->group == "AppLauncher")
                    for (const PaletteEntry &e : p->items)
                        if (hasWords(w, e.foldText, &e.starts)) return true;
            return false;
        };
        if (it != categories_.end() && it->second == kUnifiedFiles && std::none_of(providers_.begin(), providers_.end(), [&](const auto &p) { return p->group == kUnifiedFiles; })) {
            // (Nobody lists files: a word like any other.)
        } else if (it != categories_.end() && it->second != "AppLauncher" && anApp()) {
            category = it->second;  // "chrome", "settings": the app is what is meant, the list one row further
        } else if (it != categories_.end()) {
            groupFilter_ = it->second;
            active.clear();
        } else if (lowerQuery == "file search") {
            groupFilter_ = kUnifiedFiles;
            active.clear();
        }
    }
    const std::u32string q = utf8::fold(active);

    if (scope_.empty() && startsWith(active, ">")) {
        // Category mode: the modules, filled in as a scope when chosen.
        groupFilter_ = kCategories;
        const std::u32string catQuery = utf8::fold(trim(active.substr(1)));
        for (const PaletteGroup &g : groups_) {
            if (g.abbr.empty()) continue;
            PaletteEntry &e = synth_.emplace_back();
            e.id = "cat_" + g.title;
            e.text = g.title;
            e.desc = "Category";
            e.icon = "symbol:folder";
            e.action = "category_fill:" + g.abbr;
            e.foldText = utf8::fold(e.text);
            const int score = catQuery.empty() ? 1000 : fuzzyScore(catQuery, e.foldText);
            if (score > 0) scored_.push_back({&e, nullptr, &kCategories, score});
        }
        std::stable_sort(scored_.begin(), scored_.end(), byScore);
    } else if (active.empty() && groupFilter_.empty()) {
        emptyBox();
    } else {
        // Rows that matched on their description only, and whether a query
        // row is showing: it goes above those (see below).
        std::vector<size_t> descriptionOnly;
        bool queryRowShown = false;
        const PaletteKeys keys = paletteKeysOf(active);
        for (const auto &holder : providers_) {
            const PaletteProvider *p = holder.get();
            const PaletteGroup *g = group(p->group);
            if (g && g->scopedOnly && p->group != groupFilter_) {
                // The focused app's own shortcuts are found without its prefix.
                if (!groupFilter_.empty() || !g->searchesTree || !keys.complete) continue;
                for (const PaletteEntry &item : p->items)
                    if (const int score = item.action.empty() ? 0 : paletteKeysScore(keys, item.desc)) scored_.push_back({&item, p, &p->group, score});
                continue;
            }
            for (const PaletteEntry &item : p->items) {
                // A query row ("query:<verb>"): in a list scoped by a typed
                // prefix, with text after it, it always shows, below the rows
                // whose name matched and above those that only matched on their
                // description, reading "<text> for “<query>”" and carrying the
                // query in its action ("query:<verb>:<query>"). Anywhere else
                // it's an ordinary item.
                if (prefixScoped_ && !active.empty() && p->group == groupFilter_ && startsWith(item.action, "query:")) {
                    PaletteEntry &e = synth_.emplace_back(item);
                    e.text = item.text + " for “" + active + "”";
                    e.action = item.action + ":" + active;
                    scored_.push_back({&e, p, &p->group, 2});
                    queryRowShown = true;
                    continue;
                }
                if (!groupFilter_.empty() && active.empty() && p->group == groupFilter_) {
                    scored_.push_back({&item, p, &p->group, 1000});
                    continue;
                }
                int score = g && g->searchesTree ? paletteKeysScore(keys, item.desc) : 0;
                if (score == 0) score = fuzzyScore(q, item.foldText);
                bool descOnly = false;
                if (score == 0 && !item.desc.empty()) {
                    score = fuzzyScore(q, item.foldDesc) / 2;
                    if (score > 0) descriptionOnly.push_back(scored_.size()), descOnly = true;
                }
                if (score > 0) scored_.push_back({&item, p, &p->group, score, descOnly});
            }
        }
        if (queryRowShown)
            for (size_t i : descriptionOnly) scored_[i].score = 1;

        // A module whose tree a query searches whole ("this paste" finds
        // Edit › Paste): the rows found deeper carry their path.
        // A key combination is looked for in every such tree, whatever the prefix.
        const PaletteGroup *fg = group(groupFilter_);
        const bool inTree = !active.empty() && fg && fg->searchesTree;
        if (inTree || (groupFilter_.empty() && keys.complete)) {
            const auto walk = [&](auto &&self, const PaletteProvider *p, const std::string &parentId, const std::string &path, int depth) -> void {
                const auto *kids = p->childrenOf(parentId);
                if (!kids || depth > 32) return;
                for (const PaletteEntry &child : *kids) {
                    const std::string childPath = path + " › " + child.text;
                    int score = paletteKeysScore(keys, child.desc);
                    if (score == 0 && inTree) score = fuzzyScore(q, child.foldText);
                    // Placeholders (no action, no children) stay out.
                    const bool usable = !child.action.empty() || p->childrenOf(child.id);
                    if (score > 0 && usable) {
                        PaletteEntry &e = synth_.emplace_back(child);
                        e.desc = child.desc.empty() ? path : path + " · " + child.desc;
                        e.foldDesc = utf8::fold(e.desc);
                        // Below a top row that matched as well.
                        scored_.push_back({&e, p, &p->group, std::max(1, score - 1)});
                    }
                    self(self, p, child.id, childPath, depth + 1);
                }
            };
            for (const auto &holder : providers_)
                if (const PaletteGroup *g = group(holder->group); inTree ? holder->group == groupFilter_ : g && g->searchesTree)
                    for (const PaletteEntry &top : holder->items) walk(walk, holder.get(), top.id, top.text, 0);
        }

        if (groupFilter_.empty() && scope_.empty() && !active.empty() && !keys) everyday(q, category);

        // Each provider's best score, onto its rows, then group-best first,
        // provider by provider, best row first (the manager's sort).
        for (size_t i = 0; i < scored_.size();) {
            const PaletteProvider *p = scored_[i].p;
            int best = 0;
            for (const PaletteRow &r : scored_)
                if (r.p == p) best = std::max(best, r.score);
            for (PaletteRow &r : scored_)
                if (r.p == p) r.groupBest = best;
            while (i < scored_.size() && scored_[i].groupBest) ++i;
        }
        std::stable_sort(scored_.begin(), scored_.end(), [](const PaletteRow &a, const PaletteRow &b) {
            if (!a.p != !b.p) return b.p == nullptr;  // the ways elsewhere: last
            if (a.groupBest != b.groupBest) return a.groupBest > b.groupBest;
            if (a.p != b.p) return a.providerId() < b.providerId();
            return a.score > b.score;
        });
    }
    applyGroupFilter();
    finish();
}

// Nothing typed: what was used last, the other open windows, and the way into the front app's menus.
void PaletteModel::emptyBox() {
    const int64_t twoDaysAgo = (clock ? clock() : wallMs()) - 2 * 24 * 3600 * 1000ll;
    for (const PaletteRecent &r : recent_) {
        if (r.ms < twoDaysAgo) continue;
        const PaletteProvider *p = provider(r.providerId);
        if (!p) continue;
        for (const PaletteEntry &e : p->items)
            if (e.id == r.itemId) {
                scored_.push_back({&e, p, &kRecent, 10000});
                break;
            }
    }
    const size_t recents = scored_.size();
    for (const auto &p : providers_) {
        if (p->group != "Running Apps") continue;
        size_t n = 0;
        for (const PaletteEntry &e : p->items) {
            if (n == kEmptyWindows) break;
            if (e.id == front_ || std::any_of(scored_.begin(), scored_.begin() + long(recents), [&](const PaletteRow &r) { return r.p == p.get() && r.e->id == e.id; })) continue;
            scored_.push_back({&e, p.get(), &kOpenWindows, 5000});
            ++n;
        }
    }
    for (const auto &p : providers_) {
        const PaletteGroup *g = group(p->group);
        if (!g || p->group != "This App" || g->abbr.empty()) continue;
        const auto app = std::find_if(p->items.begin(), p->items.end(), [](const PaletteEntry &e) { return e.id == "app"; });
        if (app == p->items.end()) continue;
        PaletteEntry &e = synth_.emplace_back();
        e.id = "front_menus", e.text = "Menus of " + app->text, e.desc = "Everything it can do", e.icon = "symbol:menu_open";
        e.action = "category_fill:" + g->abbr;
        scored_.push_back({&e, nullptr, &g->title, 1000});
    }
}

// Words with no prefix. Kept: everyday rows that have them (an app or a window also by what it is described as, or by
// letters of its name, below those), and the front app's menu entries that do. When none has: everything, as it was scored.
void PaletteModel::everyday(const std::u32string &q, const std::string &category) {
    std::vector<PaletteRow> menus;
    const auto look = [&](auto &&self, const PaletteProvider *p, const std::vector<PaletteEntry> &items, const std::string &path, int depth) -> void {
        if (depth > 32) return;
        for (const PaletteEntry &e : items) {
            const auto *kids = p->childrenOf(e.id);
            const bool own = !depth && (e.id == "app" || e.id == "all");  // only what holds the window's commands, or the unlisted ones
            const bool usable = !own && (kids || (!e.action.empty() && (!startsWith(e.action, "shell:") || e.action == "shell:appmenu.learn")));  // (ours, not the app's: but the one people look for)
            if (usable && hasWords(q, e.foldText, &e.starts)) {
                const PaletteEntry *shown = &e;
                if (!path.empty()) {
                    PaletteEntry &c = synth_.emplace_back(e);
                    c.desc = e.desc.empty() ? path : path + " · " + e.desc;
                    c.foldDesc = utf8::fold(c.desc);
                    shown = &c;
                }
                menus.push_back({shown, p, &p->group, fuzzyScore(q, e.foldText) + (e.foldText == q ? 100 : 0)});
            }
            if (kids) self(self, p, *kids, own && e.id == "all" ? path : path.empty() ? e.text : path + " › " + e.text, depth + 1);
        }
    };
    for (const auto &p : providers_)
        if (p->group == "This App") look(look, p.get(), p->items, {}, 0);
    std::stable_sort(menus.begin(), menus.end(), [](const PaletteRow &a, const PaletteRow &b) { return a.score > b.score; });
    if (menus.size() > kMenuRows) menus.resize(kMenuRows);

    std::vector<PaletteRow> kept;
    std::vector<const std::string *> elsewhere;
    int more = 0;
    bool any = !menus.empty();
    for (const PaletteRow &r : scored_) {
        const bool named = hasWords(q, r.e->foldText, &r.e->starts);
        if (!everydayGroup(*r.group)) {
            if (!named || *r.group == category) continue;
            ++more;
            if (std::none_of(elsewhere.begin(), elsewhere.end(), [&](const std::string *g) { return *g == *r.group; })) elsewhere.push_back(r.group);
            continue;
        }
        const bool told = !named && hasWords(q, r.e->foldDesc);
        any = any || named || told;
        PaletteRow k = r;
        if (named) k.score += r.e->foldText == q ? 100 : 20;
        if (named || told || !r.descOnly) kept.push_back(k);
    }
    if (!any) return;
    if (wide_) {
        scored_.insert(scored_.end(), menus.begin(), menus.end());
        return;
    }
    scored_ = std::move(kept);
    scored_.insert(scored_.end(), menus.begin(), menus.end());
    if (const PaletteGroup *g = category.empty() || everydayGroup(category) ? nullptr : group(category); g && !g->abbr.empty()) {
        PaletteEntry &e = synth_.emplace_back();
        e.id = "cat_" + g->title, e.text = "All of " + g->title, e.icon = "symbol:folder", e.action = "category_fill:" + g->abbr;
        scored_.push_back({&e, nullptr, &kMore, 2});
    }
    if (!more) return;
    std::sort(elsewhere.begin(), elsewhere.end(), [](const std::string *x, const std::string *y) { return *x < *y; });
    PaletteEntry &e = synth_.emplace_back();
    e.id = "more", e.text = std::to_string(more) + " more in ", e.icon = "symbol:more_horiz", e.action = "more:";
    const size_t said = std::min<size_t>(elsewhere.size(), elsewhere.size() > 3 ? 2 : 3);
    for (size_t i = 0; i < said; ++i) e.text += (i == 0 ? "" : i + 1 == elsewhere.size() ? " and " : ", ") + *elsewhere[i];
    if (said < elsewhere.size()) e.text += " and " + std::to_string(elsewhere.size() - said) + " others";
    scored_.push_back({&e, nullptr, &kMore, 1});
}

}  // namespace stillwater::svc
