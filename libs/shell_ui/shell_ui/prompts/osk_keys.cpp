#include "shell_ui/prompts/osk_keys.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::ui::osk {

namespace {
// linux/input-event-codes.h
enum : uint32_t {
    Esc = 1, Backspace = 14, Tab = 15, Enter = 28, Ctrl = 29, Shift = 42, RightShift = 54, Alt = 56, Space = 57, CapsLock = 58,
    F1 = 59, F11 = 87, F12 = 88, Iso = 86, AltGr = 100, Home = 102, Up = 103, PageUp = 104, Left = 105, Right = 106, End = 107,
    Down = 108, PageDown = 109, Delete = 111, Super = 125,
};
constexpr uint64_t kTwiceMs = 400;
constexpr uint32_t kMods[] = {Shift, Ctrl, Super, Alt, AltGr, kFn};

std::string utf8(uint32_t c) {
    std::string s;
    if (c < 0x80) s += char(c);
    else if (c < 0x800) s += char(0xC0 | c >> 6), s += char(0x80 | (c & 63));
    else if (c < 0x10000) s += char(0xE0 | c >> 12), s += char(0x80 | (c >> 6 & 63)), s += char(0x80 | (c & 63));
    else if (c < 0x110000) s += char(0xF0 | c >> 18), s += char(0x80 | (c >> 12 & 63)), s += char(0x80 | (c >> 6 & 63)), s += char(0x80 | (c & 63));
    return s;
}

// Its two characters are one letter, small and capital: Caps Lock goes for it, and its corner needn't say the capital.
bool letter(uint32_t a, uint32_t b) {
    if (a >= 'a' && a <= 'z') return b == a - 32;
    if (a >= 0xE0 && a <= 0xFE) return b == a - 32;                  // Latin
    if (a >= 0x3B1 && a <= 0x3C9) return b == a - 32;                // Greek
    if (a >= 0x430 && a <= 0x44F) return b == a - 32;                // Cyrillic
    if (a >= 0x450 && a <= 0x45F) return b == a - 80;
    return a >= 0x100 && a < 0x250 && b + 1 == a;                    // Latin Extended goes in pairs
}
}  // namespace

Keys::Keys() {
    for (uint32_t m : kMods) mods_[m];
    layOut();
}

void Keys::layOut() {
    keys_.clear();
    float x = 0, y = 0;
    auto k = [&](uint32_t code, float w = 1) { keys_.push_back({code, x, y, w}), x += w; };
    auto run = [&](uint32_t from, uint32_t to) { for (uint32_t c = from; c <= to; ++c) k(c); };
    auto row = [&] { x = 0, y += 1; };
    k(41), run(2, 13), k(Backspace, 2), row();
    k(Tab, 1.5f), run(16, 27), k(43, 1.5f), row();
    k(CapsLock, 1.75f), run(30, 40), k(Enter, 2.25f), row();
    if (iso_) k(Shift, 1.25f), k(Iso);
    else k(Shift, 2.25f);
    run(44, 53), k(RightShift, 1.75f), k(Up), row();
    k(Esc), k(Ctrl, 1.25f), k(Super, 1.25f), k(Alt, 1.25f);
    if (altgr_) k(Space, 3), k(AltGr);
    else k(Space, 4);
    k(kEmoji), k(kFn), k(kHide, 1.25f), k(Left), k(Down), k(Right);
}

bool Keys::faces(std::string_view text) {
    std::map<uint32_t, std::vector<uint32_t>> chars;
    bool caps = false;
    std::istringstream in{std::string(text)};
    for (std::string line; std::getline(in, line);) {
        std::istringstream l(line);
        if (line.rfind("caps ", 0) == 0) {
            caps = line == "caps 1";
            continue;
        }
        uint32_t code = 0;
        std::vector<uint32_t> c(4);
        if (l >> code >> c[0] >> c[1] >> c[2] >> c[3]) chars[code] = c;
    }
    if (caps == caps_ && chars == chars_) return false;
    caps_ = caps, chars_ = std::move(chars);
    // AltGr if a third of the letters and digits have something there (us has none, a few stray ones don't make one). The
    // key beside the left Shift where it isn't the one ANSI keyboards have already.
    int third = 0;
    for (const auto &[code, c] : chars_) third += c[2] != 0 && c[2] != c[0];
    const bool altgr = third >= 5;
    const auto is = [&](uint32_t code, char a, char b) { auto i = chars_.find(code); return i != chars_.end() && i->second[0] == uint32_t(a) && i->second[1] == uint32_t(b); };
    const bool iso = chars_.count(Iso) && !(is(43, '\\', '|') && is(12, '-', '_') && is(39, ';', ':'));
    if (altgr != altgr_ || iso != iso_) altgr_ = altgr, iso_ = iso, layOut();
    return true;
}

