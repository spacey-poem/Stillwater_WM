#include "gfx.hpp"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <GLES2/gl2ext.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace splitlab {

namespace {
template <class F>
F proc(const char *name) {
    return reinterpret_cast<F>(eglGetProcAddress(name));
}
int64_t clockNs(clockid_t id) {
    timespec t{};
    clock_gettime(id, &t);
    return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}
}  // namespace

int64_t nowNs() { return clockNs(CLOCK_MONOTONIC); }
int64_t threadCpuNs() { return clockNs(CLOCK_THREAD_CPUTIME_ID); }

std::string defaultNode() {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string first;
    for (const auto &e : fs::directory_iterator("/sys/class/drm", ec)) {
        const std::string name = e.path().filename();
        const size_t dash = name.find('-');
        if (name.rfind("renderD", 0) == 0 && (first.empty() || name < first)) first = name;
        if (name.rfind("card", 0) != 0 || dash == std::string::npos) continue;
        std::string status;
        std::ifstream(e.path() / "status") >> status;
        if (status != "connected") continue;
        for (const auto &r : fs::directory_iterator("/sys/class/drm/" + name.substr(0, dash) + "/device/drm", ec))
            if (const std::string n = r.path().filename(); n.rfind("renderD", 0) == 0) return "/dev/dri/" + n;
    }
    return first.empty() ? "" : "/dev/dri/" + first;
}

bool Egl::finish() {
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
    for (const char *need : {"EGL_ANDROID_native_fence_sync", "EGL_EXT_image_dma_buf_import_modifiers", "EGL_KHR_surfaceless_context"})
        if (!ext || !std::strstr(ext, need)) {
            std::fprintf(stderr, "split-lab: this driver lacks %s\n", need);
            return false;
        }
    return true;
}

bool Egl::upGbm(const std::string &renderNode) {
    node = renderNode;
    gbmFd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (gbmFd < 0 || !(gbm = gbm_create_device(gbmFd))) {
        std::fprintf(stderr, "split-lab: can't open %s\n", node.c_str());
        return false;
    }
    dpy = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, nullptr);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attr);
    return ctx != EGL_NO_CONTEXT && finish() && current();
}

bool Egl::upWayland(void *wl) {
    dpy = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, wl, nullptr);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint want[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8,
                           EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(dpy, want, &config, 1, &n) || n < 1) return false;
    const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, attr);
    if (ctx == EGL_NO_CONTEXT || !finish()) return false;
    // The GPU this display draws on: the painter's and the buffers' too.
    auto queryDisplay = proc<PFNEGLQUERYDISPLAYATTRIBEXTPROC>("eglQueryDisplayAttribEXT");
    auto queryDevice = proc<PFNEGLQUERYDEVICESTRINGEXTPROC>("eglQueryDeviceStringEXT");
    EGLAttrib dev = 0;
    const char *path = nullptr;
    if (queryDisplay && queryDevice && queryDisplay(dpy, EGL_DEVICE_EXT, &dev))
        path = queryDevice(reinterpret_cast<EGLDeviceEXT>(dev), 0x3377 /* EGL_DRM_RENDER_NODE_FILE_EXT */);
    node = path ? path : defaultNode();
    gbmFd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    return gbmFd >= 0 && (gbm = gbm_create_device(gbmFd));
}

EGLContext Egl::shared() const {
    const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    return eglCreateContext(dpy, config ? config : EGL_NO_CONFIG_KHR, ctx, attr);
}

void Egl::down() {
    if (dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        eglTerminate(dpy);
    }
    if (gbm) gbm_device_destroy(gbm);
    if (gbmFd >= 0) close(gbmFd);
    *this = Egl{};
}

void DmaBuf::closeFds() {
    for (int &f : fd) {
        if (f >= 0) close(f);
        f = -1;
    }
}

