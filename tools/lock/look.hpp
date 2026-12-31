// What stillwater-lock-view is told of somebody's look (view.md: LOOK, FONTS): their theme's colours, whether it is dark, how
// round its corners are, and their lock screen's theme file as it is (docs/lock-themes.md). It reads whatever account is
// current (util/account.hpp).
#pragma once

#include "art.hpp"

#include <string>

namespace lock {

class View;

std::string quoted(const std::string &s);  // as JSON has it
std::string hexOf(Rgb c);
float cornerRadius();
// `plain`: our own theme in their colours, as theirs has failed.
std::string lookJson(bool plain);
// The files of the theme's font, a weight each, and what stands in for characters it hasn't got: handed over open.
void sendFonts(View &view);

}  // namespace lock