int Keys::at(float x, float y) const {
    if (x < 0 || y < 0 || x >= kUnits || y >= kRows) return -1;
    for (size_t i = 0; i < keys_.size(); ++i)
        if (const Key &k = keys_[i]; y >= k.y && y < k.y + 1 && x >= k.x && x < k.x + k.w) return int(i);
    return -1;
}

Keys::Modifier *Keys::modifier(uint32_t code) {
    if (code == RightShift) code = Shift;
    const auto it = mods_.find(code);
    return it == mods_.end() ? nullptr : &it->second;
}

bool Keys::on(uint32_t code) const {
    const Modifier *m = modifier(code);
    return m && (m->fingers || m->set != Mod::Off);
}

uint32_t Keys::sends(uint32_t code) const {
    if (code == RightShift) return Shift;
    if (!on(kFn)) return code;
    if (code >= 2 && code <= 11) return F1 + code - 2;
    switch (code) {
        case 12: return F11;
        case 13: return F12;
        case Backspace: return Delete;
        case Left: return Home;
        case Right: return End;
        case Up: return PageUp;
        case Down: return PageDown;
        default: return code;
    }
}

Face Keys::face(size_t i) const {
    const uint32_t code = keys_[i].code, now = sends(code);
    if (now != code && code != RightShift) {
        if (code >= 2 && code <= 13) return {"F" + std::to_string(code - 1), "", ""};
        static const std::map<uint32_t, const char *> names{{Delete, "Del"}, {Home, "Home"}, {End, "End"}, {PageUp, "PgUp"}, {PageDown, "PgDn"}};
        return {names.at(now), "", ""};
    }
    switch (code) {
        case Esc: return {"Esc", "", ""};
        case Backspace: return {"", "backspace", ""};
        case Tab: return {"", "keyboard_tab", ""};
        case Enter: return {"", "keyboard_return", ""};
        case CapsLock: return {"", "keyboard_capslock", ""};
        case Shift:
        case RightShift: return {"", "shift", ""};
        case Ctrl: return {"Ctrl", "", ""};
        case Alt: return {"Alt", "", ""};
        case AltGr: return {"AltGr", "", ""};
        case Super: return {"Super", "", ""};
        case Space: return {" ", "", ""};
        case Up: return {"", "keyboard_arrow_up", ""};
        case Down: return {"", "keyboard_arrow_down", ""};
        case Left: return {"", "keyboard_arrow_left", ""};
        case Right: return {"", "keyboard_arrow_right", ""};
        case kEmoji: return {"", "mood", ""};
        case kFn: return {"Fn", "", ""};
        case kHide: return {"", "keyboard_hide", ""};
        default: break;
    }
    const auto it = chars_.find(code);
    if (it == chars_.end()) return {};
    const auto &c = it->second;
    const bool big = letter(c[0], c[1]), shift = on(Shift) != (big && caps_), third = altgr_ && on(AltGr);
    const uint32_t shown = third ? c[shift ? 3 : 2] : c[shift ? 1 : 0];
    return {shown ? utf8(shown) : "", "", big || shift || third || !c[1] ? "" : utf8(c[1])};
}

std::string Keys::name(size_t i, bool hidden) const {
    static const std::map<std::string, const char *> icons{
        {"backspace", "Backspace"}, {"keyboard_tab", "Tab"}, {"keyboard_return", "Enter"}, {"keyboard_capslock", "Caps Lock"}, {"shift", "Shift"},
        {"keyboard_arrow_up", "Up"}, {"keyboard_arrow_down", "Down"}, {"keyboard_arrow_left", "Left"}, {"keyboard_arrow_right", "Right"},
        {"keyboard_hide", "Hide keyboard"}, {"mood", "Emoji"}};
    static const std::map<std::string, const char *> words{
        {" ", "Space"}, {"Esc", "Escape"}, {"Ctrl", "Control"}, {"AltGr", "Alt Graph"}, {"Fn", "Function"}, {"Del", "Delete"}, {"PgUp", "Page up"}, {"PgDn", "Page down"},
        {".", "dot"}, {",", "comma"}, {";", "semicolon"}, {":", "colon"}, {"'", "apostrophe"}, {"\"", "quote"}, {"`", "backtick"}, {"~", "tilde"}, {"!", "exclamation mark"},
        {"?", "question mark"}, {"@", "at"}, {"#", "hash"}, {"$", "dollar"}, {"%", "percent"}, {"^", "caret"}, {"&", "and"}, {"*", "star"}, {"(", "left parenthesis"},
        {")", "right parenthesis"}, {"[", "left bracket"}, {"]", "right bracket"}, {"{", "left brace"}, {"}", "right brace"}, {"<", "less than"}, {">", "greater than"},
        {"-", "dash"}, {"_", "underscore"}, {"=", "equals"}, {"+", "plus"}, {"/", "slash"}, {"\\", "backslash"}, {"|", "bar"}, {"\u00b4", "acute accent"}, {"\u00a7", "section"},
        {"\u00b0", "degree"}, {"\u20ac", "euro"}, {"\u00a3", "pound"}};
    const Face f = face(i);
    std::string say;
    if (!f.icon.empty()) say = icons.count(f.icon) ? icons.at(f.icon) : "";
    else if (hidden && chars_.count(keys_[i].code) && sends(keys_[i].code) == keys_[i].code && keys_[i].code != Space) return "Key";
    else if (const auto w = words.find(f.text); w != words.end()) say = w->second;
    else if (f.text.size() == 1 && f.text[0] >= 'A' && f.text[0] <= 'Z') say = "capital " + f.text;
    else say = f.text;
    if (mod(i) == Mod::Next) say += ", on";
    if (mod(i) == Mod::Locked) say += keys_[i].code == CapsLock ? ", on" : ", locked";
    return say.empty() ? "No character" : say;
}

