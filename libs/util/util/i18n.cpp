#include "util/i18n.hpp"

#include "util/json.hpp"
#include "util/utf8.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace stillwater::i18n {

namespace {

std::string primaryLang(std::string_view locale) {
    std::string out;
    for (char c : locale) {
        if (c == '_' || c == '-' || c == '.' || c == '@') break;
        out.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

bool isRtlCodePoint(char32_t cp) {
    return (cp >= 0x0590 && cp <= 0x08FF) ||   // Hebrew, Arabic, Syriac, Thaana, NKo, Samaritan, Mandaic
           (cp >= 0xFB1D && cp <= 0xFDFF) ||   // Hebrew/Arabic Presentation Forms-A
           (cp >= 0xFE70 && cp <= 0xFEFC) ||   // Arabic Presentation Forms-B
           (cp >= 0x10800 && cp <= 0x10FFF) || // Historical RTL scripts
           (cp >= 0x1E800 && cp <= 0x1EFFF) || // Mende Kikakui, Adlam
           cp == 0x200F || cp == 0x202B || cp == 0x202E || cp == 0x2067;
}

}  // namespace

const char *pluralKey(Plural p) {
    switch (p) {
    case Plural::Zero: return "zero";
    case Plural::One: return "one";
    case Plural::Two: return "two";
    case Plural::Few: return "few";
    case Plural::Many: return "many";
    case Plural::Other: return "other";
    }
    return "other";
}

Plural pluralCategory(std::string_view locale, int64_t n) {
    const uint64_t absN = n < 0 ? uint64_t(-(n + 1)) + 1u : uint64_t(n);
    const std::string lang = primaryLang(locale);

    // No grammatical plural distinction.
    if (lang == "ja" || lang == "zh" || lang == "ko" || lang == "vi" || lang == "th" || lang == "id" ||
        lang == "ms" || lang == "lo" || lang == "my" || lang == "km") {
        return Plural::Other;
    }

    // French / Brazilian Portuguese: 0 and 1 use "one".
    if (lang == "fr" || lang == "pt" || lang == "hi" || lang == "fa" || lang == "bn") {
        return absN <= 1 ? Plural::One : Plural::Other;
    }

    // Arabic: full 6-category CLDR cardinal rule.
    if (lang == "ar") {
        if (absN == 0) return Plural::Zero;
        if (absN == 1) return Plural::One;
        if (absN == 2) return Plural::Two;
        const uint64_t m100 = absN % 100;
        if (m100 >= 3 && m100 <= 10) return Plural::Few;
        if (m100 >= 11 && m100 <= 99) return Plural::Many;
        return Plural::Other;
    }

    // Hebrew: one / two / other (and many for multiples of 10 > 10 when applicable, simplified to CLDR common).
    if (lang == "he" || lang == "iw") {
        if (absN == 1) return Plural::One;
        if (absN == 2) return Plural::Two;
        return Plural::Other;
    }

    // East Slavic (ru, uk, be, sr, hr, bs): one / few / many.
    if (lang == "ru" || lang == "uk" || lang == "be" || lang == "sr" || lang == "hr" || lang == "bs") {
        const uint64_t m10 = absN % 10, m100 = absN % 100;
        if (m10 == 1 && m100 != 11) return Plural::One;
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return Plural::Few;
        return Plural::Many;
    }

    // Polish.
    if (lang == "pl") {
        const uint64_t m10 = absN % 10, m100 = absN % 100;
        if (absN == 1) return Plural::One;
        if (m10 >= 2 && m10 <= 4 && (m100 < 12 || m100 > 14)) return Plural::Few;
        return Plural::Many;
    }

    // Czech / Slovak.
    if (lang == "cs" || lang == "sk") {
        if (absN == 1) return Plural::One;
        if (absN >= 2 && absN <= 4) return Plural::Few;
        return Plural::Other;
    }

    // Germanic, Romance (es, it, ca, ro), etc. + "default".
    return absN == 1 ? Plural::One : Plural::Other;
}

bool containsRtlScript(std::string_view utf8) {
    for (char32_t cp : utf8::decode(utf8)) {
        if (isRtlCodePoint(cp)) return true;
    }
    return false;
}

std::string formatCount(std::string_view pattern, int64_t n) {
    const std::string num = std::to_string(n);
    std::string out;
    out.reserve(pattern.size() + 8);
    for (size_t i = 0; i < pattern.size();) {
        if (i + 2 < pattern.size() && pattern[i] == '{' && pattern[i + 1] == 'n' && pattern[i + 2] == '}') {
            out += num;
            i += 3;
        } else {
            out.push_back(pattern[i++]);
        }
    }
    return out;
}

bool Catalog::loadJson(std::string_view jsonText) {
    const json::Value root = json::parse(jsonText);
    if (!root.isObject()) return false;

    std::string loc = root.str("locale", "default");
    if (loc.empty() || loc.size() > 160) loc = "default";
    std::string dir = root.str("direction", "ltr");
    if (dir != "rtl") dir = "ltr";

    std::unordered_map<std::string, MessageEntry> parsed;
    if (const json::Value *msgs = root.get("messages"); msgs && msgs->isObject()) {
        for (const auto &[key, val] : msgs->o) {
            if (key.empty() || key.size() > 256) continue;
            MessageEntry entry;
            if (val.kind == json::Value::String) {
                entry.forms[size_t(Plural::Other)] = val.s;
                entry.hasForm[size_t(Plural::Other)] = true;
            } else if (val.isObject()) {
                for (int p = 0; p < 6; ++p) {
                    const char *pk = pluralKey(Plural(p));
                    if (const json::Value *fv = val.get(pk); fv && fv->kind == json::Value::String) {
                        entry.forms[p] = fv->s;
                        entry.hasForm[p] = true;
                    }
                }
            } else {
                continue;
            }
            bool any = false;
            for (bool h : entry.hasForm) any |= h;
            if (any) parsed.emplace(key, std::move(entry));
        }
    }

    std::lock_guard<std::mutex> lk(mu_);
    locale_ = std::move(loc);
    direction_ = std::move(dir);
    messages_ = std::move(parsed);
    fonts_.clear();
    ++generation_;
    return true;
}

bool Catalog::loadFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    return loadJson(ss.str());
}

void Catalog::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    locale_ = "default";
    direction_ = "ltr";
    messages_.clear();
    fonts_.clear();
    ++generation_;
}

