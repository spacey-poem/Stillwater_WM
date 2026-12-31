// The keys of the on-screen keyboard and what pressing them sends: no drawing and no compositor, so it is tested alone
// (osk_keys_test). A laptop's five rows, 15 units wide. What a key says comes from the keyboard layout in use
// (ms_module.keymap), what it sends is that key's evdev code: layouts, input methods and shortcuts work as on a real one.
//
//   Shift, Ctrl, Alt, AltGr, Super, Fn   tapped: held for the next key (tapped again: not); held down: as long as that.
//                                        Shift tapped twice quickly stays. Super tapped twice is Super alone (the launcher).
//   Fn                                   F1-F12 on the digits' row, Delete, Home, End, Page up and down on the arrows.
//   any other key                        down with the finger and up with it, so a held one repeats.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::ui::osk {

enum : uint32_t { kFn = 0x1000, kHide = 0x1001, kEmoji = 0x1002 };

struct Key {
    uint32_t code = 0;  // evdev, or one of the above
    float x = 0, y = 0, w = 1;  // units; a row is 1 high
};

struct Out {
    uint32_t code;
    bool down;
    bool operator==(const Out &) const = default;
};

struct Face {
    std::string text, icon;  // one of them
    std::string corner;      // what Shift makes of it, small
};

class Keys {
public:
    static constexpr float kUnits = 15, kRows = 5;
    enum class Mod { Off, Next, Locked };

    Keys();
    // ms_module.keymap's text. True if a key says something else now.
    bool faces(std::string_view text);
    const std::vector<Key> &all() const { return keys_; }
    // The key nearest to a point in units, -1 when it is off the keyboard.
    int at(float x, float y) const;
    Face face(size_t i) const;
    // The key in words, for a screen reader, with "on" for a modifier that is set. `hidden`: what characters it types isn't told.
    std::string name(size_t i, bool hidden) const;
    bool modifies(size_t i) const { return modifier(keys_[i].code) || keys_[i].code == 58; }
    // Whether it is drawn pressed: a finger is on it.
    bool down(size_t i) const;
    // Shift and the like: what it is set to (held down counts as Next), Off for others. Caps Lock: Locked while on.
    Mod mod(size_t i) const;

    // A finger (any number that tells it from the others) on key `i`, and off again. `now` in ms.
    std::vector<Out> press(uint32_t finger, int i, uint64_t now);
    // `cancelled`: it wasn't meant. *hide: the key that puts the keyboard away was tapped.
    // *emoji: the key that switches to emoji mode was tapped.
    std::vector<Out> release(uint32_t finger, uint64_t now, bool cancelled, bool *hide, bool *emoji = nullptr);
    // All fingers off, nothing held: what lets go of what was sent.
    std::vector<Out> reset();

private:
    struct Held {
        uint32_t key;       // Key::code (an index changes with the layout)
        uint32_t code;      // what was sent for it
        bool used = false;  // a modifier: something was typed with it
    };
    struct Modifier {
        Mod set = Mod::Off;
        bool sent = false;
        uint64_t tapped = 0;
        int fingers = 0;
    };
    void layOut();
    Modifier *modifier(uint32_t code);
    const Modifier *modifier(uint32_t code) const { return const_cast<Keys *>(this)->modifier(code); }
    bool on(uint32_t code) const;
    uint32_t sends(uint32_t code) const;
    void liftMods(std::vector<Out> &out, bool all);

    std::vector<Key> keys_;
    std::map<uint32_t, std::vector<uint32_t>> chars_;  // code: alone, Shift, AltGr, both
    bool caps_ = false, altgr_ = false, iso_ = false;
    std::map<uint32_t, Held> held_;  // finger
    std::map<uint32_t, Modifier> mods_;
};

}  // namespace stillwater::ui::osk
