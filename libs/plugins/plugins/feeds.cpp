#include "plugins/feeds.hpp"

#include "plugins/package.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::plugins {

namespace {

struct Field {
    std::string_view name;
    enum Type { Condition, Number, Bool, Text } type;
    double min = 0, max = 0;
    bool required = false;
};

// sdk/docs/apps.md "Feeds" has the same table for authors.
constexpr Field kWeather[] = {
    {"condition", Field::Condition, 0, 0, true},
    {"temperature", Field::Number, -100, 70, true},
    {"feels-like", Field::Number, -120, 90},
    {"high", Field::Number, -100, 70},
    {"low", Field::Number, -100, 70},
    {"humidity", Field::Number, 0, 100},
    {"precipitation", Field::Number, 0, 100},
    {"night", Field::Bool},
    {"place", Field::Text, 0, 64},
    {"observed", Field::Number, 0, 1e11},
};
constexpr std::string_view kConditions[] = {"clear", "partly-cloudy", "cloudy", "fog", "drizzle", "rain",
                                            "sleet", "snow", "thunderstorm", "wind", "unknown"};

bool good(const Field &f, const std::string &v) {
    switch (f.type) {
    case Field::Condition: return std::find(std::begin(kConditions), std::end(kConditions), v) != std::end(kConditions);
    case Field::Number: {
        double n = 0;
        const auto r = std::from_chars(v.data(), v.data() + v.size(), n);
        return r.ec == std::errc() && r.ptr == v.data() + v.size() && std::isfinite(n) && n >= f.min && n <= f.max;
    }
    case Field::Bool: return v == "true" || v == "false";
    case Field::Text:
        return !v.empty() && v.size() <= size_t(f.max) &&
               std::none_of(v.begin(), v.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; });
    }
    return false;
}

}  // namespace

bool validFeedKind(std::string_view kind) {
    if (kind.empty() || kind.size() > 32 || kind == "system" || kind == "media") return false;
    return std::all_of(kind.begin(), kind.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

bool checkFeed(std::string_view kind, const FeedData &in, FeedData &out, std::string &why, std::string &note) {
    why.clear(), note.clear(), out.clear();
    if (kind != "weather") return out = in, true;
    auto leave = [&](const std::string &k) { note += (note.empty() ? "" : ", ") + k; };
    for (const auto &[k, v] : in) {
        const auto f = std::find_if(std::begin(kWeather), std::end(kWeather), [&](const Field &w) { return w.name == k; });
        const bool twice = std::any_of(out.begin(), out.end(), [&](const auto &p) { return p.first == k; });
        if (f != std::end(kWeather) && !twice && good(*f, v)) out.emplace_back(k, v);
        else leave(k);
    }
    for (const Field &f : kWeather)
        if (f.required && std::none_of(out.begin(), out.end(), [&](const auto &p) { return p.first == f.name; }))
            return why = std::string(kind) + " needs a valid '" + std::string(f.name) + "'", out.clear(), false;
    return true;
}

bool unpackText(std::string_view b, size_t &at, std::string &s, size_t cap) {
    uint32_t n = 0;
    if (at + 4 > b.size()) return false;
    std::memcpy(&n, b.data() + at, 4);
    if (n > cap || at + 4 + n > b.size()) return false;
    s.assign(b.data() + at + 4, n);
    at += 4 + n;
    return true;
}

bool unpackPairs(std::string_view b, size_t &at, FeedData &out) {
    uint32_t n = 0;
    if (at + 4 > b.size()) return false;
    std::memcpy(&n, b.data() + at, 4);
    at += 4;
    for (uint32_t i = 0; i < n && i < 32; ++i) {
        std::string k, v;
        if (!unpackText(b, at, k, 32) || !unpackText(b, at, v, 256) || k.empty()) break;
        out.emplace_back(std::move(k), std::move(v));
    }
    return true;
}

std::string appFeedsPath(const std::string &package) {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt || !validPackageId(package)) return {};
    return std::string(rt) + "/stillwater/feeds/" + package + ".json";
}

FeedMap readAppFeeds(const std::string &package, const std::vector<std::string> &kinds) {
    FeedMap out;
    const std::string path = appFeedsPath(package);
    std::string text;
    if (path.empty() || !readFile(path, text, 256 * 1024)) return out;
    const json::Value root = json::parse(text);
    const json::Value *list = root.get("feeds");
    if (!list) return out;
    for (const auto &e : list->a) {
        const std::string kind = e.str("kind");
        if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) continue;
        FeedData data;
        if (const json::Value *d = e.get("data"))
            for (const auto &p : d->a)
                if (p.a.size() == 2 && data.size() < 32 && !p.a[0].s.empty() && p.a[0].s.size() <= 32 && p.a[1].s.size() <= 256)
                    data.emplace_back(p.a[0].s, p.a[1].s);
        FeedSnapshot f;
        std::string why, note;
        if (data.empty() || !checkFeed(kind, data, f.data, why, note)) continue;
        f.published = int64_t(e.num("published", 0));
        out[kind] = std::move(f);
    }
    return out;
}

bool writeAppFeeds(const std::string &package, const FeedMap &feeds) {
    const std::string path = appFeedsPath(package);
    if (path.empty()) return false;
    if (feeds.empty()) return ::unlink(path.c_str()), true;
    std::string o = "{\"feeds\": [";
    for (const auto &[kind, f] : feeds) {
        o += (o.back() == '[' ? "\n  " : ",\n  ");
        o += "{\"kind\": " + json::quote(kind) + ", \"published\": " + std::to_string(f.published) + ", \"data\": [";
        for (size_t i = 0; i < f.data.size(); ++i)
            o += (i ? ", [" : "[") + json::quote(f.data[i].first) + ", " + json::quote(f.data[i].second) + "]";
        o += "]}";
    }
    ::mkdir((std::string(std::getenv("XDG_RUNTIME_DIR")) + "/stillwater").c_str(), 0700);
    return writeFileAtomic(path, o + "\n]}\n");
}

}  // namespace stillwater::plugins