gbm_bo *allocate(const Egl &egl, int w, int h, DmaBuf &out) {
    // The layouts GL can draw into (not the external-only ones).
    std::vector<uint64_t> mods;
    if (auto query = proc<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>("eglQueryDmaBufModifiersEXT")) {
        EGLint n = 0;
        query(egl.dpy, DRM_FORMAT_ABGR8888, 0, nullptr, nullptr, &n);
        std::vector<EGLuint64KHR> all(size_t(std::max(n, 0)));
        std::vector<EGLBoolean> external(all.size());
        if (n > 0) query(egl.dpy, DRM_FORMAT_ABGR8888, n, all.data(), external.data(), &n);
        for (EGLint i = 0; i < n; ++i)
            if (!external[size_t(i)]) mods.push_back(all[size_t(i)]);
    }
    gbm_bo *bo = nullptr;
    if (!mods.empty())
        bo = gbm_bo_create_with_modifiers2(egl.gbm, uint32_t(w), uint32_t(h), DRM_FORMAT_ABGR8888, mods.data(), unsigned(mods.size()), GBM_BO_USE_RENDERING);
    if (!bo) bo = gbm_bo_create(egl.gbm, uint32_t(w), uint32_t(h), DRM_FORMAT_ABGR8888, GBM_BO_USE_RENDERING);
    if (!bo) return nullptr;
    out.width = w, out.height = h, out.fourcc = DRM_FORMAT_ABGR8888;
    out.modifier = gbm_bo_get_modifier(bo);
    out.planes = uint32_t(std::clamp(gbm_bo_get_plane_count(bo), 1, 4));
    for (uint32_t i = 0; i < out.planes; ++i) {
        out.fd[i] = gbm_bo_get_fd_for_plane(bo, int(i));
        out.stride[i] = gbm_bo_get_stride_for_plane(bo, int(i));
        out.offset[i] = gbm_bo_get_offset(bo, int(i));
    }
    return bo;
}

void freeBo(gbm_bo *bo) {
    if (bo) gbm_bo_destroy(bo);
}

GLuint import(const Egl &egl, const DmaBuf &b, EGLImageKHR *image) {
    static const EGLint kFd[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
    static const EGLint kOff[] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
    static const EGLint kPitch[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
    static const EGLint kLo[] = {EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
    static const EGLint kHi[] = {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
    std::vector<EGLint> a{EGL_WIDTH, b.width, EGL_HEIGHT, b.height, EGL_LINUX_DRM_FOURCC_EXT, EGLint(b.fourcc)};
    for (uint32_t i = 0; i < b.planes; ++i) {
        a.insert(a.end(), {kFd[i], b.fd[i], kOff[i], EGLint(b.offset[i]), kPitch[i], EGLint(b.stride[i])});
        if (b.modifier != DRM_FORMAT_MOD_INVALID) a.insert(a.end(), {kLo[i], EGLint(b.modifier & 0xffffffff), kHi[i], EGLint(b.modifier >> 32)});
    }
    a.push_back(EGL_NONE);
    auto create = proc<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
    auto target = proc<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>("glEGLImageTargetTexture2DOES");
    *image = create(egl.dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a.data());
    if (*image == EGL_NO_IMAGE_KHR) return 0;
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    target(GL_TEXTURE_2D, *image);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return glGetError() == GL_NO_ERROR ? t : 0;
}

void dropImage(const Egl &egl, EGLImageKHR image) {
    if (image != EGL_NO_IMAGE_KHR) proc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR")(egl.dpy, image);
}

GLuint plainTexture(int w, int h) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

GLuint fboFor(GLuint tex) {
    GLuint f = 0;
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) std::fprintf(stderr, "split-lab: a texture can't be drawn into\n");
    return f;
}

int fenceFd(const Egl &egl) {
    static auto create = proc<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR");
    static auto destroy = proc<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR");
    static auto dup = proc<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>("eglDupNativeFenceFDANDROID");
    const EGLSyncKHR s = create(egl.dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    glFlush();  // the fence has a descriptor only once it's submitted
    if (s == EGL_NO_SYNC_KHR) return -1;
    const int fd = dup(egl.dpy, s);
    destroy(egl.dpy, s);
    return fd;
}

bool gpuWait(const Egl &egl, int fd) {
    static auto create = proc<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR");
    static auto destroy = proc<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR");
    static auto wait = proc<PFNEGLWAITSYNCKHRPROC>("eglWaitSyncKHR");
    if (fd < 0) return true;
    const EGLint attr[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE};
    const EGLSyncKHR s = create(egl.dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
    if (s == EGL_NO_SYNC_KHR) {
        close(fd);
        return false;
    }
    const bool ok = wait(egl.dpy, s, 0);
    destroy(egl.dpy, s);
    return ok;
}

int64_t signalledAt(int fd) {
    sync_fence_info fences[16] = {};
    sync_file_info info{};
    info.num_fences = 16;
    info.sync_fence_info = reinterpret_cast<uint64_t>(fences);
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0) return -1;
    if (info.status == 0) return 0;
    int64_t t = 0;
    for (uint32_t i = 0; i < info.num_fences && i < 16; ++i) t = std::max(t, int64_t(fences[i].timestamp_ns));
    return t ? t : -1;
}

}  // namespace splitlab
