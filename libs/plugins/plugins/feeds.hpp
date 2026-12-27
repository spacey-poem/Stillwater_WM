#pragma once
// Feeds (docs/plugins.md "Feeds"): one-way snapshots from connected packages to confined ones. What a
// kind's snapshot must look like; the interface layer keeps and hands them over (ext_host.cpp).
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace stillwater::plugins {

using FeedData = std::vector<std::pair<std::string, std::string>>;

// A kind a package may publish: 1-32 of [a-z0-9-], not one the host publishes itself.
bool validFeedKind(std::string_view kind);
// The snapshot as readers get it. A kind without a schema passes as it is. "weather": `condition` (one of
// a fixed list) and `temperature` (Celsius) are required, unknown fields are left out, a bad value of an
// optional field leaves that field out. False with a reason when it can't be used; `note` ("" none) names
// what was left out.
bool checkFeed(std::string_view kind, const FeedData &in, FeedData &out, std::string &why, std::string &note);

// The packed forms of swr.h: a "text" (u32 length, bytes) and a snapshot's data (u32 n, then n key and
// value texts; keys 1-32 bytes, values up to 256, 32 pairs at most). False when cut short.
bool unpackText(std::string_view b, size_t &at, std::string &s, size_t cap);
bool unpackPairs(std::string_view b, size_t &at, FeedData &out);

struct FeedSnapshot {
    int64_t published = 0;  // seconds since the epoch
    FeedData data;
};
using FeedMap = std::map<std::string, FeedSnapshot>;  // by kind
// What a package's app part published, in $XDG_RUNTIME_DIR/stillwater/feeds/<package>.json: written by
// stillwater-app, read by the interface layer. It outlives the app's process (an interval run ends
// long before the next), not the session. readAppFeeds keeps only what `kinds` lists and checkFeed takes.
std::string appFeedsPath(const std::string &package);
FeedMap readAppFeeds(const std::string &package, const std::vector<std::string> &kinds);
bool writeAppFeeds(const std::string &package, const FeedMap &feeds);

}  // namespace stillwater::plugins