std::vector<std::string> Catalog::fonts() const {
    std::lock_guard<std::mutex> lk(mu_);
    return fonts_;
}

void Catalog::setFonts(std::vector<std::string> paths) {
    std::lock_guard<std::mutex> lk(mu_);
    if (fonts_ == paths) return;
    fonts_ = std::move(paths);
    ++generation_;
}

std::string Catalog::locale() const {
    std::lock_guard<std::mutex> lk(mu_);
    return locale_;
}

std::string Catalog::direction() const {
    std::lock_guard<std::mutex> lk(mu_);
    return direction_;
}

bool Catalog::isRtl() const {
    std::lock_guard<std::mutex> lk(mu_);
    return direction_ == "rtl";
}

size_t Catalog::size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return messages_.size();
}

uint64_t Catalog::generation() const {
    std::lock_guard<std::mutex> lk(mu_);
    return generation_;
}

std::string Catalog::tr(std::string_view key, std::string_view fallback) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (!messages_.empty()) {
        if (auto it = messages_.find(std::string(key)); it != messages_.end()) {
            const auto &e = it->second;
            if (e.hasForm[size_t(Plural::Other)]) return e.forms[size_t(Plural::Other)];
            if (e.hasForm[size_t(Plural::One)]) return e.forms[size_t(Plural::One)];
            for (int p = 0; p < 6; ++p)
                if (e.hasForm[p]) return e.forms[p];
        }
    }
    return std::string(fallback);
}

std::string Catalog::trn(std::string_view key, std::string_view singularFallback, std::string_view pluralFallback,
                         int64_t n) const {
    std::lock_guard<std::mutex> lk(mu_);
    const Plural cat = pluralCategory(locale_, n);
    if (!messages_.empty()) {
        if (auto it = messages_.find(std::string(key)); it != messages_.end()) {
            const auto &e = it->second;
            if (e.hasForm[size_t(cat)]) return formatCount(e.forms[size_t(cat)], n);
            if (cat == Plural::Zero && e.hasForm[size_t(Plural::Other)]) return formatCount(e.forms[size_t(Plural::Other)], n);
            if (e.hasForm[size_t(Plural::Other)]) return formatCount(e.forms[size_t(Plural::Other)], n);
            if (e.hasForm[size_t(Plural::One)]) return formatCount(e.forms[size_t(Plural::One)], n);
            for (int p = 0; p < 6; ++p)
                if (e.hasForm[p]) return formatCount(e.forms[p], n);
        }
    }
    return formatCount(n == 1 ? singularFallback : pluralFallback, n);
}

Catalog &globalCatalog() {
    static Catalog c;
    return c;
}

}  // namespace stillwater::i18n
