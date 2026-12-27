#include "services/app_menu_keys.hpp"

#include <cctype>
#include <cstdlib>

namespace stillwater::svc {

namespace {

std::string lowerStr(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

uint32_t keyToKeysym(std::string_view key, bool &impliedShift) {
    impliedShift = false;
    if (key.empty()) return 0;

    if (key.size() == 1) {
        const unsigned char c = static_cast<unsigned char>(key[0]);
        if (c >= 'A' && c <= 'Z') return uint32_t(c - 'A' + 'a');  // lowercase keysym; Shift mod is explicit
        if (c >= 0x21 && c <= 0x7e) return uint32_t(c);             // ASCII printable keysym matches X11 XK_*
        return 0;
    }

    const std::string l = lowerStr(key);
    // Function keys F1..F24 (XK_F1 = 0xffbe)
    if (l.size() >= 2 && l.size() <= 3 && l[0] == 'f') {
        bool digits = true;
        for (size_t i = 1; i < l.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(l[i]))) digits = false;
        if (digits) {
            const int n = std::atoi(l.c_str() + 1);
            if (n >= 1 && n <= 24) return 0xffbeu + uint32_t(n - 1);
        }
    }

    if (l == "enter" || l == "return") return 0xff0du;
    if (l == "esc" || l == "escape") return 0xff1bu;
    if (l == "tab") return 0xff09u;
    if (l == "space") return 0x0020u;
    if (l == "backspace" || l == "bksp") return 0xff08u;
    if (l == "delete" || l == "del") return 0xffffu;
    if (l == "insert" || l == "ins") return 0xff63u;
    if (l == "home") return 0xff50u;
    if (l == "end") return 0xff57u;
    if (l == "pageup" || l == "pgup" || l == "prior" || l == "page_up") return 0xff55u;
    if (l == "pagedown" || l == "pgdn" || l == "next" || l == "page_down") return 0xff56u;
    if (l == "left") return 0xff51u;
    if (l == "up") return 0xff52u;
    if (l == "right") return 0xff53u;
    if (l == "down") return 0xff54u;
    if (l == "plus") return 0x002bu;
    if (l == "minus") return 0x002du;
    if (l == "comma") return 0x002cu;
    if (l == "period") return 0x002eu;
    if (l == "slash") return 0x002fu;
    if (l == "backslash") return 0x005cu;
    if (l == "equal" || l == "equals") return 0x003du;
    if (l == "bracketleft") return 0x005bu;
    if (l == "bracketright") return 0x005du;
    if (l == "semicolon") return 0x003bu;
    if (l == "apostrophe" || l == "quote") return 0x0027u;
    if (l == "grave" || l == "backtick") return 0x0060u;
    if (l == "question") { impliedShift = true; return 0x003fu; }
    return 0;
}

bool parseChord(std::string_view chord, KeyStroke &out) {
    out = {};
    if (chord.empty()) return false;
    // Handle trailing '+' key such as "Ctrl++" or "Ctrl+Shift++".
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos < chord.size()) {
        if (chord[pos] == '+') {
            if (pos + 1 == chord.size()) {
                parts.push_back("+");
                break;
            }
            ++pos;
            continue;
        }
        const size_t next = chord.find('+', pos);
        if (next == std::string_view::npos) {
            parts.push_back(chord.substr(pos));
            break;
        }
        parts.push_back(chord.substr(pos, next - pos));
        pos = next + 1;
        if (pos == chord.size()) parts.push_back("+");
    }
    if (parts.empty()) return false;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        const std::string m = lowerStr(parts[i]);
        if (m == "ctrl" || m == "control" || m == "primary") out.ctrl = true;
        else if (m == "alt" || m == "mod1") out.alt = true;
        else if (m == "shift") out.shift = true;
        else if (m == "super" || m == "meta" || m == "mod4" || m == "win" || m == "cmd") out.super = true;
        else return false;
    }
    bool impliedShift = false;
    out.keysym = keyToKeysym(parts.back(), impliedShift);
    if (out.keysym == 0) return false;
    if (impliedShift) out.shift = true;
    return true;
}

std::string keysymDisplay(uint32_t sym) {
    if (sym >= 'a' && sym <= 'z') return std::string(1, char(sym - 'a' + 'A'));
    if (sym == 0x0020u) return "Space";
    if (sym >= 0x21 && sym <= 0x7e) return std::string(1, char(sym));
    if (sym >= 0xffbeu && sym < 0xffbeu + 24) return "F" + std::to_string(sym - 0xffbeu + 1);
    switch (sym) {
    case 0xff0du: return "Enter";
    case 0xff1bu: return "Esc";
    case 0xff09u: return "Tab";
    case 0xff08u: return "Backspace";
    case 0xffffu: return "Del";
    case 0xff63u: return "Insert";
    case 0xff50u: return "Home";
    case 0xff57u: return "End";
    case 0xff55u: return "PageUp";
    case 0xff56u: return "PageDown";
    case 0xff51u: return "Left";
    case 0xff52u: return "Up";
    case 0xff53u: return "Right";
    case 0xff54u: return "Down";
    }
    return {};
}

}  // namespace

std::vector<KeyStroke> parseShortcutSequence(std::string_view text) {
    std::vector<KeyStroke> seq;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
        if (i >= text.size()) break;
        size_t end = i;
        while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) ++end;
        KeyStroke stroke;
        if (!parseChord(text.substr(i, end - i), stroke)) return {};
        seq.push_back(stroke);
        i = end;
    }
    return seq;
}

std::string canonicalShortcut(std::string_view text) {
    const std::vector<KeyStroke> seq = parseShortcutSequence(text);
    if (seq.empty()) return {};
    std::string out;
    for (size_t i = 0; i < seq.size(); ++i) {
        if (i) out += ' ';
        const KeyStroke &k = seq[i];
        if (k.ctrl) out += "Ctrl+";
        if (k.alt) out += "Alt+";
        if (k.shift) out += "Shift+";
        if (k.super) out += "Super+";
        const std::string sym = keysymDisplay(k.keysym);
        if (sym.empty()) return {};
        out += sym;
    }
    return out;
}

}  // namespace stillwater::svc
