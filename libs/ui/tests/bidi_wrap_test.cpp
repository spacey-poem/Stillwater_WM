#include "ui/skia_gpu.hpp"
#include "util/i18n.hpp"

#include <cstdio>
#include <string>

static int g_failed = 0;
#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg));              \
            g_failed++;                                                            \
        }                                                                          \
    } while (0)

int main() {
    stillwater::ui::GpuEnv env{[](const char *) -> void * { return nullptr; },
                               [](int, const std::string &) {}};
    stillwater::ui::Gpu gpu(env);
    SkFont font(gpu.ui(400), 14.f);

    // 1. Standard English wrapping
    const auto en = gpu.wrap("Stillwater language packs and input sources", font, 140.f, 0);
    CHECK(en.size() >= 2, "English sentence should wrap into multiple lines");
    CHECK(en[0].find('\n') == std::string::npos, "no stray newlines");

    // 2. Unspaced CJK wrapping via ICU break iterator
    const auto jp = gpu.wrap("日本語の長い文章を折り返して表示します。", font, 110.f, 0);
    CHECK(jp.size() >= 2, "Unspaced Japanese sentence should wrap into >= 2 lines via ICU kLines");

    // 3. Capped lines with ellipsis
    const auto capped = gpu.wrap("one two three four five six seven eight nine ten", font, 100.f, 2);
    CHECK(capped.size() == 2, "maxLines == 2 caps line count");
    CHECK(capped.back().find("\u2026") != std::string::npos, "last wrapped line is elided when truncated");

    // 4. BiDi / RTL shaping and cache invalidation on locale switch
    const auto latinShaped = gpu.shapeText("Settings", font);
    CHECK(latinShaped.blob != nullptr && latinShaped.advance > 0.f, "Latin shaped");

    stillwater::i18n::globalCatalog().loadJson(R"({"locale":"ar_SA","direction":"rtl","messages":{"k":"إعدادات"}})");
    const auto mixedBidi = gpu.shapeText("Stillwater إعدادات العربية", font);
    CHECK(mixedBidi.blob != nullptr && mixedBidi.advance > 0.f, "Mixed BiDi text shaped under RTL catalog");

    const auto rtlWrap = gpu.wrap("إعدادات اللغة ولوحة المفاتيح والإدخال", font, 120.f, 0);
    CHECK(rtlWrap.size() >= 2, "Arabic RTL text wraps into multiple lines");

    // 5. Bundled .swlang custom font registration & cleanup lifecycle
    const std::string ttfPath = std::string(SW_REPO_FONT_DIR) + "/MaterialSymbolsRounded.ttf";
    const uint64_t genBefore = stillwater::i18n::catalogGeneration();
    stillwater::i18n::globalCatalog().setFonts({ttfPath});
    CHECK(stillwater::i18n::catalogGeneration() > genBefore, "setFonts bumps catalog generation");
    CHECK(stillwater::i18n::activeFonts().size() == 1 && stillwater::i18n::activeFonts()[0] == ttfPath,
          "activeFonts reflects custom font list");
    CHECK(gpu.hasFamily("Material Symbols Rounded"), "Gpu FontConfig registers custom .ttf font");
    CHECK(gpu.face("Material Symbols Rounded", SkFontStyle::Normal()) != nullptr, "face resolves registered family");

    stillwater::i18n::globalCatalog().clear();
    CHECK(stillwater::i18n::activeFonts().empty(), "Catalog::clear resets custom fonts");
    CHECK(gpu.shapeText("Stillwater", font).blob != nullptr, "Latin text shapes cleanly after clearing custom fonts");

    if (g_failed == 0) std::printf("bidi_wrap_test: all checks passed\n");
    return g_failed ? 1 : 0;
}
