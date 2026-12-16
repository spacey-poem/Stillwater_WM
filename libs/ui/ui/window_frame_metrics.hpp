// The server-side frame's geometry in logical px, shared by the Skia drawing
// (ui/window_frame.cpp) and the pointer's hit boxes (roles/decoration.cpp).
// No Skia here: the roles build without it.
#pragma once

namespace stillwater::ui::frame {
constexpr int kBar = 38, kEdge = 6;
constexpr int kIcon = 20, kButton = 26, kGlyph = 16, kIslandPad = 4;
constexpr int kIslandW = 3 * kButton + 2 * kIslandPad;
}  // namespace stillwater::ui::frame
