// The look of the lock and login screens: a theme, a JSON file that says where things go and what light is behind them
// (docs/lock-themes.md). Data only; stillwater-lock-view draws it. The shipped ones are in $PREFIX/share/stillwater/lock-themes,
// a person's own in ~/.local/share/stillwater/lock-themes; which one is theirs is in ~/.config/stillwater/lock_screen.conf
// ("theme=<id>", the file's name without .json).
#pragma once

#include <string>
#include <vector>

namespace stillwater::locktheme {

constexpr size_t kMost = 64 * 1024;  // look.rs has the same

struct Theme {
    std::string id, name, description, path;
    bool own = false;  // the person's, not shipped
};

// All there are: the shipped ones first; one of a person's own by a shipped one's name isn't there.
std::vector<Theme> all();
// The one in use: "horizon" when nothing (or nothing that is there) was chosen.
std::string chosen();
bool choose(const std::string &id);
std::string choicePath();  // lock_screen.conf
// Its text; "" for the built-in one, or where it can't be read.
std::string text(const std::string &id);
// The one in use as text. The login screen's home for somebody (util/login_look.hpp) has only the text.
std::string chosenText();
std::string pathOf(const std::string &id);

}  // namespace stillwater::locktheme
