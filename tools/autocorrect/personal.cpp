#include "personal.h"

#include "plugins/personal_words.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {
stillwater::plugins::PersonalWords g_words;
bool g_open = false;
std::string g_stamp;
std::vector<std::string> g_lists;
std::vector<const char *> g_ptrs{nullptr};
}  // namespace

bool personalOpen(const char *locale) {
    g_open = g_words.open(locale);
    if (!g_open) std::fprintf(stderr, "[autocorrect] can't make %s: no personal words\n", g_words.dir().c_str());
    personalTake();
    return g_open;
}

const char *personalDir(void) { return g_open ? g_words.dir().c_str() : ""; }
const char *const *personalLists(void) { return g_ptrs.data(); }

void personalTake(void) {
    g_lists = g_open ? g_words.lists() : std::vector<std::string>{};
    g_stamp = g_open ? g_words.stamp() : std::string();
    g_ptrs.clear();
    for (const std::string &l : g_lists) g_ptrs.push_back(l.c_str());
    g_ptrs.push_back(nullptr);
}

bool personalChanged(void) { return g_open && g_words.stamp() != g_stamp; }

bool personalAdd(const char *word) {
    std::string error;
    if (g_open && g_words.add({word}, error)) return true;
    std::fprintf(stderr, "[autocorrect] a word couldn't be added: %s\n", error.c_str());
    return false;
}
