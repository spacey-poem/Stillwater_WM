#include "ui/kit/focus_map.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stillwater::ui::kit {

namespace {

const std::string kNone;

bool alone(Role r) { return FocusMap::isField(r) || r == Role::Slider || r == Role::Terminal; }
bool roving(Role group) {
    return group == Role::ToolBar || group == Role::List || group == Role::Tree || group == Role::TabList || group == Role::Menu;
}
// Rows and the like: next to one of their own kind they are one stop wherever they are.
bool row(Role r) { return r == Role::ListItem || r == Role::TreeItem || r == Role::Radio || r == Role::Tab; }

// "page/child/12" -> "page/child/"; "" where the id doesn't end in a number.
std::string seriesOf(const std::string &id) {
    size_t n = id.size();
    while (n > 0 && std::isdigit(static_cast<unsigned char>(id[n - 1]))) --n;
    return n == id.size() || n == 0 || id[n - 1] != '/' ? std::string() : id.substr(0, n);
}

float cx(const AccessNode &n) { return n.x + n.w / 2; }
float cy(const AccessNode &n) { return n.y + n.h / 2; }

// Read as a page is: row by row, each from the left.
void byPlace(const std::vector<AccessNode> &nodes, std::vector<int> &v) {
    const auto at = [&](int i) -> const AccessNode & { return nodes[size_t(i)]; };
    std::stable_sort(v.begin(), v.end(), [&](int a, int b) { return cy(at(a)) < cy(at(b)); });
    for (size_t from = 0; from < v.size();) {
        size_t to = from + 1;
        while (to < v.size() && cy(at(v[to])) - cy(at(v[from])) < std::max(4.f, std::min(at(v[from]).h, at(v[to]).h) / 2)) ++to;
        std::stable_sort(v.begin() + long(from), v.begin() + long(to), [&](int a, int b) { return at(a).x < at(b).x; });
        from = to;
    }
}

bool begins(const std::string &s, const std::string &prefix) {
    if (prefix.empty() || s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i]))) return false;
    return true;
}

}  // namespace

FocusMap::FocusMap(std::vector<AccessNode> nodes, const Rules &rules) : nodes_(std::move(nodes)), order_(rules.order) {
    in_.assign(nodes_.size(), -1);
    group_.assign(nodes_.size(), {});
    const auto groupKey = [&](int g) { return g < 0 ? std::string() : nodes_[size_t(g)].key.substr(2); };  // "g:..."
    const auto rankOf = [&](const std::string &region) {
        return int(std::find(order_.begin(), order_.end(), region) - order_.begin());
    };

    int before = -1;  // the last control that is a stop, or in one, as they were drawn
    for (size_t k = 0; k < nodes_.size(); ++k) {
        const AccessNode &n = nodes_[k];
        const int g = n.parent;
        group_[k] = groupKey(g);
        const Role r = n.is.role;
        const bool takes = (n.is.states & kAccPressable) || isField(r) || r == Role::Terminal || (r == Role::Slider && n.is.range.any());
        if (n.id.empty() || !takes || r == Role::ScrollBar || (n.is.states & kAccDisabled)) continue;
        if (rules.skip && rules.skip(n)) continue;
        // Its region: the nearest group around it that is one, else the outermost.
        bool inScope = rules.scope.empty();
        std::string region;
        bool known = false;
        for (int p = g; p >= 0; p = nodes_[size_t(p)].parent) {
            const std::string key = groupKey(p);
            const Role pr = nodes_[size_t(p)].is.role;
            if (rules.scope.empty() ? pr == Role::Dialog || pr == Role::Menu : key == rules.scope) inScope = !rules.scope.empty();
            if (!known) region = key, known = rankOf(key) < int(order_.size());
        }
        if (!inScope) continue;
        // Scrolled away it can be brought back; under something else it isn't there.
        if ((n.is.states & kAccHidden) && !(n.is.states & kAccScrolled) && std::find(rules.under.begin(), rules.under.end(), region) == rules.under.end())
            continue;

        const Role gr = g < 0 ? Role::Panel : nodes_[size_t(g)].is.role;
        const std::string series = alone(r) ? std::string() : seriesOf(n.id);
        int stop = -1;
        std::string key;
        if (!alone(r) && roving(gr)) {
            key = group_[k] + "/*";
            for (size_t s = 0; s < stops_.size() && stop < 0; ++s)
                if (stops_[s].key == key) stop = int(s);
        } else if (!alone(r) && before >= 0 && nodes_[size_t(before)].parent == g && !alone(nodes_[size_t(before)].is.role)) {
            const AccessNode &b = nodes_[size_t(before)];
            if ((!series.empty() && series == seriesOf(b.id)) || (row(r) && b.is.role == r)) stop = in_[size_t(before)];
        }
        if (stop < 0) {
            Stop s;
            s.key = !key.empty() ? key : !series.empty() ? series + '#' : row(r) ? n.id.substr(0, n.id.rfind('/') + 1) + '#' : n.id;
            s.region = region;
            s.rank = rankOf(region);
            s.order = int(k);
            s.series = key.empty() && !series.empty();
            stop = int(stops_.size());
            stops_.push_back(std::move(s));
        }
        stops_[size_t(stop)].items.push_back(int(k));
        in_[k] = stop;
        before = int(k);
    }

    // The arrows go by place in any of them; Home, End and the letters by this order.
    for (Stop &s : stops_)
        if (!s.series && std::find(rules.itemsAsDrawn.begin(), rules.itemsAsDrawn.end(), s.region) == rules.itemsAsDrawn.end()) byPlace(nodes_, s.items);
    std::stable_sort(stops_.begin(), stops_.end(), [](const Stop &a, const Stop &b) { return a.rank < b.rank; });
    for (size_t from = 0; from < stops_.size();) {
        size_t to = from + 1;
        while (to < stops_.size() && stops_[to].region == stops_[from].region) ++to;
        const std::string &region = stops_[from].region;
        if (std::find(rules.asDrawn.begin(), rules.asDrawn.end(), region) == rules.asDrawn.end()) {
            std::vector<int> heads;
            std::unordered_map<int, size_t> at;
            for (size_t s = from; s < to; ++s) heads.push_back(stops_[s].items.front()), at[heads.back()] = s;
            byPlace(nodes_, heads);
            std::vector<Stop> sorted;
            for (const int h : heads) sorted.push_back(std::move(stops_[at[h]]));
            std::move(sorted.begin(), sorted.end(), stops_.begin() + long(from));
        }
        from = to;
    }
    for (size_t s = 0; s < stops_.size(); ++s)
        for (const int i : stops_[s].items) in_[size_t(i)] = int(s);
}

