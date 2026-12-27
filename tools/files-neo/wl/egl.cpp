#include "wl/egl.hpp"
#include "ui/kit/egl_back.hpp"
#include <GLES2/gl2.h>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
namespace files::wl {
Egl::Egl(Display &wl) : wl_(wl) {
    display_ = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(wl.display));
    if (!eglInitialize(display_, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_ES_API))
        throw std::runtime_error("EGL initialization failed");
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config; EGLint count = 0;
    if (!eglChooseConfig(display_, attrs, &config, 1, &count) || count != 1) throw std::runtime_error("No RGBA EGL config");
    const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    context_ = eglCreateContext(display_, config, EGL_NO_CONTEXT, ctx);
    window_ = wl_egl_window_create(wl.surface, wl.width, wl.height);
    surface_ = eglCreateWindowSurface(display_, config, reinterpret_cast<EGLNativeWindowType>(window_), nullptr);
    if (context_ == EGL_NO_CONTEXT || surface_ == EGL_NO_SURFACE || !eglMakeCurrent(display_, surface_, surface_, context_))
        throw std::runtime_error("Cannot create the window's EGL context");
    eglSwapInterval(display_, 0);
    const char *ext = eglQueryString(display_, EGL_EXTENSIONS);
    if (ext && std::strstr(ext, "EGL_KHR_swap_buffers_with_damage"))
        damage_ = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
    if (ext && std::strstr(ext, "EGL_EXT_buffer_age"))
        hasBufferAge_ = true;
    gpu_ = std::make_unique<stillwater::ui::Gpu>(stillwater::ui::GpuEnv{
        [](const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); },
        [](int level, const std::string &s) { std::cerr << "files/skia[" << level << "]: " << s << '\n'; }});
}
int Egl::bufferAge() const {
    if (!hasBufferAge_ || surface_ == EGL_NO_SURFACE) return 0;
    // Do not query EGL_BUFFER_AGE_EXT before begin() calls wl_egl_window_resize():
    // Mesa's Wayland EGL acquires the back buffer during the query at the old window size.
    const int w = std::max(1, int(std::ceil(wl_.width * wl_.scale)));
    const int h = std::max(1, int(std::ceil(wl_.height * wl_.scale)));
    if (w != w_ || h != h_) return 0;
    EGLint age = 0;
    if (eglQuerySurface(display_, surface_, EGL_BUFFER_AGE_EXT, &age)) {
        return stillwater::ui::kit::backHasSize(display_, surface_, w_, h_) ? std::max(0, static_cast<int>(age)) : 0;
    }
    return 0;
}
SkSurface *Egl::begin() {
    const int w = std::max(1, int(std::ceil(wl_.width * wl_.scale)));
    const int h = std::max(1, int(std::ceil(wl_.height * wl_.scale)));
    const bool fresh = resized_ = w != w_ || h != h_;
    if (fresh) { w_ = w; h_ = h; wl_egl_window_resize(window_, w, h, 0, 0); }
    glViewport(0, 0, w_, h_);
    auto *s = gpu_->begin(1, 0, 0x8058, w_, h_, fresh, true);
    if (!s) throw std::runtime_error("Skia cannot wrap the default framebuffer");
    return s;
}
bool Egl::swap(SkSurface *s, const std::vector<EGLint> &damageRects) {
    gpu_->end(s);
    const bool right = !resized_ || stillwater::ui::kit::backHasSize(display_, surface_, w_, h_);
    if (damage_ && !damageRects.empty()) {
        if (!damage_(display_, surface_, damageRects.data(), static_cast<EGLint>(damageRects.size() / 4)))
            throw std::runtime_error("EGL swap with damage failed");
    } else {
        EGLint rect[] = {0, 0, w_, h_};
        if (!(damage_ ? damage_(display_, surface_, rect, 1) : eglSwapBuffers(display_, surface_)))
            throw std::runtime_error("EGL swap failed");
    }
    return right;
}
Egl::~Egl() {
    gpu_.reset();
    if (display_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface_ != EGL_NO_SURFACE) eglDestroySurface(display_, surface_);
        if (context_ != EGL_NO_CONTEXT) eglDestroyContext(display_, context_);
        eglTerminate(display_);
    }
    if (window_) wl_egl_window_destroy(window_);
}
}  // namespace files::wl
