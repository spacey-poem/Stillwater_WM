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

// The shaper's font manager: fontconfig's, with its fallback answers kept. A character the UI font
// lacks (a ★ in "2026 · ★ 7.7", CJK in a title) sends every new string it is in to fontconfig's
// fallback search, about a millisecond each (240 times the shaping itself); a list of new rows
// then cost tens of milliseconds a frame. Kept per character, family, style and languages: each
// is searched once. Everything else goes straight to fontconfig's manager.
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
        return chars_[key] = in_->matchFamilyStyleCharacter(family, style, bcp47, n, ch);
    }
    sk_sp<SkTypeface> onMatch(const Request &r) const override { return in_->match(r); }
    sk_sp<SkTypeface> onFallback(const Request &r) const override {
        if (r.cmapEntries.empty() || !r.model.empty()) return in_->fallback(r);
        std::string key = "r|" + std::to_string(r.cmapEntries[0].character) + ',' + std::to_string(r.cmapEntries[0].variation) +
                          '|' + (r.familyName ? r.familyName : "") + '|' + std::to_string(r.syntheticBold.value_or(false)) +
                          std::to_string(r.syntheticOblique.value_or(false));
        for (const char *b : r.bcp47) key += std::string("|") + (b ? b : "");
        std::lock_guard<std::mutex> l(mu_);
        if (auto it = chars_.find(key); it != chars_.end()) return it->second;
        if (chars_.size() > 4096) chars_.clear();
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
    sk_sp<SkFontMgr> in_;
    mutable std::mutex mu_;
    mutable std::unordered_map<std::string, sk_sp<SkTypeface>> chars_;
};
}  // namespace

sk_sp<SkFontMgr> fallbackCached(sk_sp<SkFontMgr> inner) { return sk_make_sp<FallbackCache>(std::move(inner)); }

}  // namespace stillwater::ui
