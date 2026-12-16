#include "util/i18n.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace i18n = stillwater::i18n;

static int g_failed = 0;
#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg));              \
            g_failed++;                                                            \
        }                                                                          \
    } while (0)

int main() {
    i18n::Catalog &cat = i18n::globalCatalog();
    cat.clear();

    // Default fallback behavior (built-in English)
    CHECK(i18n::activeLocale() == "default", "initial locale should be default");
    CHECK(!i18n::activeRtl(), "default direction should be ltr");
    CHECK(i18n::tr("missing.key", "Hello") == "Hello", "fallback singular");
    CHECK(i18n::trn("missing.cnt", "{n} item", "{n} items", 1) == "1 item", "fallback plural n=1");
    CHECK(i18n::trn("missing.cnt", "{n} item", "{n} items", 3) == "3 items", "fallback plural n=3");

    // French: 0 and 1 are "one"
    const uint64_t g0 = i18n::catalogGeneration();
    CHECK(cat.loadJson(R"({
        "locale": "fr_FR",
        "direction": "ltr",
        "messages": {
            "settings.title": { "other": "Paramètres" },
            "shortcut": "Raccourci",
            "sources": { "one": "{n} source active", "other": "{n} sources actives" }
        }
    })"),
          "load French catalog");
    CHECK(i18n::catalogGeneration() > g0, "generation bumps on load");
    CHECK(cat.size() == 3, "3 messages parsed");
    CHECK(i18n::tr("settings.title", "Settings") == "Paramètres", "French tr");
    CHECK(i18n::tr("shortcut", "Shortcut") == "Raccourci", "shorthand string message");
    CHECK(i18n::tr("unknown.key", "Fallback") == "Fallback", "missing key uses fallback");
    CHECK(i18n::trn("sources", "{n} source", "{n} sources", 0) == "0 source active", "French n=0 is one");
    CHECK(i18n::trn("sources", "{n} source", "{n} sources", 1) == "1 source active", "French n=1 is one");
    CHECK(i18n::trn("sources", "{n} source", "{n} sources", 2) == "2 sources actives", "French n=2 is other");

    // Russian: one (1, 21), few (2..4, 22), many (0, 5..20)
    CHECK(cat.loadJson(R"({
        "locale": "ru_RU",
        "direction": "ltr",
        "messages": {
            "files": { "one": "{n} файл", "few": "{n} файла", "many": "{n} файлов", "other": "{n} файла" }
        }
    })"),
          "load Russian catalog");
    CHECK(i18n::trn("files", "{n} file", "{n} files", 1) == "1 файл", "ru 1 -> one");
    CHECK(i18n::trn("files", "{n} file", "{n} files", 21) == "21 файл", "ru 21 -> one");
    CHECK(i18n::trn("files", "{n} file", "{n} files", 3) == "3 файла", "ru 3 -> few");
    CHECK(i18n::trn("files", "{n} file", "{n} files", 5) == "5 файлов", "ru 5 -> many");
    CHECK(i18n::trn("files", "{n} file", "{n} files", 11) == "11 файлов", "ru 11 -> many");

    // Arabic: 6 plural forms + RTL direction + script detection
    CHECK(cat.loadJson(R"({
        "locale": "ar_EG",
        "direction": "rtl",
        "messages": {
            "windows": {
                "zero": "لا نوافذ",
                "one": "نافذة واحدة",
                "two": "نافذتان",
                "few": "{n} نوافذ",
                "many": "{n} نافذة",
                "other": "{n} نافذة أخرى"
            }
        }
    })"),
          "load Arabic catalog");
    CHECK(i18n::activeRtl(), "ar_EG should set activeRtl()");
    CHECK(i18n::trn("windows", "", "", 0) == "لا نوافذ", "ar 0 -> zero");
    CHECK(i18n::trn("windows", "", "", 2) == "نافذتان", "ar 2 -> two");
    CHECK(i18n::trn("windows", "", "", 5) == "5 نوافذ", "ar 5 -> few");
    CHECK(i18n::trn("windows", "", "", 15) == "15 نافذة", "ar 15 -> many");
    CHECK(i18n::trn("windows", "", "", 100) == "100 نافذة أخرى", "ar 100 -> other");

    CHECK(i18n::containsRtlScript("مرحبا بالعالم"), "Arabic detected as RTL");
    CHECK(i18n::containsRtlScript("Hello שָׁלוֹם"), "Mixed Hebrew detected as RTL");
    CHECK(!i18n::containsRtlScript("Hello 日本語!"), "Latin + CJK not RTL");

    cat.clear();
    CHECK(i18n::activeLocale() == "default" && !i18n::activeRtl(), "clear restores default");

    if (g_failed == 0) std::printf("i18n_test: all checks passed\n");
    return g_failed ? 1 : 0;
}
