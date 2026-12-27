#pragma once

#include <EGL/egl.h>

namespace stillwater::ui::kit {

// Whether the window surface's back buffer has the size the window was last given (wl_egl_window_resize).
//
// Mesa takes the first back buffer at eglMakeCurrent, at the size the window was made with. A resize before the first
// frame doesn't reach it: that frame lands in a buffer of the old size, and the age asked next is that buffer's (1),
// though the swap then draws into a new, undrawn one. The surface says the old size all that time. So:
//   - an age counts only while this is true; else the content is unknown (age 0: the whole window);
//   - a resized frame swapped while this is false has to be drawn again, whole (FrameDamage::invalidate).
// Test: scripts/probe/settings_noise.sh (seen with Mesa 26.2's llvmpipe on wl_shm).
inline bool backHasSize(EGLDisplay display, EGLSurface surface, int w, int h) {
    EGLint sw = 0, sh = 0;
    return eglQuerySurface(display, surface, EGL_WIDTH, &sw) && eglQuerySurface(display, surface, EGL_HEIGHT, &sh) && sw == w && sh == h;
}

}  // namespace stillwater::ui::kit
