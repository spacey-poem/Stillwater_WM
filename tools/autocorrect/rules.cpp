#include "rules.h"

#include "util/json.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using JV = stillwater::json::Value;

constexpr size_t kMaxFile = 256 * 1024, kMaxDictionaries = 4;

struct Rules {
    bool plainLetters = false, elisions = true, capitalizedAny = false, split = false;
    std::vector<std::string> lists[RULE_LISTS], dictionaries, plurals;
    std::vector<const char *> pluralPtrs{nullptr}, dictionaryPtrs;
};
Rules g_rules;

std::vector<std::string> strings(const JV *v) {
    std::vector<std::string> out;
    if (v && v->isArray())
        for (const JV &e : v->a)
            if (e.kind == JV::String && !e.s.empty() && e.s.size() < 64) out.push_back(e.s);
    return out;
}

// A dictionary's name goes into a path.
bool plainName(const std::string &s) {
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x80 && (std::isalnum(c) || c == '_' || c == '-'); });
}

}  // namespace

bool rulesLoad(const char *path) {
    g_rules = Rules{};
    if (!path || !*path) return true;
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}};
    const JV root = in && text.size() <= kMaxFile ? stillwater::json::parse(text) : JV{};
    if (!root.isObject()) {
        std::fprintf(stderr, "[autocorrect] can't read rules %s — going without\n", path);
        return false;
    }
    Rules &r = g_rules;
    r.plainLetters = root.str("letters") == "ascii";
    const JV *el = root.get("elisions");
    r.elisions = el && el->kind == JV::Bool ? el->b : !r.plainLetters;
    r.capitalizedAny = root.str("capitalized") == "any";
    r.lists[RULE_ABBREVIATIONS] = strings(root.get("abbreviations"));
    for (std::string &d : strings(root.get("dictionaries")))
        if (plainName(d) && r.dictionaries.size() < kMaxDictionaries) r.dictionaries.push_back(std::move(d));
    r.plurals = strings(root.get("plurals"));
    r.pluralPtrs.clear();
    for (const std::string &p : r.plurals) r.pluralPtrs.push_back(p.c_str());
    r.pluralPtrs.push_back(nullptr);
    if (const JV *s = root.get("split"); s && s->isObject()) {
        r.split = true;
        r.lists[RULE_SPLIT_SHORT] = strings(s->get("short"));
        r.lists[RULE_SPLIT_PREFIXES] = strings(s->get("prefixes"));
        r.lists[RULE_SPLIT_SUFFIXES] = strings(s->get("suffixes"));
        r.lists[RULE_SPLIT_HEADS] = strings(s->get("heads"));
        r.lists[RULE_SPLIT_FUNCTION] = strings(s->get("function"));
    }
    for (auto &l : r.lists) std::sort(l.begin(), l.end());
    return true;
}

bool rulesPlainLetters(void) { return g_rules.plainLetters; }
bool rulesElisions(void) { return g_rules.elisions; }
bool rulesCorrectCapitalized(void) { return g_rules.capitalizedAny; }
bool rulesSplit(void) { return g_rules.split; }

bool rulesHas(RuleList list, const char *word) {
    const auto &l = g_rules.lists[list];
    return std::binary_search(l.begin(), l.end(), word, [](const auto &a, const auto &b) { return std::string_view(a) < std::string_view(b); });
}

const char *const *rulesDictionaries(const char *locale) {
    static std::string own;
    Rules &r = g_rules;
    r.dictionaryPtrs.clear();
    for (const std::string &d : r.dictionaries) r.dictionaryPtrs.push_back(d.c_str());
    if (r.dictionaryPtrs.empty()) {
        own = locale ? locale : "";
        std::replace(own.begin(), own.end(), '-', '_');
        if (!own.empty() && plainName(own)) r.dictionaryPtrs.push_back(own.c_str());
    }
    r.dictionaryPtrs.push_back(nullptr);
    return r.dictionaryPtrs.data();
}

const char *const *rulesPlurals(void) { return g_rules.pluralPtrs.data(); }
