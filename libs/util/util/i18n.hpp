// Runtime UI localization catalog (JSON plural-map catalogs from .swlang packs)
// and CLDR cardinal plural rules / BiDi script detection, with zero Qt dependency.
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace stillwater::i18n {

enum class Plural : uint8_t { Zero = 0, One, Two, Few, Many, Other };

const char *pluralKey(Plural p);

// CLDR cardinal plural category for integer `n` in `locale` (e.g. "en_US", "fr", "ru", "ar", "ja").
Plural pluralCategory(std::string_view locale, int64_t n);

// True if `utf8` contains any strong RTL character or explicit RTL directional mark.
bool containsRtlScript(std::string_view utf8);

// Replaces `{n}` occurrences in `pattern` with decimal `n`.
std::string formatCount(std::string_view pattern, int64_t n);

struct MessageEntry {
    std::string forms[6];  // indexed by Plural
    bool hasForm[6]{};
};

class Catalog {
public:
    Catalog() = default;

    bool loadJson(std::string_view jsonText);
    bool loadFile(const std::string &path);
    void clear();

    std::string locale() const;
    std::string direction() const;
    bool isRtl() const;
    std::vector<std::string> fonts() const;
    void setFonts(std::vector<std::string> paths);
    size_t size() const;
    uint64_t generation() const;

    std::string tr(std::string_view key, std::string_view fallback) const;
    std::string trn(std::string_view key, std::string_view singularFallback, std::string_view pluralFallback, int64_t n) const;

private:
    mutable std::mutex mu_;
    std::string locale_ = "default";
    std::string direction_ = "ltr";
    uint64_t generation_ = 1;
    std::unordered_map<std::string, MessageEntry> messages_;
    std::vector<std::string> fonts_;
};

// Process-wide catalog populated from the active language pack (falls back to 'default' when empty).
Catalog &globalCatalog();

inline std::string tr(std::string_view key, std::string_view fallback) { return globalCatalog().tr(key, fallback); }
inline std::string trn(std::string_view key, std::string_view singular, std::string_view plural, int64_t n) {
    return globalCatalog().trn(key, singular, plural, n);
}
inline std::string activeLocale() { return globalCatalog().locale(); }
inline std::string activeDirection() { return globalCatalog().direction(); }
inline bool activeRtl() { return globalCatalog().isRtl(); }
inline std::vector<std::string> activeFonts() { return globalCatalog().fonts(); }
inline uint64_t catalogGeneration() { return globalCatalog().generation(); }

}  // namespace stillwater::i18n
