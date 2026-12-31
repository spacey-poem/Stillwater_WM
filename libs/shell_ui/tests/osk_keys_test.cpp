#include "shell_ui/prompts/osk_keys.hpp"

#include <cstdio>

using namespace stillwater::ui::osk;

static int fails = 0;
#define CHECK(c) do { if (!(c)) ++fails, std::printf("FAIL line %d: %s\n", __LINE__, #c); } while (0)

static const char *kUs = "caps 0\n2 49 33 0 0\n3 50 64 0 0\n12 45 95 0 0\n16 113 81 0 0\n30 97 65 0 0\n39 59 58 0 0\n43 92 124 0 0\n86 60 62 124 166\n";
static const char *kDe = "caps 0\n2 49 33 185 161\n3 50 34 178 8539\n16 113 81 64 937\n18 101 69 8364 8364\n12 223 63 92 191\n30 97 65 230 198\n40 228 196 94 0\n86 60 62 124 0\n";

struct Rig {
    Keys k;
    uint64_t t = 1000;
    std::string sent;
    int key(uint32_t code) const {
        for (size_t i = 0; i < k.all().size(); ++i)
            if (k.all()[i].code == code) return int(i);
        return -1;
    }
    void say(const std::vector<Out> &o) { for (const Out &e : o) sent += (e.down ? "+" : "-") + std::to_string(e.code) + " "; }
    void down(uint32_t f, uint32_t code) { say(k.press(f, key(code), t += 100)); }
    bool up(uint32_t f, bool cancel = false, bool *emoji = nullptr) {
        bool hide = false;
        say(k.release(f, t += 50, cancel, &hide, emoji));
        return hide;
    }
    void tap(uint32_t code) { down(9, code), up(9); }
    std::string took() { std::string s = sent; sent.clear(); return s; }
};

