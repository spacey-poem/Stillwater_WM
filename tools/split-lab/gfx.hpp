// EGL, dmabufs and fences: what both sides of the split need.
#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>

#include <cstdint>
#include <string>
#include <vector>

struct gbm_device;
struct gbm_bo;

namespace splitlab {

int64_t nowNs();        // CLOCK_MONOTONIC: the kernel's fence timestamps are on it too
int64_t threadCpuNs();  // this thread's CPU time

// A GL context on a render node (GBM) or on a Wayland display.
struct Egl {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLConfig config = nullptr;  // Wayland only (none on GBM: no surfaces)
    gbm_device *gbm = nullptr;   // where dmabufs are allocated
    int gbmFd = -1;
    std::string node;

    bool upGbm(const std::string &renderNode);
    bool upWayland(void *wlDisplay);
    EGLContext shared() const;  // another context sharing textures and syncs
    bool current(EGLSurface s = EGL_NO_SURFACE) const { return eglMakeCurrent(dpy, s, s, ctx); }
    void down();

private:
    bool finish();
};

// The render node of the card with a monitor on it (the session's), else the first.
std::string defaultNode();

// A dmabuf as it goes over the socket (its fds travel beside it).
struct DmaBuf {
    int32_t width = 0, height = 0;
    uint32_t fourcc = 0, planes = 0;
    uint64_t modifier = 0;
    uint32_t stride[4] = {}, offset[4] = {};
    int fd[4] = {-1, -1, -1, -1};
    void closeFds();
};
// Allocated by the core, which so decides how much there is and keeps it whatever the painter does.
gbm_bo *allocate(const Egl &egl, int w, int h, DmaBuf &out);
void freeBo(gbm_bo *bo);
// The dmabuf as a texture of the current context; 0: the driver refused it.
GLuint import(const Egl &egl, const DmaBuf &b, EGLImageKHR *image);
void dropImage(const Egl &egl, EGLImageKHR image);

GLuint plainTexture(int w, int h);
GLuint fboFor(GLuint tex);

// Fences as file descriptors (Android native fences: sync_file).
int fenceFd(const Egl &egl);                  // everything submitted so far; flushes. -1: failed
bool gpuWait(const Egl &egl, int fd);         // the GPU waits for it before what comes next; takes the fd
int64_t signalledAt(int fd);                  // when the GPU got there (nowNs' clock); 0: not yet; -1: error

}  // namespace splitlab
