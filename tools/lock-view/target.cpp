#include "target.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace lockview {

bool Buffer::make(int pw, int ph) {
    drop();
    const size_t bytes = size_t(pw) * size_t(ph) * 4;
    fd = ::memfd_create("lock-frame", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ::ftruncate(fd, off_t(bytes)) != 0 || ::fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) return drop(), false;
    data = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) return data = nullptr, drop(), false;
    size = bytes;
    return true;
}
void Buffer::drop() {
    if (data) ::munmap(data, size);
    if (fd >= 0) ::close(fd);
    data = nullptr, fd = -1, size = 0, busy = false;
}

Graphics::Graphics() {
    auto get = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const char *client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    EGLDisplay d = EGL_NO_DISPLAY;
    const char *cpu = std::getenv("STILLWATER_LOCK_VIEW_CPU");  // to compare
    if (!(cpu && *cpu == '1') && get && client && std::strstr(client, "EGL_MESA_platform_surfaceless"))
        d = get(EGL_PLATFORM_SURFACELESS_MESA, reinterpret_cast<void *>(EGL_DEFAULT_DISPLAY), nullptr);
    EGLContext c = EGL_NO_CONTEXT;
    if (d != EGL_NO_DISPLAY && eglInitialize(d, nullptr, nullptr)) {
        const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8,
                                EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (eglBindAPI(EGL_OPENGL_ES_API) && eglChooseConfig(d, attrs, &config, 1, &count) && count == 1)
            c = eglCreateContext(d, config, EGL_NO_CONTEXT, ctx);
        if (c != EGL_NO_CONTEXT && !eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c)) eglDestroyContext(d, c), c = EGL_NO_CONTEXT;
        if (c == EGL_NO_CONTEXT) eglTerminate(d);
    }
    egl_ = c != EGL_NO_CONTEXT ? d : nullptr;
    context_ = c != EGL_NO_CONTEXT ? c : nullptr;
    auto make = [&] {
        gpu_ = std::make_unique<stillwater::ui::Gpu>(stillwater::ui::GpuEnv{
            [this](const char *name) { return context_ ? reinterpret_cast<void *>(eglGetProcAddress(name)) : nullptr; },
            [](int level, const std::string &s) { if (level == 0) std::fprintf(stderr, "stillwater-lock-view: %s\n", s.c_str()); }});
    };
    make();
    if (context_ && !gpu_->ready()) {
        gpu_.reset();
        eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(d, c);
        eglTerminate(d);
        egl_ = context_ = nullptr;
        make();  // for the fonts
    }
}

Graphics::~Graphics() {
    gpu_.reset();
    if (!context_) return;
    eglMakeCurrent(egl_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(egl_, context_);
    eglTerminate(egl_);
}

void Target::drop() {
    if (gpuSurface_) g_.gpu().forget(reinterpret_cast<uint64_t>(this));
    gpuSurface_ = nullptr;
    memory_.reset();
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (texture_) glDeleteTextures(1, &texture_);
    fbo_ = texture_ = 0;
}

void Target::resize(int pw, int ph) {
    drop();
    pw_ = pw, ph_ = ph, fresh_ = true, cpu_ = !g_.onGpu();
    if (cpu_) return;
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, pw, ph, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) drop(), cpu_ = true;
}

namespace {
SkImageInfo memoryInfo(int w, int h) { return SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kPremul_SkAlphaType); }
}  // namespace

SkSurface *Target::begin(Buffer &into) {
    if (cpu_) {
        memory_ = SkSurfaces::WrapPixels(memoryInfo(pw_, ph_), into.data, size_t(pw_) * 4);
        return memory_.get();
    }
    gpuSurface_ = g_.gpu().begin(reinterpret_cast<uint64_t>(this), fbo_, GL_RGBA8_OES, pw_, ph_, fresh_);
    fresh_ = false;
    return gpuSurface_;
}

bool Target::end(Buffer &into) {
    if (cpu_) return memory_.reset(), true;
    if (!gpuSurface_) return false;
    g_.gpu().end(gpuSurface_);
    return gpuSurface_->readPixels(memoryInfo(pw_, ph_), into.data, size_t(pw_) * 4, 0, 0);
}

}  // namespace lockview