int main() {
    Rig r;
    CHECK(r.k.faces(kUs) && !r.k.faces(kUs));
    // Every row is as wide as the others, and nothing overlaps.
    for (int row = 0; row < 5; ++row) {
        float x = 0;
        for (const Key &k : r.k.all())
            if (int(k.y) == row) {
                CHECK(k.x == x);
                x += k.w;
            }
        CHECK(x == Keys::kUnits);
    }
    CHECK(r.key(86) < 0 && r.key(100) < 0);  // us: no AltGr, no key beside Shift
    CHECK(r.k.at(0.5f, 4.5f) == r.key(1) && r.k.at(-0.1f, 1) == -1 && r.k.at(3, 5) == -1);

    r.tap(30);
    CHECK(r.took() == "+30 -30 ");
    // Shift for the next key only, and what the keys say meanwhile.
    CHECK(r.k.face(size_t(r.key(30))).text == "a" && r.k.face(size_t(r.key(3))).corner == "@");
    r.tap(42);
    CHECK(r.took().empty() && r.k.mod(size_t(r.key(42))) == Keys::Mod::Next && r.k.face(size_t(r.key(30))).text == "A" && r.k.face(size_t(r.key(3))).text == "@");
    r.tap(30), r.tap(30);
    CHECK(r.took() == "+42 +30 -30 -42 +30 -30 ");
    // Twice: it stays, till tapped again.
    r.tap(42), r.tap(54);
    CHECK(r.k.mod(size_t(r.key(54))) == Keys::Mod::Locked);
    r.tap(30), r.tap(30), r.tap(42), r.tap(30);
    CHECK(r.took() == "+42 +30 -30 -42 +42 +30 -30 -42 +30 -30 ");
    // Tapped again later: only taken back.
    r.tap(42), r.t += 1000, r.tap(42), r.tap(30);
    CHECK(r.took() == "+30 -30 ");
    // Held with one finger, typed with another: Alt stays down between two Tabs.
    r.down(1, 56), r.tap(15), r.tap(15), r.up(1);
    CHECK(r.took() == "+56 +15 -15 +15 -15 -56 ");
    CHECK(r.k.mod(size_t(r.key(56))) == Keys::Mod::Off);
    // Several at once.
    r.tap(29), r.tap(42), r.tap(20);
    CHECK(r.took() == "+42 +29 +20 -20 -29 -42 ");
    // Super twice is Super.
    r.tap(125), r.tap(125);
    CHECK(r.took() == "+125 -125 ");
    // Two thumbs: the second key goes down before the first is up.
    r.down(1, 30), r.down(2, 16), r.up(1), r.up(2);
    CHECK(r.took() == "+30 +16 -30 -16 ");
    // Two fingers on one key.
    r.down(1, 30), r.down(2, 30), r.up(2), r.up(1);
    CHECK(r.took() == "+30 -30 ");
    // Fn: what went down goes up, though Fn is gone by then.
    r.down(1, kFn), r.down(2, 2), r.up(1), r.up(2);
    CHECK(r.took() == "+59 -59 ");
    r.tap(kFn);
    CHECK(r.k.face(size_t(r.key(105))).text == "Home" && r.k.face(size_t(r.key(13))).text == "F12");
    r.tap(14);
    CHECK(r.took() == "+111 -111 " && r.k.face(size_t(r.key(14))).icon == "backspace");
    // Put away; not if the finger was taken for something else.
    r.down(1, kHide);
    CHECK(r.up(1));
    r.down(1, kHide);
    CHECK(!r.up(1, true));
    // Emoji key: face, name, tap and cancel.
    CHECK(r.key(kEmoji) >= 0 && r.k.face(size_t(r.key(kEmoji))).icon == "mood");
    CHECK(r.k.name(size_t(r.key(kEmoji)), false) == "Emoji");
    bool em = false;
    r.down(1, kEmoji);
    CHECK(!r.up(1, false, &em) && em);
    em = false;
    r.down(1, kEmoji);
    CHECK(!r.up(1, true, &em) && !em);
    // Let go of all at once.
    r.down(1, 29), r.down(2, 30), r.tap(42), r.took();
    r.say(r.k.reset());
    CHECK(r.took() == "-30 -29 " && r.k.mod(size_t(r.key(42))) == Keys::Mod::Off);
    CHECK(!r.up(2) && r.took().empty());

    // Caps Lock: letters only.
    std::string caps = kUs;
    caps[5] = '1';
    CHECK(r.k.faces(caps));
    CHECK(r.k.face(size_t(r.key(30))).text == "A" && r.k.face(size_t(r.key(3))).text == "2" && r.k.mod(size_t(r.key(58))) == Keys::Mod::Locked);
    r.tap(42);
    CHECK(r.k.face(size_t(r.key(30))).text == "a" && r.k.face(size_t(r.key(3))).text == "@");
    r.k.reset();

    // In words.
    CHECK(r.k.name(size_t(r.key(30)), false) == "capital A" && r.k.name(size_t(r.key(30)), true) == "Key" && r.k.name(size_t(r.key(58)), true) == "Caps Lock, on");
    CHECK(r.k.name(size_t(r.key(14)), true) == "Backspace" && r.k.name(size_t(r.key(57)), true) == "Space" && r.k.name(size_t(r.key(12)), false) == "dash");
    r.tap(42);
    CHECK(r.k.name(size_t(r.key(42)), false) == "Shift, on" && r.k.modifies(size_t(r.key(42))) && !r.k.modifies(size_t(r.key(30))));
    r.k.reset();

    // German: AltGr and the key beside Shift are there.
    CHECK(r.k.faces(kDe));
    CHECK(r.key(86) >= 0 && r.key(100) >= 0 && r.key(kEmoji) >= 0 && r.k.face(size_t(r.key(40))).text == "ä" && r.k.face(size_t(r.key(40))).corner.empty());
    // Every row is still exactly 15 units wide with AltGr + Emoji.
    for (int row = 0; row < 5; ++row) {
        float x = 0;
        for (const Key &k : r.k.all())
            if (int(k.y) == row) {
                CHECK(k.x == x);
                x += k.w;
            }
        CHECK(x == Keys::kUnits);
    }
    r.tap(100);
    CHECK(r.k.face(size_t(r.key(16))).text == "@" && r.k.face(size_t(r.key(18))).text == "€");
    r.tap(16);
    CHECK(r.took() == "+100 +16 -16 -100 ");
    CHECK(!r.k.faces("caps 0\n") || r.k.face(size_t(r.key(16))).text.empty());
    std::printf(fails ? "%d failed\n" : "osk_keys_test: ok\n", fails);
    return fails != 0;
}
