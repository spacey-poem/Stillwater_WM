// A person's own words, one folder for each language, for myshell-autocorrect and Settings > IME:
//
//   <data home>/MyShell/autocorrect/lang/<en, de, ...>/   (0700)
//     words.txt          their words, a line each
//     shared.txt         there only while they are shared with GTK apps: which words we put on those apps' lists
//     removed-words.txt, reviews.tsv                      Settings' (ime_store.hpp)
//     learning.tsv, suggestions.tsv, decisions.txt        the daemon's learning (tools/autocorrect/learn.h)
//
// Private unless the person shares them: GTK apps' lists are Enchant's (<config home>/enchant/<locale>.dic), which
// any app that checks spelling reads and adds to. Shared, both lists count and what is added here goes there too; no
// longer shared, what we put there is taken out again and what the apps had added is kept here.
//
// The language is the locale's first part: en_US and en_GB are one. English's folder starts with what there was
// before each language had its own: Enchant's English lists (copied, they stay as they are) and the learning files.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::plugins {

// "en" for "en_US" or "en-GB"; "und" for what isn't a locale (it comes from a pack, and names a folder).
std::string wordLanguage(std::string_view locale);

class PersonalWords {
public:
    // Opens the language's folder, making it (and English's first contents) when there is none.
    bool open(std::string_view locale);
    const std::string &language() const { return lang_; }
    const std::string &dir() const { return dir_; }

    // Every list that counts now: ours, and the GTK apps' when shared.
    std::vector<std::string> lists() const;
    std::vector<std::string> words() const;  // of those lists, each once
    // Changes when any of those lists does.
    std::string stamp() const;

    bool add(const std::vector<std::string> &words, std::string &error);
    bool remove(const std::string &word, std::string &error);  // from every list that counts

    bool shared() const;
    bool share(bool on, std::string &error);
    // While they are private: words of theirs the GTK apps' lists have too (from before, or added there), and taking
    // those out of the lists.
    size_t alsoInApps() const;
    bool takeOutOfApps(std::string &error);

    // The languages that have a folder.
    static std::vector<std::string> languages();

private:
    std::vector<std::string> appLists() const;
    bool migrate(const std::string &root) const;
    std::string lang_, locale_, dir_;
};

}  // namespace stillwater::plugins
