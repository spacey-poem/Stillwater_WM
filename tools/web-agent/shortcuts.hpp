// An app's keyboard shortcuts as the agent found them (`--shortcuts`): one is kept only if its words and its keys stood in one row of
// what the window showed. So neither a guess nor what the model knows of the app gets in.
#pragma once

#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace shortcuts {

struct Pair {
    std::string keys, label, menu;
};

// The arrows and signs that menus write for a key's name, as names: "Alt+←" is "Alt+Left".
inline std::string spelled(std::string s) {
    static const std::pair<const char *, const char *> kSigns[] = {{"←", "Left"}, {"→", "Right"}, {"↑", "Up"}, {"↓", "Down"}, {"⇧", "Shift"}, {"⌫", "BackSpace"}, {"↵", "Enter"}};
    for (const auto &[sign, name] : kSigns)
        for (size_t at; (at = s.find(sign)) != std::string::npos;) s.replace(at, std::string(sign).size(), name);
    return s;
}

// Letters and digits, those that OCR takes for one another made one.
inline std::string plain(const std::string &s) {
    const std::string t = spelled(s);
    std::string out;
    for (size_t i = 0; i < t.size(); ++i) {
        const unsigned char c = (unsigned char)std::tolower((unsigned char)t[i]);
        if (std::isalnum(c) || c >= 0x80 || c == '|') out += c == 'i' || c == '1' || c == '|' ? 'l' : c == '0' ? 'o' : char(c);
    }
    return out;
}

// One row of a window: what was read in it, and whether there is something small in it that wasn't.
struct Row {
    std::string words;
    bool unread = false;
    auto operator<=>(const Row &) const = default;
};

// The page's rows, left to right, for `seen`.
inline void look(const stillwater::json::Value &page, std::set<Row> &seen) {
    struct Thing {
        double x, y, h;
        std::string words;
    };
    std::vector<Thing> all;
    if (const stillwater::json::Value *items = page.get("items"))
        for (const stillwater::json::Value &i : items->a)
            if (const stillwater::json::Value *at = i.get("at"); at && at->a.size() == 4 && i.str("kind") != "field") all.push_back({at->a[0].n, at->a[1].n, at->a[3].n, i.str("text")});
    std::sort(all.begin(), all.end(), [](const Thing &a, const Thing &b) { return a.x < b.x; });
    for (const Thing &t : all) {
        Row row;
        for (const Thing &o : all)
            if (std::abs((o.y + o.h / 2) - (t.y + t.h / 2)) <= std::max(5.0, std::min(t.h, o.h) * 0.6)) {
                if (o.words.empty()) row.unread = true;
                row.words += plain(o.words);
            }
        if (!row.words.empty()) seen.insert(row);
    }
}

enum class Stood { No, Seen, Read };  // Seen: its words and modifiers were read, the key itself only the model saw, in the picture

inline Stood stood(const Pair &p, const std::set<Row> &seen) {
    const std::string label = plain(p.label);
    // Each key by itself: they are drawn as keys, apart. ("Ctrl+,": a comma has no letters; it is one that wasn't read.)
    std::vector<std::string> keys;
    std::string k;
    bool sign = false;
    for (const char c : p.keys + " ") {
        if (c != ' ' && (c != '+' || k.empty())) k += c;
        else if (!k.empty()) {
            if (const std::string name = plain(k); !name.empty()) keys.push_back(name);
            else sign = true;
            k.clear();
        }
    }
    if (label.size() < 2 || (keys.empty() && !sign)) return Stood::No;
    std::sort(keys.begin(), keys.end(), [](const std::string &a, const std::string &b) { return a.size() > b.size(); });
    Stood best = Stood::No;
    for (const Row &row : seen) {
        std::string left = row.words;
        const size_t at = left.find(label);
        if (at == std::string::npos) continue;
        left.replace(at, label.size(), "\n");  // (a key that is only a letter of the label's isn't there)
        int modifiers = 0, missing = sign, lost = 0;
        for (const std::string &key : keys) {
            const bool modifier = key == "ctrl" || key == "shlft" || key == "alt" || key == "super";
            const size_t there = left.find(key);
            if (there != std::string::npos) left.replace(there, key.size(), "\n"), modifiers += modifier;
            else ++(modifier ? lost : missing);
        }
        if (lost) continue;
        if (!missing) return Stood::Read;
        if (missing == 1 && (modifiers || row.unread)) best = Stood::Seen;
    }
    return best;
}

// `p` among those found so far, or not. What was read goes before what was only seen: OCR and the model take an I for an L.
inline bool keep(const Pair &p, Stood how, std::vector<std::pair<Pair, Stood>> &found) {
    if (how == Stood::No) return false;
    const auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    };
    const auto clash = [&](const std::pair<Pair, Stood> &f) { return lower(f.first.keys) == lower(p.keys) && plain(f.first.label) != plain(p.label); };
    if (how == Stood::Seen && std::any_of(found.begin(), found.end(), [&](const auto &f) { return f.second == Stood::Read && clash(f); })) return false;
    if (how == Stood::Read) std::erase_if(found, [&](const auto &f) { return f.second == Stood::Seen && clash(f); });
    found.push_back({p, how});
    return true;
}

}  // namespace shortcuts
