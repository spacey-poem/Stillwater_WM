#include "ui/kit/access.hpp"

#include "ui/kit/ui.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace stillwater::ui::kit {

bool operator==(const Access &a, const Access &b) {
    return a.key == b.key && a.role == b.role && a.states == b.states && a.name == b.name && a.description == b.description && a.range == b.range &&
           a.text == b.text && a.caret == b.caret && a.selFrom == b.selFrom && a.selTo == b.selTo && a.actions == b.actions &&
           a.pos == b.pos && a.of == b.of;
}
bool operator==(const AccessNode &a, const AccessNode &b) {
    return a.id == b.id && a.parent == b.parent && a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h && a.key == b.key && a.is == b.is;
}

void AccessLog::clear() {
    regions.clear();
    said.clear();
    runs.clear();
    groups.clear();
    tips.clear();
    whole.clear();
    names.clear();
    group = -1, quiet = 0, order = 0;
    heading = false;
}

int AccessLog::groupAt(const Rect &box) {
    int top = group;
    while (top >= 0 && groups[size_t(top)].parent >= 0 && !groups[size_t(groups[size_t(top)].parent)].area) top = groups[size_t(top)].parent;
    if (top >= 0) {
        const Group &g = groups[size_t(top)];
        if (g.area || g.role == Role::Dialog || g.role == Role::Menu) return group;  // those lie over the window's parts
    }
    int in = -1;
    for (size_t k = 0; k < groups.size() && in < 0; ++k)
        if (groups[k].area && groups[k].box.holds(box.cx(), box.cy())) in = int(k);
    if (group < 0) return in;
    if (in < 0 || in > top) return group;
    // Where most of it lies: a list's first row may be half under the title bar
    Group &g = groups[size_t(top)];
    auto n = std::find_if(g.lies.begin(), g.lies.end(), [&](const auto &l) { return l.first == in; });
    if (n == g.lies.end()) n = g.lies.insert(n, {in, 0});
    ++n->second;
    g.parent = std::max_element(g.lies.begin(), g.lies.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    return group;
}

namespace {

using Rect = AccessLog::Rect;
using Run = AccessLog::Run;

constexpr uint32_t kTakes = kClick | kRightClick | kDrag | kHold;
// A region this much of the window is a background or a scrim, unless it says what it is.
constexpr float kBackdrop = 0.4f;

struct Item {
    std::string id;
    Rect box, clip;
    uint32_t flags = 0;
    int group = -1, order = 0;
    bool region = false, said = false;
    Access is;
    std::vector<int> runs;
};

Rect cut(const Rect &a, const Rect &b) {
    const float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    return {x0, y0, std::max(0.f, std::min(a.right(), b.right()) - x0), std::max(0.f, std::min(a.bottom(), b.bottom()) - y0)};
}

bool same(const Rect &a, const Rect &b) {
    return std::fabs(a.x - b.x) < 0.5f && std::fabs(a.y - b.y) < 0.5f && std::fabs(a.w - b.w) < 0.5f && std::fabs(a.h - b.h) < 0.5f;
}

// Text worth saying: not a lone bullet, dash or arrow drawn as a mark.
bool worded(const std::string &s) {
    size_t points = 0;
    bool alnum = false;
    for (const unsigned char c : s) {
        if ((c & 0xC0) != 0x80 && !std::isspace(c)) ++points;
        alnum |= std::isalnum(c) != 0;
    }
    if (alnum) return true;
    // Other scripts are words from two characters; "—", "•", "›" are one, "•••" is dots.
    return points >= 2 && s.find("•") == std::string::npos && s.find("·") == std::string::npos &&
           std::any_of(s.begin(), s.end(), [](unsigned char c) { return c >= 0x80; });
}

// A Material glyph's name as words: "arrow_back" -> "arrow back".
std::string glyphWords(std::string s) {
    if (s.empty() || s.front() == '/') return {};
    std::replace(s.begin(), s.end(), '_', ' ');
    s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

bool isField(Role r) { return r == Role::Entry || r == Role::Password || r == Role::Terminal; }
// Controls that are named by what is written beside them.
bool namedBeside(Role r) {
    return r == Role::Toggle || r == Role::CheckBox || r == Role::Radio || r == Role::Slider || r == Role::Entry || r == Role::Password ||
           r == Role::Progress;
}

// Pieces of one line drawn one after another (a search's highlighted words) are one text.
std::vector<Run> joined(const std::vector<Run> &in) {
    std::vector<Run> out;
    for (const Run &r : in) {
        if (!r.glyph && !out.empty()) {
            Run &l = out.back();
            const bool sameLine = !l.glyph && l.group == r.group && l.size == r.size && std::fabs(l.box.y - r.box.y) < 0.6f;
            if (sameLine && std::fabs(l.box.right() - r.box.x) < 1.5f) {
                l.text += r.text;
                l.box.w = r.box.right() - l.box.x;
                continue;
            }
            // The next line of a paragraph: under it, from the same edge or about the same middle.
            const float dy = r.box.y - l.box.y;
            const bool under = !l.glyph && l.group == r.group && l.size == r.size && l.heading == r.heading && r.order == l.order + 1 &&
                               dy > 0.5f && r.box.y - l.box.bottom() < r.size * 0.75f &&
                               (std::fabs(l.box.x - r.box.x) < 1.f || std::fabs(l.box.cx() - r.box.cx()) < 1.f);
            if (under) {
                l.text += ' ' + r.text;
                const float x1 = std::max(l.box.right(), r.box.right());
                l.box.x = std::min(l.box.x, r.box.x);
                l.box.w = x1 - l.box.x;
                l.box.h = r.box.bottom() - l.box.y;
                l.order = r.order;
                continue;
            }
        }
        out.push_back(r);
    }
    return out;
}

// What a label's key is made of: numbers may change ("42%" to "43%") and it stays the same label.
std::string keyText(const std::string &s) {
    std::string o;
    for (const char c : s) {
        const char d = std::isdigit(static_cast<unsigned char>(c)) ? '0' : c;
        if (d == '0' && !o.empty() && o.back() == '0') continue;
        o += d;
    }
    return o;
}

}  // namespace

std::vector<AccessNode> buildAccess(const AccessLog &log, float width, float height) {
    const Rect window{0, 0, width, height};
    const float backdrop = width * height * kBackdrop;
    std::vector<Run> runs = joined(log.runs);

    // ── The regions, one each: the last drawn is the one a press finds ──
    std::vector<Item> items;
    std::unordered_map<std::string, size_t> at;
    items.reserve(log.regions.size() + log.said.size());
    for (const auto &r : log.regions) {
        if (!(r.flags & kTakes)) continue;
        const auto [it, fresh] = at.try_emplace(r.id, items.size());
        if (fresh) items.emplace_back();
        Item &i = items[it->second];
        i.id = r.id, i.box = r.box, i.clip = r.clip, i.flags = r.flags, i.region = true;
        if (fresh) i.group = r.group, i.order = r.order;
    }
    for (const auto &s : log.said) {
        if (s.part) continue;
        const auto [it, fresh] = at.try_emplace(s.id, items.size());
        if (fresh) {
            Item i;
            i.id = s.id, i.box = s.box, i.clip = s.clip, i.group = s.group, i.order = s.order;
            items.push_back(std::move(i));
        }
        items[it->second].is = s.is;
        items[it->second].said = true;
    }
    const auto control = [&](const Item &i) {
        if (i.said) return true;
        return !(i.flags & kNoHover) && i.box.w * i.box.h < backdrop && i.box.w > 0 && i.box.h > 0;
    };
    // One group is in the other, or they are the same. Else one only lies over the other: a dialog, the terminal over a page.
    const auto together = [&](int a, int b) {
        const auto in = [&](int g, int of) {
            for (; g >= 0; g = log.groups[size_t(g)].parent)
                if (g == of) return true;
            return of < 0;
        };
        return in(a, b) || in(b, a);
    };
    // The smallest control that holds the point: one drawn before `order`, or with it (some draw
    // their text first), never an overlay for what lies under it, nor a bar for what scrolls below it
    // (that is clipped to another box).
    const auto holder = [&](float x, float y, int order, int group, const Rect &clip) {
        int best = -1;
        float area = 0;
        for (size_t k = 0; k < items.size(); ++k) {
            const Item &i = items[k];
            if ((i.order > order && (i.group != group || !same(i.clip, clip))) || !i.box.holds(x, y) || !control(i) || !together(i.group, group)) continue;
            const float a = i.box.w * i.box.h;
            if (best < 0 || a <= area) best = int(k), area = a;
        }
        return best;
    };
    for (const auto &s : log.said) {
        if (!s.part) continue;
        const int h = holder(s.box.cx(), s.box.cy(), s.order, s.group, s.clip);
        if (h >= 0 && items[size_t(h)].region) {
            Item &i = items[size_t(h)];
            i.said = true;
            i.is.role = s.is.role;
            i.is.states |= s.is.states;
            if (s.is.role == Role::Toggle) i.is.states &= ~uint32_t(kAccSelectable | kAccSelected);
            if (i.is.name.empty()) i.is.name = s.is.name;
        } else if (at.try_emplace(s.id, items.size()).second) {
            // Its row takes no press now (disabled, read only): still named by it.
            Item i;
            i.id = s.id, i.box = s.box, i.clip = s.clip, i.group = s.group, i.order = s.order, i.said = true, i.is = s.is;
            if (h >= 0 && i.is.name.empty()) i.is.name = items[size_t(h)].is.name;
            items.push_back(std::move(i));
        }
    }

    // ── The text: each to the control it is in ──
    std::vector<int> loose;
    std::unordered_map<int, std::string> glyphs;  // item -> the first glyph in it
    for (size_t r = 0; r < runs.size(); ++r) {
        const Run &t = runs[r];
        const int h = holder(t.box.cx(), t.box.cy(), t.order, t.group, t.clip);
        if (t.glyph) {
            if (h >= 0) glyphs.try_emplace(h, t.text);
        } else if (h < 0) {
            if (worded(t.text)) loose.push_back(int(r));
        } else if (worded(t.text)) {
            items[size_t(h)].runs.push_back(int(r));
        }
    }

    // ── Names ──
    // The label written left of it or over it; of a title with a line under it, the title (and the line).
    const auto beside = [&](const Item &i, std::string &more) -> std::string {
        int best = -1;
        float score = 1e9f;
        const auto box = [&](int r) -> const Rect & { return runs[size_t(r)].box; };
        for (const int r : loose) {
            const Rect &b = box(r);
            if (!together(runs[size_t(r)].group, i.group)) continue;
            float s;
            if (b.right() <= i.box.x + 4 && std::fabs(b.cy() - i.box.cy()) < std::max(20.f, i.box.h / 2 + 4))
                s = (i.box.x - b.right()) * 0.1f + std::fabs(b.cy() - i.box.cy()) + (b.cy() > i.box.cy() + 4 ? 12.f : 0.f);
            else if (b.bottom() <= i.box.y + 6 && i.box.y - b.bottom() < 40 && b.x < i.box.right() && b.right() > i.box.x)
                s = (i.box.y - b.bottom()) + std::fabs(b.x - i.box.x) * 0.2f;
            else continue;
            if (s < score) score = s, best = r;
        }
        if (best < 0) return {};
        for (const int r : loose) {
            const Rect &t = box(r), &b = box(best);
            if (runs[size_t(r)].size <= runs[size_t(best)].size || std::fabs(t.x - b.x) > 1.5f) continue;
            if (b.y - t.bottom() > 8 || b.y - t.bottom() < -6 || t.y >= b.y) continue;
            more = runs[size_t(best)].text;
            return runs[size_t(r)].text;
        }
        return runs[size_t(best)].text;
    };
    // The smallest named control that it lies in: its row.
    const auto rowOf = [&](size_t k) -> const Item * {
        const Item &i = items[k];
        const Item *best = nullptr;
        for (size_t o = 0; o < items.size(); ++o) {
            const Item &r = items[o];
            if (o == k || r.group != i.group || (r.order > i.order && !same(r.clip, i.clip)) || r.is.name.empty() || !control(r) || !r.box.holds(i.box.cx(), i.box.cy())) continue;
            if (r.box.w * r.box.h <= i.box.w * i.box.h || (best && r.box.w * r.box.h >= best->box.w * best->box.h)) continue;
            best = &r;
        }
        return best;
    };
    for (size_t k = 0; k < items.size(); ++k) {
        Item &i = items[k];
        if (!control(i)) continue;
        Access &a = i.is;
        if (const auto n = log.names.find(i.id); n != log.names.end()) {
            if (!n->second.first.empty()) a.name = n->second.first;
            if (!n->second.second.empty()) a.description = n->second.second;
        }
        const bool named = !a.name.empty();
        std::string tip;
        if (const auto t = log.tips.find(i.id); t != log.tips.end()) tip = t->second;
        const std::string tipTitle = tip.substr(0, tip.find('\n'));
        size_t next = 0;
        if (a.name.empty() && !isField(a.role) && !(a.range.any() && a.role != Role::None) && !i.runs.empty()) a.name = runs[size_t(i.runs[next++])].text;
        if (a.name.empty() && !tipTitle.empty()) a.name = tipTitle;
        if (a.name.empty() && namedBeside(a.role)) continue;  // once its neighbours have theirs
        if (a.name.empty())
            if (const auto g = glyphs.find(int(k)); g != glyphs.end()) a.name = glyphWords(g->second);
        if (!isField(a.role) && !a.range.any())
            for (; next < i.runs.size(); ++next) {
                const std::string &t = runs[size_t(i.runs[next])].text;
                if (a.name.find(t) != std::string::npos || a.description.find(t) != std::string::npos) continue;
                a.description += (a.description.empty() ? "" : ", ") + t;
            }
        // A switch that was named says its state: its tip only says what a press would do.
        if (a.description.empty() && !tip.empty() && tip != a.name && !(named && a.role == Role::Toggle)) {
            a.description = tip;
            std::replace(a.description.begin(), a.description.end(), '\n', ' ');
        }
    }

    for (size_t k = 0; k < items.size(); ++k) {
        Item &i = items[k];
        if (!control(i)) continue;
        const Item *row = rowOf(k);
        std::string more;
        if (i.is.name.empty() && namedBeside(i.is.role)) {
            if (row) i.is.name = row->is.name;
            else i.is.name = beside(i, more);
            if (i.is.name.empty())
                if (const auto g = glyphs.find(int(k)); g != glyphs.end()) i.is.name = glyphWords(g->second);
            if (i.is.description.empty()) i.is.description = more;
        } else if (i.is.role == Role::Radio && i.is.description.empty()) {
            i.is.description = beside(i, more);  // "90°": of what
        } else if (row && i.is.description.empty() && row->is.name != i.is.name) {
            i.is.description = row->is.name;  // "Timer": whose
        }
    }

    // ── What is in view: not scrolled or cut away, nor under something drawn later that takes the press ──
    const auto hidden = [&](const Rect &box, const Rect &clip, int order, const std::string &id) -> uint32_t {
        const Rect seen = cut(cut(box, clip), window);
        if (seen.w < 1 || seen.h < 1) return kAccHidden | kAccScrolled;
        for (auto r = log.regions.rbegin(); r != log.regions.rend(); ++r) {
            if (r->order <= order) break;
            if (!(r->flags & (kTakes | kNoHover)) || r->id == id) continue;
            // Only what is larger covers: a row's own button doesn't.
            if (r->box.w * r->box.h <= box.w * box.h) continue;
            const Rect over = cut(r->box, r->clip);
            if (over.holds(seen.cx(), seen.cy())) return kAccHidden;
        }
        return 0;
    };

    // ── The nodes: groups with something in them, controls and labels, as they were drawn ──
    struct Out {
        AccessNode node;
        int group, order;
    };
    std::vector<Out> outs;
    for (Item &i : items) {
        if (!control(i)) continue;
        Access &a = i.is;
        const bool drag = i.region && !(i.flags & (kClick | kRightClick | kHold));
        if (a.role == Role::None) {
            if (drag || !i.region) continue;  // a handle that said nothing about itself
            a.role = Role::Button;
        }
        if (!i.region && a.role != Role::Label && a.role != Role::Heading && a.role != Role::Image && a.role != Role::Progress &&
            a.role != Role::Terminal && a.role != Role::ListItem)
            a.states |= kAccDisabled;
        if (i.region && (i.flags & (kClick | kHold))) a.states |= kAccPressable;
        a.states |= hidden(i.box, i.clip, i.order, i.id);
        std::string key = a.key.empty() ? "h:" + i.id : "k:" + a.key;
        outs.push_back({{std::move(key), -1, i.box.x, i.box.y, i.box.w, i.box.h, std::move(a), i.id, i.clip.x, i.clip.y, i.clip.w, i.clip.h}, i.group, i.order});
    }
    std::map<std::string, int> seen;
    for (const int r : loose) {
        const Run &t = runs[size_t(r)];
        AccessNode n;
        n.is.role = t.heading ? Role::Heading : Role::Label;
        n.is.name = t.text;
        n.is.states |= hidden(t.box, t.clip, t.order, {});
        n.key = "t:" + (t.group >= 0 ? log.groups[size_t(t.group)].key : std::string()) + '#' + keyText(t.text);
        if (const int nth = seen[n.key]++) n.key += '#' + std::to_string(nth);
        n.x = t.box.x, n.y = t.box.y, n.w = t.box.w, n.h = t.box.h;
        outs.push_back({std::move(n), t.group, t.order});
    }
    std::vector<char> used(log.groups.size(), 0);
    for (const Out &o : outs)
        for (int g = o.group; g >= 0 && !used[size_t(g)]; g = log.groups[size_t(g)].parent) used[size_t(g)] = 1;
    std::map<std::string, int> groupKeys;
    for (size_t g = 0; g < log.groups.size(); ++g) {
        if (!used[g]) continue;
        const auto &from = log.groups[g];
        AccessNode n;
        n.key = "g:" + from.key;
        if (const int nth = groupKeys[n.key]++) n.key += '#' + std::to_string(nth);
        n.is.role = from.role;
        n.is.name = from.name;
        outs.push_back({std::move(n), from.parent, from.order});
    }
    std::stable_sort(outs.begin(), outs.end(), [](const Out &a, const Out &b) { return a.order < b.order; });
    // A group's order is before all that is in it, so parents come first.
    std::vector<int> groupAt(log.groups.size(), -1);
    {
        std::map<int, size_t> byOrder;
        for (size_t g = 0; g < log.groups.size(); ++g) byOrder[log.groups[g].order] = g;
        for (size_t k = 0; k < outs.size(); ++k)
            if (outs[k].node.key[0] == 'g') groupAt[byOrder[outs[k].order]] = int(k);
    }
    std::vector<AccessNode> nodes;
    nodes.reserve(outs.size());
    for (Out &o : outs) {
        o.node.parent = o.group >= 0 ? groupAt[size_t(o.group)] : -1;
        nodes.push_back(std::move(o.node));
    }
    // A group is as large as what is in it, in view if any of it is, and a dialog is called what it says first.
    std::vector<Rect> bounds(nodes.size());
    std::vector<char> any(nodes.size(), 0), shown(nodes.size(), 0);
    for (size_t k = nodes.size(); k-- > 0;) {
        AccessNode &n = nodes[k];
        const bool group = n.key[0] == 'g';
        if (group) {
            if (any[k]) n.x = bounds[k].x, n.y = bounds[k].y, n.w = bounds[k].w, n.h = bounds[k].h;
            if (!shown[k]) n.is.states |= kAccHidden;
        }
        if (n.parent < 0) continue;
        const size_t p = size_t(n.parent);
        const bool vis = !(n.is.states & kAccHidden);
        // In view things say how large it is; what is scrolled out only where nothing is in view.
        if (!any[p] || (vis && !shown[p])) bounds[p] = {n.x, n.y, n.w, n.h};
        else if (vis || !shown[p]) {
            Rect &b = bounds[p];
            const float x1 = std::max(b.right(), n.x + n.w), y1 = std::max(b.bottom(), n.y + n.h);
            b.x = std::min(b.x, n.x), b.y = std::min(b.y, n.y);
            b.w = x1 - b.x, b.h = y1 - b.y;
        }
        any[p] = 1;
        if (vis) shown[p] = 1;
    }
    for (size_t k = 0; k < nodes.size(); ++k) {
        const int p = nodes[k].parent;
        if (p < 0 || nodes[size_t(p)].is.role != Role::Dialog || !nodes[size_t(p)].is.name.empty()) continue;
        if (nodes[k].is.role == Role::Label || nodes[k].is.role == Role::Heading) nodes[size_t(p)].is.name = nodes[k].is.name;
    }
    return nodes;
}

}  // namespace stillwater::ui::kit