bool Keys::down(size_t i) const {
    return std::any_of(held_.begin(), held_.end(), [&](const auto &h) { return h.second.key == keys_[i].code; });
}

Keys::Mod Keys::mod(size_t i) const {
    if (keys_[i].code == CapsLock) return caps_ ? Mod::Locked : Mod::Off;
    const Modifier *m = modifier(keys_[i].code);
    return !m ? Mod::Off : m->set == Mod::Off && m->fingers ? Mod::Next : m->set;
}

std::vector<Out> Keys::press(uint32_t finger, int i, uint64_t now) {
    std::vector<Out> out;
    if (i < 0 || size_t(i) >= keys_.size() || held_.count(finger)) return out;
    const uint32_t code = keys_[size_t(i)].code;
    if (Modifier *m = modifier(code)) {
        m->fingers++;
        held_[finger] = {code, 0};
        return out;
    }
    (void)now;
    if (code == kHide || code == kEmoji) {
        held_[finger] = {code, 0};
        return out;
    }
    const uint32_t send = sends(code);
    // Two fingers on one key: it is down already.
    const bool again = std::any_of(held_.begin(), held_.end(), [&](const auto &h) { return h.second.code == send; });
    for (uint32_t m : kMods) {
        Modifier &mod = mods_[m];
        if (!on(m)) continue;
        for (auto &[f, h] : held_)
            if (modifier(h.key) == &mod) h.used = true;
        if (m != kFn && !mod.sent) mod.sent = true, out.push_back({m, true});
    }
    held_[finger] = {code, again ? 0 : send};
    if (!again) out.push_back({send, true});
    return out;
}

// What was sent for a modifier goes up once nothing needs it: no key is down, no finger is on it.
void Keys::liftMods(std::vector<Out> &out, bool all) {
    const bool typing = std::any_of(held_.begin(), held_.end(), [](const auto &h) { return h.second.code != 0; });
    if (typing && !all) return;
    for (size_t n = std::size(kMods); n-- > 0;) {
        Modifier &m = mods_[kMods[n]];
        if (m.sent && (all || !m.fingers)) m.sent = false, out.push_back({kMods[n], false});
    }
}

std::vector<Out> Keys::release(uint32_t finger, uint64_t now, bool cancelled, bool *hide, bool *emoji) {
    std::vector<Out> out;
    const auto it = held_.find(finger);
    if (it == held_.end()) return out;
    const Held h = it->second;
    held_.erase(it);
    const uint32_t code = h.key;
    if (Modifier *m = modifier(code)) {
        m->fingers--;
        if (h.used || cancelled) return liftMods(out, false), out;
        const bool twice = now - m->tapped < kTwiceMs && m->tapped;
        m->tapped = now;
        if (m->set == Mod::Off) m->set = Mod::Next;
        else if (m->set == Mod::Next && twice && code != Super && modifier(Shift) == m) m->set = Mod::Locked;
        else {
            if (m->set == Mod::Next && code == Super) out.push_back({Super, true}), out.push_back({Super, false});
            m->set = Mod::Off, m->tapped = 0;
        }
        return out;
    }
    if (code == kHide) {
        if (hide) *hide = !cancelled;
        return out;
    }
    if (code == kEmoji) {
        if (emoji) *emoji = !cancelled;
        return out;
    }
    if (h.code) out.push_back({h.code, false});
    if (std::none_of(held_.begin(), held_.end(), [](const auto &o) { return o.second.code != 0; }))
        for (auto &[c, m] : mods_)
            if (m.set == Mod::Next) m.set = Mod::Off, m.tapped = 0;
    liftMods(out, false);
    return out;
}

std::vector<Out> Keys::reset() {
    std::vector<Out> out;
    for (auto &[f, h] : held_)
        if (h.code) out.push_back({h.code, false});
    held_.clear();
    for (auto &[c, m] : mods_) m.fingers = 0, m.set = Mod::Off, m.tapped = 0;
    liftMods(out, true);
    return out;
}

}  // namespace stillwater::ui::osk
