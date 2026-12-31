// What the screen reader says of a control and of the caret's place. No bus here: tests/speech_test.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace stillwater::speech {

struct Node {
    std::string name, role, description;  // the role as AT-SPI has it: "push button", "check box"
    std::string text;                     // of a field or a value; never read for a password's
    uint32_t state = 0;                   // svc::atspi::k...
};

// "Save, button". "" if there is nothing worth saying.
std::string describe(const Node &n);
// Only what changed of the control in hand: "checked", "expanded", "40 percent".
std::string changed(const Node &before, const Node &now);
// A letter as it is said by itself: "space", "a", "capital B", "full stop".
std::string letter(std::string_view utf8);
// The caret went from `from` to `to`: by a letter (that one is said), or further (the line).
enum class Step { None, Letter, Line };
Step caretStep(int from, int to);

}  // namespace stillwater::speech
