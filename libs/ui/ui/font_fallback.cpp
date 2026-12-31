// Compiled without RTTI (CMakeLists): it subclasses a Skia class, and Skia is built without it.
#include "ui/font_fallback.hpp"

#include "include/core/SkFontStyle.h"
#include "include/core/SkStream.h"
#include "include/core/SkString.h"
#include "include/core/SkTypeface.h"

#include <mutex>
#include <string>
#include <unordered_map>

namespace stillwater::ui {

namespace {

// Characters that should prefer the color emoji font over monochrome outline
// fallbacks like DejaVu Sans / FreeSerif (which claim emoji codepoints first
// in fontconfig). Keeps text-default UI symbols like ★ (U+2605) and → (U+2192)
// monochrome unless explicitly paired with U+FE0F.
bool prefersColorEmoji(SkUnichar ch, SkUnichar variation) {
    if (ch >= 0x1F000 && ch <= 0x1FAFF) return true;
    if (variation == 0xFE0F) return true;
    if ((ch >= 0x231A && ch <= 0x231B) || (ch >= 0x23E9 && ch <= 0x23EC) || ch == 0x23F0 || ch == 0x23F3) return true;
    if ((ch >= 0x25FD && ch <= 0x25FE) || (ch >= 0x2614 && ch <= 0x2615) || (ch >= 0x2648 && ch <= 0x2653)) return true;
    if (ch == 0x267F || ch == 0x2693 || ch == 0x26A1 || (ch >= 0x26AA && ch <= 0x26AB) || (ch >= 0x26BD && ch <= 0x26BE) ||
        (ch >= 0x26C4 && ch <= 0x26C5) || ch == 0x26CE || ch == 0x26D4 || ch == 0x26EA || (ch >= 0x26F2 && ch <= 0x26F3) ||
        ch == 0x26F5 || ch == 0x26FA || ch == 0x26FD || ch == 0x2705 || (ch >= 0x270A && ch <= 0x270B) || ch == 0x2728 ||
        ch == 0x274C || ch == 0x274E || (ch >= 0x2753 && ch <= 0x2755) || ch == 0x2757 || (ch >= 0x2795 && ch <= 0x2797) ||
        ch == 0x27B0 || ch == 0x27BF || (ch >= 0x2B1B && ch <= 0x2B1C) || ch == 0x2B50 || ch == 0x2B55)
        return true;
    return false;
}

// The shaper's font manager: fontconfig's, with its fallback answers kept. A character the UI font
// lacks (a ★ in "2026 · ★ 7.7", CJK in a title) sends every new string it is in to fontconfig's
// fallback search, about a millisecond each (240 times the shaping itself); a list of new rows
// then cost tens of milliseconds a frame. Kept per character, family, style and languages: each
// is searched once. Emoji codepoints prefer the system color emoji font (Noto Color Emoji / emoji)
// so they don't fall back to monochrome outline fonts. Everything else goes straight to fontconfig's manager.
class FallbackCache final : public SkFontMgr {
public:
    explicit FallbackCache(sk_sp<SkFontMgr> inner) : in_(std::move(inner)) {}

protected:
    int onCountFamilies() const override { return in_->countFamilies(); }
    void onGetFamilyName(int i, SkString *name) const override { in_->getFamilyName(i, name); }
    sk_sp<SkFontStyleSet> onCreateStyleSet(int i) const override { return in_->createStyleSet(i); }
    sk_sp<SkFontStyleSet> onMatchFamily(const char family[]) const override { return in_->matchFamily(family); }
    sk_sp<SkTypeface> onMatchFamilyStyle(const char family[], const SkFontStyle &style) const override {
        return in_->matchFamilyStyle(family, style);
    }
    sk_sp<SkTypeface> onMatchFamilyStyleCharacter(const char family[], const SkFontStyle &style, const char *bcp47[],
                                                  int n, SkUnichar ch) const override {
        std::string key = std::to_string(ch) + '|' + (family ? family : "") + '|' + std::to_string(style.weight()) + ',' +
                          std::to_string(style.width()) + ',' + std::to_string(int(style.slant()));
        for (int i = 0; i < n; ++i) key += std::string("|") + (bcp47[i] ? bcp47[i] : "");
        std::lock_guard<std::mutex> l(mu_);
        if (auto it = chars_.find(key); it != chars_.end()) return it->second;
        if (chars_.size() > 4096) chars_.clear();
        if (sk_sp<SkTypeface> em = matchColorEmoji(ch, 0)) return chars_[key] = em;
        return chars_[key] = in_->matchFamilyStyleCharacter(family, style, bcp47, n, ch);
    }
    sk_sp<SkTypeface> onMatch(const Request &r) const override { return in_->match(r); }
    sk_sp<SkTypeface> onFallback(const Request &r) const override {
        if (r.cmapEntries.empty() || !r.model.empty()) return in_->fallback(r);
        const SkUnichar ch = r.cmapEntries[0].character;
        const SkUnichar var = r.cmapEntries[0].variation;
        std::string key = "r|" + std::to_string(ch) + ',' + std::to_string(var) +
                          '|' + (r.familyName ? r.familyName : "") + '|' + std::to_string(r.syntheticBold.value_or(false)) +
                          std::to_string(r.syntheticOblique.value_or(false));
        for (const char *b : r.bcp47) key += std::string("|") + (b ? b : "");
        std::lock_guard<std::mutex> l(mu_);
        if (auto it = chars_.find(key); it != chars_.end()) return it->second;
        if (chars_.size() > 4096) chars_.clear();
        if (sk_sp<SkTypeface> em = matchColorEmoji(ch, var)) return chars_[key] = em;
        return chars_[key] = in_->fallback(r);
    }
    sk_sp<SkTypeface> onMakeFromData(sk_sp<SkData> d, int i) const override { return in_->makeFromData(std::move(d), i); }
    sk_sp<SkTypeface> onMakeFromStreamIndex(std::unique_ptr<SkStreamAsset> s, int i) const override {
        return in_->makeFromStream(std::move(s), i);
    }
    sk_sp<SkTypeface> onMakeFromStreamArgs(std::unique_ptr<SkStreamAsset> s, const SkFontArguments &a) const override {
        return in_->makeFromStream(std::move(s), a);
    }
    sk_sp<SkTypeface> onMakeFromFile(const char path[], int i) const override { return in_->makeFromFile(path, i); }
    sk_sp<SkTypeface> onLegacyMakeTypeface(const char family[], SkFontStyle style) const override {
        return in_->legacyMakeTypeface(family, style);
    }

private:
    sk_sp<SkTypeface> matchColorEmoji(SkUnichar ch, SkUnichar variation) const {
        if (!prefersColorEmoji(ch, variation)) return nullptr;
        if (!emojiTried_) {
            emojiTried_ = true;
            emojiFace_ = in_->matchFamilyStyle("Noto Color Emoji", SkFontStyle::Normal());
            if (!emojiFace_) emojiFace_ = in_->matchFamilyStyle("emoji", SkFontStyle::Normal());
        }
        return emojiFace_ && emojiFace_->unicharToGlyph(ch) != 0 ? emojiFace_ : nullptr;
    }

    sk_sp<SkFontMgr> in_;
    mutable std::mutex mu_;
    mutable bool emojiTried_ = false;
    mutable sk_sp<SkTypeface> emojiFace_;
    mutable std::unordered_map<std::string, sk_sp<SkTypeface>> chars_;
};
}  // namespace

sk_sp<SkFontMgr> fallbackCached(sk_sp<SkFontMgr> inner) { return sk_make_sp<FallbackCache>(std::move(inner)); }

}  // namespace stillwater::ui
