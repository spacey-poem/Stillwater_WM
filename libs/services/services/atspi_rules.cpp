#include "services/atspi_rules.hpp"

#include <algorithm>
#include <cctype>

namespace stillwater::svc::atspi {

namespace {

std::string lowered(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool oneOf(std::string_view s, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), s) != list.end();
}

}  // namespace

bool isDocument(std::string_view role) {
    return oneOf(role, {"document web", "document frame", "document text", "document spreadsheet", "document presentation",
                        "document email", "web area", "internal frame", "embedded", "terminal"});
}

bool isPressable(std::string_view role) {
    return isMenuItem(role) || isValueRole(role) ||
           oneOf(role, {"button", "push button", "toggle button", "push button menu", "button menu", "check box",
                        "radio button", "switch", "page tab", "link", "combo box", "list item"});
}

bool isValueRole(std::string_view role) {
    return oneOf(role, {"slider", "spin button", "dial", "progress bar", "level bar", "scroll bar"});
}

bool isPasswordRole(std::string_view role) {
    return oneOf(role, {"password text", "password entry"});
}

bool isMenuItem(std::string_view role) {
    // GTK4 says "menu item radio", others "radio menu item".
    return role.find("menu item") != std::string_view::npos;
}

bool isDialog(std::string_view role) {
    return oneOf(role, {"dialog", "alert", "alert dialog", "message dialog", "file chooser", "color chooser", "font chooser"});
}

std::string splitName(std::string_view name, std::string &keys) {
    const size_t sp = name.rfind(' ');
    if (sp == std::string_view::npos || sp == 0) return std::string(name);
    std::string_view last = name.substr(sp + 1);
    if (last.size() > 2 && last.front() == '(' && last.back() == ')') last = last.substr(1, last.size() - 2);
    const std::string found = keysText(last);
    // "Terms+Conditions" is no combination: the first of them must be a modifier.
    const std::string first = found.substr(0, found.find('+'));
    if (found.empty() || (first != found && !oneOf(first, {"Ctrl", "Alt", "Shift", "Super"}))) return std::string(name);
    keys = found;
    // Two presses ("Open Folder... Ctrl+K Ctrl+O").
    std::string before, rest = splitName(name.substr(0, sp), before);
    if (before.find('+') == std::string::npos) return std::string(name.substr(0, sp));
    keys = before + ' ' + keys;
    return rest;
}

int pressIndex(const std::vector<Action> &actions) {
    for (size_t i = 0; i < actions.size(); ++i)
        if (oneOf(lowered(actions[i].name), {"click", "press", "activate", "toggle", "jump", "open", "switch", "check", "uncheck",
                                             "select", "dodefault", "showmenu", "expand or collapse"}))
            return int(i);
    // Chromium leaves the names empty (the first is the default action), GTK translates them. An
    // app's own action is "group.name", in any language.
    for (size_t i = 0; i < actions.size(); ++i)
        if (actions[i].name.find('.') == std::string::npos) return int(i);
    return -1;
}

std::string keysText(std::string_view binding) {
    // The last field is the accelerator. One field alone is a page's access key or a mnemonic:
    // what goes with it isn't said, so it isn't shown unless it names its modifiers.
    if (const auto fields = std::count(binding.begin(), binding.end(), ';'); fields == 1) return {};  // a mnemonic and its path
    if (const size_t semi = binding.rfind(';'); semi != std::string_view::npos) binding.remove_prefix(semi + 1);
    std::string out;
    const auto add = [&](std::string_view part) {
        if (part.empty()) return;
        const std::string l = lowered(part);
        std::string t(part);
        if (oneOf(l, {"control", "ctrl", "primary"})) t = "Ctrl";
        else if (oneOf(l, {"mod1", "alt"})) t = "Alt";
        else if (oneOf(l, {"mod4", "super", "meta"})) t = "Super";
        else if (l == "shift") t = "Shift";
        else if (t.size() == 1) t[0] = char(std::toupper(static_cast<unsigned char>(t[0])));
        if (!out.empty()) out += '+';
        out += t;
    };
    if (binding.find('<') != std::string_view::npos) {
        while (!binding.empty() && binding[0] == '<') {
            const size_t end = binding.find('>');
            if (end == std::string_view::npos) return {};
            add(binding.substr(1, end - 1));
            binding.remove_prefix(end + 1);
        }
        if (binding.empty()) return {};
        // For a key that is no letter LibreOffice gives the item's mnemonic ("<Control>T" for Ctrl+F7). GTK writes
        // a real one small, and nothing is a letter with Shift alone.
        if (binding.size() == 1 && std::isalpha(static_cast<unsigned char>(binding[0])) &&
            (std::isupper(static_cast<unsigned char>(binding[0])) || out == "Shift"))
            return {};
        add(binding == " " ? std::string_view("Space") : binding);
        return out;
    }
    const std::string l = lowered(binding);
    const bool fkey = l.size() >= 2 && l.size() <= 3 && l[0] == 'f' && std::all_of(l.begin() + 1, l.end(), [](unsigned char c) { return std::isdigit(c); });
    if (binding.find('+') == std::string_view::npos) return fkey ? "F" + l.substr(1) : std::string();
    while (!binding.empty()) {
        const size_t plus = binding.find('+', 1);  // from 1: the key itself may be "+"
        add(binding.substr(0, plus));
        if (plus == std::string_view::npos) break;
        binding.remove_prefix(plus + 1);
    }
    return out;
}

}  // namespace stillwater::svc::atspi
