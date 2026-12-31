// What the screen reader says of the lock (docs/speech.md, "The lock and the password cards"). Words only, made of what is on the screen:
// what is typed isn't even here, nor how much of it; only whether there is anything.
#pragma once

#include <string>

namespace lockwords {

struct Scene {
    bool on = false;       // it can be heard: locked, the reader on, we are on screen, not on the way out
    std::string title, time, date, hint;  // hint: the line under the field, "Caps Lock is on · Tab for PIN"
    bool asks = true;      // a password or a PIN; else Enter is enough
    bool pin = false;
    int pinLength = 0;     // 0: not known
    bool empty = true;     // nothing typed
    bool shown = false;    // the eye shows it
    bool caps = false;
    std::string finger;    // what the reader wants done, while it scans
    std::string message;   // checking, or what was wrong
    int tries = 0;         // counts: the same message again is news
    bool past = false;     // the password was right; the list of apps is up
    std::string menu, row, armed;  // an open menu, the entry the keys are on, that it wants Enter again
    int asked = 0;         // counts: all of it again, please
};

struct Say {
    std::string words;   // "": nothing
    bool after = false;  // once what is being said is over
};

class Words {
public:
    Say look(const Scene &s);

private:
    Scene was_;
    bool fingerTold_ = false;
};

}  // namespace lockwords
