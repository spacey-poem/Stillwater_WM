#include "reading.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

namespace json = stillwater::json;

namespace reading {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string bare(const std::string &s) {
    std::string out;
    std::string t = lower(s);
    for (size_t at; (at = t.find("\u00d7")) != std::string::npos;) t.replace(at, 2, "x");
    for (const char c : t)
        if (std::isalnum((unsigned char)c) || (unsigned char)c >= 0x80) out += c;
    return out;
}

namespace {

std::vector<std::string> tokens(const std::string &s) {
    std::vector<std::string> out(1);
    for (const char c : lower(s)) {
        if (std::isalnum((unsigned char)c) || (unsigned char)c >= 0x80) out.back() += c;
        else if (!out.back().empty()) out.emplace_back();
    }
    if (out.back().empty()) out.pop_back();
    return out;
}

// One letter another, too many or missing. (Not in a number: that would be another one.)
bool nearly(const std::string &a, const std::string &b) {
    if (a.size() < 5 || std::any_of(a.begin(), a.end(), [](unsigned char c) { return std::isdigit(c); })) return false;
    if (a.size() > b.size() + 1 || b.size() > a.size() + 1) return false;
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    const auto rest = [&](size_t x, size_t y) { return a.compare(std::min(i + x, a.size()), std::string::npos, b, std::min(i + y, b.size()), std::string::npos) == 0; };
    return rest(1, 1) || rest(1, 0) || rest(0, 1);
}

double overlap(const Line &a, const Line &b) {
    const double w = std::min(a.x + a.w, b.x + b.w) - std::max(a.x, b.x), h = std::min(a.y + a.h, b.y + b.h) - std::max(a.y, b.y);
    return w <= 0 || h <= 0 ? 0 : w * h / std::max(1.0, std::min(a.w * a.h, b.w * b.h));
}

// Where the window's top is on the page of `old`, by at least three of its lines seen again in `now` (its px), all at one distance. False: it can't be told.
bool standsAt(const std::vector<Line> &old, const std::vector<Line> &now, double &at) {
    std::multimap<std::string, const Line *> by;
    for (const Line &l : old)
        if (!l.stays && l.text.size() >= 5) by.emplace(bare(l.text), &l);
    std::vector<double> all;
    for (const Line &n : now) {
        if (n.text.size() < 5) continue;
        const auto [a, b] = by.equal_range(bare(n.text));
        for (auto i = a; i != b; ++i)
            if (std::abs(i->second->x - n.x) <= 4) all.push_back(i->second->y - n.y);
    }
    size_t best = 0, rival = 0;
    for (const double d : all) {
        const size_t n = size_t(std::count_if(all.begin(), all.end(), [&](double o) { return std::abs(o - d) <= 3; }));
        if (best && std::abs(d - at) <= 3) continue;
        if (n > best) rival = best, best = n, at = d;
        else rival = std::max(rival, n);
    }
    return best >= 3 && best >= 2 * rival;
}

}  // namespace

int fits(const std::string &wanted, const std::string &text) {
    const std::vector<std::string> want = tokens(wanted), have = tokens(text);
    if (want.empty() || have.empty()) return 0;
    // As it stands, from a word's beginning to a word's end: "OnePlus 15" isn't in "OnePlus 150", but in "One Plus 15".
    const std::string whole = bare(wanted);
    for (size_t i = 0; i < have.size(); ++i) {
        std::string run;
        for (size_t j = i; j < have.size() && run.size() < whole.size(); ++j)
            if ((run += have[j]) == whole) return 100;
    }
    size_t close = 0;
    for (const std::string &w : want) {
        if (std::find(have.begin(), have.end(), w) != have.end()) continue;
        if (std::none_of(have.begin(), have.end(), [&](const std::string &h) { return nearly(w, h) || (w.size() >= 4 && h.rfind(w, 0) == 0); })) return 0;
        ++close;
    }
    return close ? 60 : 80;
}

const Line *Page::find(const std::string &name) const {
    auto it = std::find_if(lines_.begin(), lines_.end(), [&](const Line &l) { return !name.empty() && l.name == name; });
    if (it == lines_.end()) it = std::find_if(lines_.begin(), lines_.end(), [&](const Line &l) { return !name.empty() && l.id == name; });
    return it == lines_.end() ? nullptr : &*it;
}

const Line *Page::has(const std::string &wanted, double from, double to, int *sure) const {
    const Line *best = nullptr;
    int most = 0;
    for (const Line &l : lines_) {
        if (const double y = l.stays ? l.y + at_ : l.y; y < from || y > to) continue;
        int how = l.stays ? std::min(fits(wanted, l.text), 50) : fits(wanted, l.text);  // a header has the words searched for, most often
        if (!how && !l.text.empty())
            for (const Line &n : lines_)  // its next line, in the same column
                if (n.stays == l.stays && n.y > l.y && n.y - (l.y + l.h) < 1.2 * l.h && std::abs(n.x - l.x) < 24 && fits(wanted, n.text) == 0) how = std::max(how, fits(wanted, l.text + " " + n.text) / 2);
        if (l.kind == "field") how = std::min(how, 30);  // what was typed there
        if (how > most) most = how, best = &l;
    }
    if (sure) *sure = most;
    return best;
}

bool Page::large(const Line &l) const {
    std::vector<double> high;
    for (const Line &o : lines_)
        if (o.kind == "line" && o.text.size() > 3) high.push_back(o.h);
    if (high.size() < 6 || l.kind == "icon" || l.kind == "field" || l.text.empty()) return false;
    std::nth_element(high.begin(), high.begin() + long(high.size() / 2), high.end());
    return l.h > 1.7 * high[high.size() / 2];
}

Page::Edge Page::below() const { return at_ >= endBelow_ - 4 ? End : at_ < most_ - 4 ? More : Unknown; }
Page::Edge Page::above() const { return at_ <= endAbove_ + 4 ? End : at_ > least_ + 4 ? More : Unknown; }

void Page::take(const json::Value &page, double asked) {
    const json::Value *items = page.get("items");
    if (!items) return;
    double went = page.num("scrolled");
    if (const json::Value *size = page.get("size"); size && size->a.size() == 2) high_ = size->a[1].n;
    std::map<std::string, const Line *> was;
    size_t before = 0, kept = 0;
    for (const Line &l : lines_)
        if (l.inView) was[l.id] = &l, before += !l.stays;
    std::vector<Line> now;
    for (const json::Value &i : items->a) {
        const json::Value *at = i.get("at");
        if (!at || at->a.size() != 4) continue;
        Line l{i.str("id"), i.str("kind"), i.str("text"), i.str("looks"), i.str("id"), at->a[0].n, at->a[1].n, at->a[2].n, at->a[3].n, i.num("sure", 100)};
        if (const auto w = was.find(l.id); w != was.end()) {
            const Line &o = *w->second;
            l.name = o.name;
            // In the window's px, before: what was in its place still while the page went is no part of what scrolls.
            const double y = o.stays ? o.y : o.y - at_;
            l.stays = std::abs(went) > 3 ? std::abs(l.y - y) <= 2 : o.stays;
            kept += !o.stays;
        }
        now.push_back(std::move(l));
    }
    const std::string title = page.str("title");
    lost_ = still_ = false;
    // It moved, and by the picture nobody can say how far: by the lines read before.
    const json::Value *fresh = page.get("new");
    const bool much = fresh && fresh->a.size() > 3;
    if (double at = 0; asked != 0 && std::abs(went) < 2 && much && title == title_ && standsAt(lines_, now, at) && std::abs(at - at_) > 3) went = at - at_, kept = before;
    // Another page: hardly anything of the last one is left. A window full of things that moved too far looks like that too.
    const bool other = pages_ == 0 || (lines_.empty() && asked == 0) || (went == 0 && before > 3 && kept * 4 < before) || (went == 0 && title != title_ && kept * 2 < before);
    if (other) {
        lost_ = asked != 0 && !lines_.empty() && title == title_;
        if (lost_ && before_.lines.empty()) before_ = {std::move(lines_), at_, least_, most_, endBelow_, endAbove_};
        if (!lost_) before_ = {};
        const bool same = lost_ && known_;
        const double top = top_, bottom = bottom_;
        const bool counts = !lost_;
        lines_.clear();
        at_ = least_ = most_ = 0, endBelow_ = 1e18, endAbove_ = -1e18, known_ = same, moved_ = lost_;
        top_ = same ? top : 0, bottom_ = same ? bottom : high_;
        pages_ += counts;
        if (lost_) (asked > 0 ? least_ : most_) = -asked;  // it came from there
    }
    title_ = title;
    if (went != 0) {
        at_ += went;
        moved_ = true;
        // What scrolls: from the highest thing that moved, or is new, to the lowest.
        double top = high_, bottom = 0;
        for (const Line &l : now)
            if (!l.stays) top = std::min(top, l.y), bottom = std::max(bottom, l.y + l.h);
        double head = 0, foot = high_;  // and no further than what stays above and below it
        for (const Line &l : now)
            if (l.stays && l.y + l.h <= top + 2) head = std::max(head, l.y + l.h);
            else if (l.stays && l.y >= bottom - 2) foot = std::min(foot, l.y);
        if (bottom - top > high_ * 0.2) top_ = head, bottom_ = std::max(foot, head + high_ * 0.2), known_ = true;
    }
    if (asked != 0 && !lost_) {
        // (Much that is new without a way that could be measured: it did move. Less than was asked says nothing yet: another part of the window goes at another pace.)
        still_ = std::abs(went) < 2 && !much;
        lost_ = std::abs(went) < 2 && much;
        if (still_ && std::abs(asked) > 6) (asked > 0 ? endBelow_ : endAbove_) = at_;
        else if (asked > 0 && at_ > endBelow_ + 4) endBelow_ = 1e18;  // it grew
        else if (asked < 0 && at_ < endAbove_ - 4) endAbove_ = -1e18;
    }
    least_ = std::min(least_, at_), most_ = std::max(most_, at_);
    // What is in view is as it is now. What went out of it stays known, unless something else is in its place now.
    std::vector<Line> all;
    std::set<std::string> ids;
    for (Line &l : now) {
        if (!l.stays) l.y += at_;
        ids.insert(l.id);
    }
    for (Line &l : lines_) {
        if (l.stays || ids.count(l.id)) continue;
        // Seen again after it was out of view: it has a new id, and is what it was.
        const auto again = std::find_if(now.begin(), now.end(), [&](const Line &n) { return !n.stays && !was.count(n.id) && n.kind == l.kind && overlap(n, l) > 0.5 && bare(n.text) == bare(l.text); });
        if (again != now.end()) {
            again->name = l.name;
            continue;
        }
        // Cut off by the edge now, and read as something else for it: it is what it was when all of it was seen.
        const auto cut = std::find_if(now.begin(), now.end(), [&](const Line &n) { return !n.stays && l.kind != "icon" && n.h < 0.85 * l.h && overlap(n, l) > 0.5 && std::abs(n.x - l.x) < l.h && bare(n.text) != bare(l.text); });
        if (cut != now.end() && went != 0) {
            cut->name = l.name, cut->text = l.text, cut->y = l.y, cut->h = l.h, cut->w = std::max(cut->w, l.w), cut->sure = l.sure;
            continue;
        }
        const double y = l.y + l.h / 2 - at_;
        if (y > top_ + 2 && y < bottom_ - 2 && (went == 0 || l.inView)) continue;  // it would be in view: it is gone
        if (std::any_of(now.begin(), now.end(), [&](const Line &n) { return !n.stays && overlap(n, l) > 0.5; })) continue;
        l.inView = false;
        all.push_back(std::move(l));
    }
    all.insert(all.end(), std::make_move_iterator(now.begin()), std::make_move_iterator(now.end()));
    const auto y = [&](const Line &l) { return l.stays ? l.y + at_ : l.y; };
    std::stable_sort(all.begin(), all.end(), [&](const Line &a, const Line &b) { return y(a) + a.h / 2 < y(b) + b.h / 2; });
    if (all.size() > 4000) all.erase(all.begin(), all.end() - 4000);
    lines_ = std::move(all);
    // Some of what was read before one that went too far is seen again: one page.
    if (before_.lines.empty() || lost_) return;
    std::vector<Line> view;
    for (const Line &l : lines_)
        if (l.inView && !l.stays) view.push_back(l), view.back().y -= at_;
    double at = 0;
    if (!standsAt(before_.lines, view, at)) return;
    const double by = at - at_;
    for (Line &l : lines_)
        if (!l.stays) l.y += by;
    for (Line &o : before_.lines) {
        if (o.stays) continue;
        const auto same = std::find_if(lines_.begin(), lines_.end(), [&](const Line &l) { return !l.stays && overlap(l, o) > 0.5; });
        if (same != lines_.end()) {
            if (bare(same->text) == bare(o.text)) same->name = o.name;
            else if (!same->inView && same->h < 0.85 * o.h) same->text = o.text, same->y = o.y, same->h = o.h;  // cut off when it was read again
            continue;
        }
        o.inView = false;
        lines_.push_back(std::move(o));
    }
    at_ = at;
    least_ = std::min(before_.least, least_ + by), most_ = std::max(before_.most, most_ + by);
    endBelow_ = endBelow_ < 1e17 ? endBelow_ + by : before_.endBelow, endAbove_ = endAbove_ > -1e17 ? endAbove_ + by : before_.endAbove;
    before_ = {};
    std::stable_sort(lines_.begin(), lines_.end(), [&](const Line &a, const Line &b) { return y(a) + a.h / 2 < y(b) + b.h / 2; });
}

}  // namespace reading
