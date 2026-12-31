// Emoji catalog and search for the on-screen keyboard and standalone emoji
// picker (no Skia and no compositor). Built from the same verified shortcode
// set as tools/autocorrect/emoji_table.inc, deduplicated by emoji glyph with
// all aliases kept searchable.
#pragma once

#include <cstddef>
#include <string_view>
#include <vector>

namespace stillwater::ui::osk {

enum class EmojiCat : int {
    All = 0,
    Smileys,
    Hearts,
    Hands,
    Nature,
    Food,
    Travel,
    Objects,
    Symbols,
    Count,
};

struct EmojiCategoryInfo {
    EmojiCat cat;
    const char *name;
    const char *icon; // Material Symbols Rounded glyph
};

struct EmojiItem {
    const char *glyph;   // UTF-8 emoji sequence
    const char *label;   // primary shortcode (e.g. "smile")
    const char *search;  // space-separated lowercase aliases for substring match
    EmojiCat cat;
};

const std::vector<EmojiCategoryInfo> &emojiCategories();
const std::vector<EmojiItem> &emojiItems();
std::vector<size_t> emojiFilter(EmojiCat cat, std::string_view query);

}  // namespace stillwater::ui::osk