int FocusMap::find(const std::string &key) const {
    for (size_t k = 0; k < nodes_.size(); ++k)
        if (in_[k] >= 0 && nodes_[k].key == key) return int(k);
    return -1;
}

int FocusMap::findId(const std::string &id) const {
    for (size_t k = 0; k < nodes_.size(); ++k)
        if (in_[k] >= 0 && nodes_[k].id == id) return int(k);
    return -1;
}

int FocusMap::typing() const {
    for (size_t k = 0; k < nodes_.size(); ++k)
        if (in_[k] >= 0 && isField(nodes_[k].is.role) && (nodes_[k].is.states & kAccFocused)) return int(k);
    return -1;
}

int FocusMap::into(const Stop &s, const Memory &last) const {
    if (const auto it = last.find(s.key); it != last.end())
        for (const int i : s.items)
            if (nodes_[size_t(i)].key == it->second) return i;
    // A list opens on what is chosen in it; a toolbar on its first.
    for (const int i : s.items) {
        const Access &a = nodes_[size_t(i)].is;
        const bool one = row(a.role) || a.role == Role::CheckItem;
        if (one && (a.states & (kAccSelected | kAccChecked))) return i;
    }
    return s.items.front();
}

int FocusMap::tab(int from, int dir, const std::string &home, const Memory &last) const {
    if (stops_.empty()) return -1;
    const int n = int(stops_.size());
    int s = stopIndex(from);
    if (s < 0) {
        const int rank = int(std::find(order_.begin(), order_.end(), home) - order_.begin());
        int first = 0;
        while (first < n && stops_[size_t(first)].rank < rank) ++first;
        s = dir > 0 ? first : first - 1;
    } else {
        s += dir;
    }
    return into(stops_[size_t(((s % n) + n) % n)], last);
}

int FocusMap::region(int from, int dir, const std::string &home, const Memory &last) const {
    if (stops_.empty()) return -1;
    const int n = int(stops_.size());
    int s = stopIndex(from);
    if (s < 0) return tab(-1, dir, home, last);
    const std::string was = stops_[size_t(s)].region;
    for (int k = 0; k < n && stops_[size_t(s)].region == was; ++k) s = (s + dir + n) % n;
    // Backwards it came to that region's last stop: to its first.
    while (s > 0 && stops_[size_t(s - 1)].region == stops_[size_t(s)].region) --s;
    return into(stops_[size_t(s)], last);
}

