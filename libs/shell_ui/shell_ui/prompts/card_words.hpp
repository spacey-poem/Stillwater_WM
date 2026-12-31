#pragma once

#include <cstdint>
#include <string>

namespace stillwater::ui {

// Sentence after sentence: "Delete it? It can't be undone. Enter: Delete".
inline void addSentence(std::string &to, const std::string &s) {
    if (s.empty()) return;
    if (!to.empty()) to += to.back() == '.' || to.back() == '?' || to.back() == '!' ? " " : ". ";
    to += s;
}

// A card in words, for the screen reader (parts/shell_words.*). Never what is typed into it, nor how much.
struct CardWords {
    std::string what;     // what it says; told again when it changes
    std::string once;     // told only as it comes: what counts down, what Enter does
    std::string at;       // what the keys are on: a field, an entry of a list
    std::string note;     // what went wrong, or how far it is
    uint32_t again = 0;   // counts: the same note is news
};

}  // namespace stillwater::ui
