#include "reader_rules.hpp"

#include "services/atspi_rules.hpp"

#include <array>
#include <cctype>
#include <cstdlib>
#include <utility>

namespace stillwater::speech {
namespace at = svc::atspi;

namespace {
// AT-SPI's words for a control, as a person calls it. "": it is what its name says.
std::string roleName(const std::string &role) {
    static constexpr std::array<std::pair<const char *, const char *>, 18> kNames{{
        {"push button", "button"}, {"toggle button", "button"}, {"entry", "text field"}, {"text", "text field"}, {"password text", "password field"}, {"page tab", "tab"},
        {"menu item", "menu item"}, {"check menu item", "menu item"}, {"radio menu item", "menu item"}, {"combo box", "list to choose from"}, {"spin button", "number field"},
        {"list item", ""}, {"table cell", ""}, {"tree item", ""}, {"label", ""}, {"panel", ""}, {"filler", ""}, {"document web", "web page"},
    }};
    for (const auto &[r, n] : kNames)
        if (role == r) return n;
    return role == "frame" || role == "window" ? "window" : role;
}
bool checkable(const std::string &r) { return r.rfind("check ", 0) == 0 || r.rfind("radio ", 0) == 0 || r == "switch"; }
void add(std::string &s, std::string_view more) {
    if (more.empty()) return;
    if (!s.empty()) s += ", ";
    s += more;
}
std::string states(const Node &n) {
    std::string s;
    if (checkable(n.role)) add(s, n.state & at::kChecked ? "checked" : "not checked");
    if (n.role == "toggle button") add(s, n.state & (at::kPressed | at::kChecked) ? "on" : "off");
    if (n.state & at::kExpandable) add(s, n.state & at::kExpanded ? "expanded" : "collapsed");
    return s;
}
}  // namespace

std::string describe(const Node &n) {
    const bool secret = at::isPasswordRole(n.role);
    std::string s = n.name;
    if (s.empty() && n.text.empty() && n.description.empty() && roleName(n.role).empty()) return {};
    add(s, roleName(n.role));
    add(s, states(n));
    if (!secret) add(s, n.text);
    if (n.state && !(n.state & at::kSensitive) && !(n.state & at::kEnabled)) add(s, "unavailable");
    if (n.description != n.name) add(s, n.description);
    return s;
}

std::string changed(const Node &before, const Node &now) {
    const std::string s = states(now);
    if (s != states(before)) return s;
    return now.text != before.text && !at::isPasswordRole(now.role) ? now.text : std::string();
}

std::string letter(std::string_view c) {
    if (c.empty() || c == "\n" || c == "\r\n") return "new line";
    static constexpr std::array<std::pair<const char *, const char *>, 20> kNames{{
        {" ", "space"}, {"\t", "tab"}, {".", "full stop"}, {",", "comma"}, {";", "semicolon"}, {":", "colon"}, {"!", "exclamation mark"}, {"?", "question mark"}, {"-", "dash"}, {"_", "underscore"},
        {"'", "apostrophe"}, {"\"", "quote"}, {"(", "left bracket"}, {")", "right bracket"}, {"/", "slash"}, {"\\", "backslash"}, {"\xc2\xa0", "space"}, {"\xe2\x80\x99", "apostrophe"}, {"\xe2\x80\x93", "dash"}, {"\xe2\x80\xa6", "dots"},
    }};
    for (const auto &[k, n] : kNames)
        if (c == k) return n;
    return c.size() == 1 && std::isupper(static_cast<unsigned char>(c[0])) ? "capital " + std::string(c) : std::string(c);
}

Step caretStep(int from, int to) { return from == to || to < 0 ? Step::None : from >= 0 && std::abs(to - from) == 1 ? Step::Letter : Step::Line; }

}  // namespace stillwater::speech
