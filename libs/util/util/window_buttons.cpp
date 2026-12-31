#include "util/window_buttons.hpp"

#include <algorithm>
#include <optional>

namespace stillwater::winbuttons {

namespace {

constexpr struct {
    Button button;
    const char *name;
    char kde;
} kNames[] = {{Button::Minimize, "minimize", 'I'}, {Button::Maximize, "maximize", 'A'}, {Button::Close, "close", 'X'}};

std::optional<Button> named(std::string_view s) {
    for (const auto &n : kNames)
        if (s == n.name) return n.button;
    return std::nullopt;
}
std::optional<Button> lettered(char c) {
    for (const auto &n : kNames)
        if (c == n.kde) return n.button;
    return std::nullopt;
}
const char *nameOf(Button b) { return kNames[int(b)].name; }

std::string_view bare(std::string_view s) {
    const auto quiet = [](char c) { return c == ' ' || c == '\t' || c == '"' || c == '\'' || c == '\n' || c == '\r'; };
    while (!s.empty() && quiet(s.front())) s.remove_prefix(1);
    while (!s.empty() && quiet(s.back())) s.remove_suffix(1);
    return s;
}

struct Words {
    std::vector<std::string> side[2];
};
// "a,b:c" as its words, side by side. No colon: all of it is the left side (GNOME's rule).
Words words(std::string_view line) {
    Words out;
    line = bare(line);
    int side = 0;
    std::string word;
    const auto end = [&] {
        if (const std::string_view w = bare(word); !w.empty() && out.side[side].size() < 16) out.side[side].emplace_back(w);
        word.clear();
    };
    for (char c : line) {
        if (c == ',') end();
        else if (c == ':') end(), side = 1;
        else word += c;
    }
    end();
    return out;
}

void put(Layout &l, bool left, Button b) {
    if (!l.has(b)) (left ? l.left : l.right).push_back(b);
}
Layout whole(Layout l) {
    if (!l.has(Button::Close)) {
        if (l.right.empty() && !l.left.empty()) l.left.insert(l.left.begin(), Button::Close);
        else l.right.push_back(Button::Close);
    }
    return l;
}

// The others' words of a side, ours put where the first of ours was (else at the inner end on the left, before the last on the right).
template <class T, class IsOurs>
std::vector<T> merged(const std::vector<T> &was, const std::vector<T> &ours, bool left, IsOurs isOurs) {
    std::vector<T> out;
    size_t at = std::string::npos;
    for (const T &w : was) {
        if (!isOurs(w)) out.push_back(w);
        else if (at == std::string::npos) at = out.size();
    }
    if (at == std::string::npos) at = left ? 0 : out.size();
    out.insert(out.begin() + long(std::min(at, out.size())), ours.begin(), ours.end());
    return out;
}

}  // namespace

bool Layout::has(Button b) const {
    return std::find(left.begin(), left.end(), b) != left.end() || std::find(right.begin(), right.end(), b) != right.end();
}

void Layout::remove(Button b) {
    std::erase(left, b);
    std::erase(right, b);
}

void Layout::place(Button b, bool onLeft, size_t index) {
    remove(b);
    auto &side = onLeft ? left : right;
    side.insert(side.begin() + long(std::min(index, side.size())), b);
}

void Layout::toSide(bool onLeft) {
    std::vector<Button> all;
    for (const Button b : {Button::Minimize, Button::Maximize, Button::Close})
        if (has(b)) all.push_back(b);
    left.clear(), right.clear();
    if (onLeft && !all.empty() && all.back() == Button::Close) std::rotate(all.begin(), all.end() - 1, all.end());
    (onLeft ? left : right) = std::move(all);
}

void Layout::add(Button b) {
    if (has(b)) return;
    const auto closeAt = std::find(left.begin(), left.end(), Button::Close);
    const bool onLeft = closeAt != left.end() && right.empty();
    auto &side = onLeft ? left : !right.empty() || left.empty() ? right : left;
    const Button other = b == Button::Minimize ? Button::Maximize : Button::Minimize;
    if (auto at = std::find(side.begin(), side.end(), other); at != side.end()) {
        side.insert(b == Button::Minimize ? at : at + 1, b);
        return;
    }
    if (auto at = std::find(side.begin(), side.end(), Button::Close); at != side.end() && !onLeft) side.insert(at, b);
    else side.push_back(b);
}

Layout parse(std::string_view line) { return fromGnome(line); }

std::string text(const Layout &l) {
    std::string out;
    for (const bool left : {true, false}) {
        if (!left) out += ':';
        bool first = true;
        for (const Button b : left ? l.left : l.right) out += (first ? "" : ","), out += nameOf(b), first = false;
    }
    return out;
}

Layout fromGnome(std::string_view value) {
    if (bare(value).empty()) return {};
    Layout l{{}, {}};
    const Words w = words(value);
    for (int s : {0, 1})
        for (const auto &n : w.side[s])
            if (const auto b = named(n)) put(l, s == 0, *b);
    return whole(std::move(l));
}

std::string toGnome(const Layout &l, std::string_view was) {
    const Words w = words(was);
    std::string out;
    for (int s : {0, 1}) {
        if (s) out += ':';
        std::vector<std::string> ours;
        for (const Button b : s ? l.right : l.left) ours.emplace_back(nameOf(b));
        bool first = true;
        for (const auto &n : merged(w.side[s], ours, s == 0, [](const std::string &n) { return named(n).has_value(); }))
            out += (first ? "" : ","), out += n, first = false;
    }
    return out;
}

bool gnomeStock(std::string_view value) {
    if (bare(value).empty()) return true;
    const Layout l = fromGnome(value);
    return l.left.empty() && l.right == std::vector{Button::Close};
}

Layout fromKde(std::string_view left, std::string_view right) {
    Layout l{{}, {}};
    for (char c : left)
        if (const auto b = lettered(c)) put(l, true, *b);
    for (char c : right)
        if (const auto b = lettered(c)) put(l, false, *b);
    return whole(std::move(l));
}

Kde toKde(const Layout &l, const Kde &was) {
    const auto side = [](const std::vector<Button> &ours, const std::string &was, bool left) {
        std::vector<char> letters;
        for (const Button b : ours) letters.push_back(kNames[int(b)].kde);
        const auto m = merged(std::vector<char>(was.begin(), was.end()), letters, left, [](char c) { return lettered(c).has_value(); });
        return std::string(m.begin(), m.end());
    };
    return {side(l.left, was.left, true), side(l.right, was.right, false)};
}

}  // namespace stillwater::winbuttons
