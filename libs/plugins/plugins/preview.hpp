// How a package looks where it is listed (Settings, the installer): its icon, and its square picture, the manifest's
// "preview" (docs/plugins.md "Icon and preview"): a few shapes in the theme's colours with the theme's roundness, so
// it belongs with the theme in use. Drawn by the host from the manifest: no code of the package runs.
#pragma once

#include "plugins/package.hpp"
#include "ui/kit/paint.hpp"

#include <string>

namespace stillwater::plugins::preview {

// The theme's roundness as a share of a square's side: its windows' corners (Settings > Windows > Frame) on something
// of an icon's size. 0 square, at most a third.
float roundness();

// The package's icon, for kit::glyph: its own ("icon"), else that of the first thing it contributes. "" dir: no pictures.
std::string icon(const Manifest &m, const std::string &dir);

// Its square at `b`: the picture, else the icon on a ground of the theme.
void tile(ui::kit::Ui &ui, ui::kit::Box b, const Manifest &m, const std::string &dir, float opacity = 1);
// The same for something that isn't a package.
void tile(ui::kit::Ui &ui, ui::kit::Box b, const std::string &icon, float opacity = 1);

// In a list: a row's square, in the room `kRowLead` leaves (kit::ListRowSpec::leftPadding, with no icon).
inline constexpr float kRowSquare = 48, kRowLead = 12 + kRowSquare + 14;
ui::kit::Box rowSquare(ui::kit::Box row);

}  // namespace stillwater::plugins::preview