int FocusMap::nearestThat(int from, int dx, int dy, const std::vector<int> &among) const {
    const AccessNode &a = nodes_[size_t(from)];
    int best = -1;
    float score = 0;
    for (const int i : among) {
        if (i == from) continue;
        const AccessNode &b = nodes_[size_t(i)];
        float d;
        if (dx) {
            const float along = (cx(b) - cx(a)) * float(dx);
            if (along < 1 || b.y >= a.y + a.h - 1 || b.y + b.h <= a.y + 1) continue;
            d = along + std::fabs(cy(b) - cy(a));
        } else {
            const float along = (cy(b) - cy(a)) * float(dy);
            // The next row begins past this one's middle: not a button in the same row.
            if (along < 1 || (dy > 0 ? b.y < cy(a) : b.y + b.h > cy(a))) continue;
            const float apart = std::max({0.f, b.x - (a.x + a.w), a.x - (b.x + b.w)});
            d = along + 4 * apart + 0.05f * std::fabs(b.x - a.x);
        }
        if (best < 0 || d < score) best = i, score = d;
    }
    return best;
}

int FocusMap::arrow(int from, int dx, int dy, bool wrap) const {
    const int s = stopIndex(from);
    if (s < 0) return -1;
    const Stop &stop = stops_[size_t(s)];
    if (const int best = nearestThat(from, dx, dy, stop.items); best >= 0) return best;
    if (wrap && dy) return dy > 0 ? stop.items.front() : stop.items.back();
    if (stop.series && dx) {
        const int k = int(std::find(stop.items.begin(), stop.items.end(), from) - stop.items.begin()) + dx;
        if (k >= 0 && k < int(stop.items.size())) return stop.items[size_t(k)];
    }
    return -1;
}

int FocusMap::beyond(int from, int dx, int dy) const {
    const int s = stopIndex(from);
    if (s < 0) return -1;
    std::vector<int> all;
    for (const Stop &o : stops_)
        if (o.region == stops_[size_t(s)].region) all.insert(all.end(), o.items.begin(), o.items.end());
    return nearestThat(from, dx, dy, all);
}

int FocusMap::end(int from, bool last) const {
    const int s = stopIndex(from);
    if (s < 0) return -1;
    return last ? stops_[size_t(s)].items.back() : stops_[size_t(s)].items.front();
}

int FocusMap::named(int from, const std::string &prefix) const {
    const int s = stopIndex(from);
    if (s < 0) return -1;
    const std::vector<int> &v = stops_[size_t(s)].items;
    const size_t at = size_t(std::find(v.begin(), v.end(), from) - v.begin());
    for (size_t k = 1; k <= v.size(); ++k) {
        const int i = v[(at + k) % v.size()];
        if (begins(nodes_[size_t(i)].is.name, prefix)) return i;
    }
    return -1;
}

int FocusMap::nearest(const std::string &region, float x, float y, const std::string &stop) const {
    const bool there = !stop.empty() && std::any_of(stops_.begin(), stops_.end(), [&](const Stop &s) { return s.region == region && s.key == stop; });
    int best = -1;
    float score = 0;
    for (size_t k = 0; k < nodes_.size(); ++k) {
        if (in_[k] < 0 || stops_[size_t(in_[k])].region != region || (there && stops_[size_t(in_[k])].key != stop)) continue;
        const float d = std::hypot(cx(nodes_[k]) - x, cy(nodes_[k]) - y);
        if (best < 0 || d < score) best = int(k), score = d;
    }
    return best;
}

int FocusMap::entry(bool last) const {
    if (stops_.empty()) return -1;
    if (last) return stops_.back().items.back();
    return into(stops_.front(), {});
}

bool FocusMap::roves(int i) const {
    const int s = stopIndex(i);
    return s >= 0 && stops_[size_t(s)].items.size() > 1;
}
const std::string &FocusMap::regionOf(int i) const {
    const int s = stopIndex(i);
    return s < 0 ? kNone : stops_[size_t(s)].region;
}
const std::string &FocusMap::groupOf(int i) const { return i < 0 ? kNone : group_[size_t(i)]; }
const std::string &FocusMap::stopOf(int i) const {
    const int s = stopIndex(i);
    return s < 0 ? kNone : stops_[size_t(s)].key;
}

}  // namespace stillwater::ui::kit
