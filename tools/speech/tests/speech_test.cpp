#include "listen.hpp"
#include "reader_rules.hpp"
#include "services/atspi_rules.hpp"

#include <cmath>
#include <cstdio>

using namespace stillwater::speech;
namespace at = stillwater::svc::atspi;
static int bad = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++bad, std::printf("FAIL %d: %s\n", __LINE__, #x)))

static void tone(Listen &l, double secs, double loud) {
    static double at = 0;
    static unsigned r = 1;
    std::vector<int16_t> s(size_t(secs * Listen::kRate));
    for (int16_t &v : s) r = r * 1103515245 + 12345, v = int16_t(loud * std::sin(at += 0.09) + double(r >> 16 & 63) - 32);
    for (size_t i = 0; i < s.size(); i += 777) l.feed(s.data() + i, std::min<size_t>(777, s.size() - i));
}

int main() {
    constexpr uint32_t ok = at::kSensitive | at::kEnabled;
    CHECK(describe({"Save", "push button", "", "", ok}) == "Save, button");
    CHECK(describe({"Wrap", "check box", "Long lines", "", ok | at::kChecked}) == "Wrap, check box, checked, Long lines");
    CHECK(describe({"Save", "push button", "", "", at::kVisible}) == "Save, button, unavailable");
    CHECK(describe({"Volume", "slider", "", "40 percent", ok}) == "Volume, slider, 40 percent");
    CHECK(describe({"Code", "password text", "", "hunter2", ok}).find("hunter2") == std::string::npos);
    CHECK(describe({"", "panel", "", "", ok}).empty());
    CHECK(changed({"W", "check box", "", "", ok}, {"W", "check box", "", "", ok | at::kChecked}) == "checked");
    CHECK(changed({"V", "slider", "", "40 percent", ok}, {"V", "slider", "", "41 percent", ok}) == "41 percent");
    CHECK(changed({"P", "password text", "", "a", ok}, {"P", "password text", "", "ab", ok}).empty());
    CHECK(letter("B") == "capital B" && letter(" ") == "space" && letter("") == "new line" && letter("\xc3\xa9") == "\xc3\xa9");
    CHECK(caretStep(4, 5) == Step::Letter && caretStep(4, 3) == Step::Letter && caretStep(4, 40) == Step::Line && caretStep(-1, 1) == Step::Line && caretStep(3, 3) == Step::None);

    Listen l;
    std::vector<int16_t> s;
    tone(l, 1, 0), CHECK(!l.take(s) && !l.hearing());
    tone(l, 1.5, 4000), CHECK(l.hearing() && !l.take(s));
    tone(l, 1, 0), CHECK(l.take(s) && !l.hearing());
    CHECK(s.size() > size_t(Listen::kRate) * 3 / 2 && s.size() < size_t(Listen::kRate) * 27 / 10);
    tone(l, 0.06, 8000), tone(l, 1.2, 0), CHECK(!l.take(s));  // a click
    tone(l, 40, 3000), CHECK(l.take(s) && s.size() <= size_t(Listen::kRate) * 28 + 320);
    tone(l, 1, 3000), l.finish(), CHECK(l.take(s));
    const std::string w = wav({1, -1});
    CHECK(w.size() == 48 && w.compare(0, 4, "RIFF") == 0 && w.substr(44) == std::string("\x01\x00\xff\xff", 4));
    CHECK(words("\n [BLANK_AUDIO]\n") == "" && words(" The ferry\n leaves. (music) *sighs*\n") == "The ferry leaves." && words("a\x1b\tb") == "a b");
    std::puts(bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
