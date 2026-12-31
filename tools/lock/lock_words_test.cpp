#include "lock_words.hpp"

#include <cstdio>

static int failed = 0;
static void is(int line, const std::string &got, const std::string &want) {
    if (got != want) std::printf("FAIL %d: \"%s\", not \"%s\"\n", line, got.c_str(), want.c_str()), ++failed;
}
#define IS(a, b) is(__LINE__, a, b)

int main() {
    lockwords::Words w;
    lockwords::Scene s;
    s.title = "Locked", s.time = "14:05", s.date = "Tuesday, 29 December";
    const auto now = [&] { return w.look(s).words; };
    IS(now(), "");  // nobody listens
    s.on = true;
    IS(now(), "Locked. 14:05, Tuesday, 29 December. Password");
    s.time = "14:06";
    IS(now(), "");
    s.finger = "Touch the fingerprint reader";
    const auto f = w.look(s);
    IS(f.words, "Touch the fingerprint reader");
    IS(f.after ? "after" : "now", "after");
    s.finger.clear(), now(), s.finger = "Touch the fingerprint reader";
    IS(now(), "");  // it scans again: told once
    s.empty = false;
    IS(now(), "");
    s.shown = true;
    IS(now(), "What you typed is shown on the screen");
    s.shown = false;
    IS(now(), "Hidden again");
    s.caps = true;
    IS(now(), "Caps Lock is on");
    s.message = "Verifying\xe2\x80\xa6";
    IS(now(), "Verifying");
    s.message = "Incorrect password \xe2\x80\x94 try again", s.empty = true, ++s.tries;
    IS(now(), "Incorrect password. try again");
    ++s.tries;
    IS(now(), "Incorrect password. try again");
    s.message.clear();
    IS(now(), "");
    s.empty = false, now(), s.empty = true;
    IS(now(), "Empty");
    s.pin = true, s.pinLength = 4;
    IS(now(), "PIN, 4 digits");
    s.pin = false, now();
    s.menu = "Power menu";
    IS(now(), "Power menu. Down for the first entry, Escape closes it");
    s.row = "Restart, 3 of 4";
    IS(now(), "Restart, 3 of 4");
    s.armed = "Press Enter again to restart";
    IS(now(), "Press Enter again to restart");
    s.armed.clear();
    IS(now(), "");
    s.menu.clear(), s.row.clear();
    IS(now(), "Closed. Password");
    s.title = "Switch to Mira \xc2\xb7 Enter", s.asks = false;
    IS(now(), "Switch to Mira. Enter. Press Enter");
    s.asks = true, s.title = "Locked", now();
    s.hint = "Caps Lock is on \xc2\xb7 Tab for PIN", ++s.asked;
    IS(now(), "Locked. 14:06, Tuesday, 29 December. Password. Caps Lock is on. Tab for PIN");
    s.past = true;
    IS(now(), "The password was right. Enter opens the desktop, Escape locks again");
    s.on = false;
    IS(now(), "");
    std::puts(failed ? "failed" : "ok");
    return failed != 0;
}
