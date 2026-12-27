// The server-side titlebar's geometry in logical px, shared by the Skia drawing
// (shell_ui/base/window_frame.cpp) and the frame round the window (roles/decoration.cpp).
// Our own apps' titlebar: Files' and Settings' (kTitlebarH), the app host's frame.
// No Skia here: the roles build without it.
#pragma once

namespace stillwater::ui::frame {
constexpr int kBar = 52;
constexpr int kIcon = 20, kIconX = 16, kTitleX = 44;
constexpr int kButton = 36, kButtonY = 8;
constexpr int kMinimizeRight = 112, kMaximizeRight = 76, kCloseRight = 40;  // each button's left edge from the bar's right end
}  // namespace stillwater::ui::frame
