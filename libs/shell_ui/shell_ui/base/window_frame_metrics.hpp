// The server-side titlebar's geometry in logical px, shared by the Skia drawing
// (shell_ui/base/window_frame.cpp) and the frame round the window (roles/decoration.cpp).
// Our own apps' titlebar: Files' and Settings' (kTitlebarH), the app host's frame.
// No Skia here: the roles build without it.
#pragma once

namespace stillwater::ui::frame {
constexpr int kBar = 52;
constexpr int kIcon = 20, kIconX = 16;  // the buttons: ui/kit/window_chrome.hpp
}  // namespace stillwater::ui::frame
