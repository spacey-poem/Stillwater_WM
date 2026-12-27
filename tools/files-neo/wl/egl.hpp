#pragma once
#include "wl/display.hpp"
#include "ui/skia_gpu.hpp"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wayland-egl.h>
#include <memory>
#include <vector>
namespace files::wl {
class Egl {
public:
    explicit Egl(Display &); ~Egl();
    stillwater::ui::Gpu &gpu() { return *gpu_; }
    SkSurface *begin();
    int bufferAge() const;
    // False: the frame after a resize went into a buffer of the old size (ui/kit/egl_back.hpp): draw it again, whole.
    bool swap(SkSurface *, const std::vector<EGLint> &damageRects = {});
private:
    Display &wl_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    wl_egl_window *window_ = nullptr;
    std::unique_ptr<stillwater::ui::Gpu> gpu_;
    PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC damage_ = nullptr;
    bool hasBufferAge_ = false;
    int w_ = 0, h_ = 0;
    bool resized_ = false;  // the frame begun is the first at this size
};
}  // namespace files::wl
