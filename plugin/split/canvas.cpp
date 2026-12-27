#include "canvas.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <unistd.h>

#include <algorithm>
#include <utility>
#include <cstring>

namespace split {

namespace {

constexpr size_t kHistory = 8;   // paints a buffer can catch up from (the core's CANVAS_HISTORY)
constexpr size_t kBuffers = 3;

struct Ext {
    PFNEGLCREATEIMAGEKHRPROC createImage;
    PFNEGLDESTROYIMAGEKHRPROC destroyImage;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTexture;
    PFNEGLCREATESYNCKHRPROC createSync;
    PFNEGLDESTROYSYNCKHRPROC destroySync;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC dupFence;
    PFNEGLWAITSYNCKHRPROC waitSync;
} ext;
template <class F> bool load(F &f, const char *name) { return (f = reinterpret_cast<F>(eglGetProcAddress(name))) != nullptr; }

Canvases *all = nullptr;  // (ms_host's functions have no place for it)
EGLDisplay display = EGL_NO_DISPLAY;
constexpr EGLint kContext[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};

GLuint textureOf(EGLImageKHR image) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    ext.imageTexture(GL_TEXTURE_2D, image);
    for (GLenum p : {GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR);
    for (GLenum p : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D, p, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    return t;
}

std::vector<ms_rect> wholeOf(int32_t w, int32_t h) { return {ms_rect{0, 0, w, h}}; }

}  // namespace

bool Canvases::up(ms_host &host, const ms_module &module, const std::string &node, std::vector<uint64_t> layouts, std::string &why) {
    host_ = &host, module_ = &module;
    const int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0 || !(gbm_ = gbm_create_device(fd))) return why = "can't open " + node + ": " + std::strerror(errno), false;
    display = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm_, nullptr);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr)) return why = "no EGL on " + node, false;
    dpy_ = display;
    const std::string have = eglQueryString(display, EGL_EXTENSIONS);
    for (const char *need : {"EGL_ANDROID_native_fence_sync", "EGL_EXT_image_dma_buf_import_modifiers", "EGL_KHR_surfaceless_context", "EGL_KHR_wait_sync"})
        if (have.find(need) == std::string::npos) return why = std::string("the driver lacks ") + need, false;
    if (!load(ext.createImage, "eglCreateImageKHR") || !load(ext.destroyImage, "eglDestroyImageKHR") || !load(ext.imageTexture, "glEGLImageTargetTexture2DOES") ||
        !load(ext.createSync, "eglCreateSyncKHR") || !load(ext.destroySync, "eglDestroySyncKHR") || !load(ext.dupFence, "eglDupNativeFenceFDANDROID") ||
        !load(ext.waitSync, "eglWaitSyncKHR"))
        return why = "the driver lacks a function", false;
    eglBindAPI(EGL_OPENGL_ES_API);
    ctx_ = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, kContext);
    if (ctx_ == EGL_NO_CONTEXT || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx_)) return why = "no GL context", false;
    // One plane each: a buffer is one descriptor (the compressed layouts have more).
    for (uint64_t m : layouts)
        if (m == DRM_FORMAT_MOD_LINEAR || gbm_device_get_format_modifier_plane_count(gbm_, GBM_FORMAT_ABGR8888, m) == 1) layouts_.push_back(m);
    if (layouts_.empty()) return why = "no layout both can use", false;
    return true;
}

void Canvases::fill(ms_host &h) {
    all = this;
    send_size_ = h.canvas_size;
    h.canvas_size = [](void *, ms_handle n, int32_t w, int32_t ht, uint32_t flags) { return all->size(n, w, ht, flags); };
    h.canvas_damage = [](void *, ms_handle n, const ms_rect *r) { return all->damage(n, r); };
    h.canvas_async = [](void *, ms_handle n, uint32_t on) { return all->async(n, on != 0); };
    h.canvas_ready = [](void *, ms_handle n, uint32_t texture, uint64_t sync) { return all->ready(n, texture, sync); };
    // What such a canvas draws of the screen behind it is not here: it is drawn over nothing, and the
    // core never hears that it is one.
    h.canvas_backdrop = [](void *, ms_handle n, const ms_rect *extent, int32_t) {
        Canvas &c = all->canvases_[n];
        if (c.compose != (extent != nullptr)) c.compose = extent != nullptr, c.whole = true;
        return 1;
    };
    h.gl_proc = [](void *, const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); };
    h.gl_make_current = [](void *) { return int(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, all->ctx_)); };
    h.gl_worker_context = [](void *) -> uint64_t {
        const EGLContext c = eglCreateContext(display, EGL_NO_CONFIG_KHR, all->ctx_, kContext);
        if (c == EGL_NO_CONTEXT) return 0;
        all->workers_[all->nextWorker_] = c;
        return all->nextWorker_++;
    };
    // (On the worker's own thread, which was started after the map had it.)
    h.gl_worker_bind = [](void *, uint64_t w) {
        eglBindAPI(EGL_OPENGL_ES_API);
        const auto it = all->workers_.find(w);
        return int(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, it == all->workers_.end() ? EGL_NO_CONTEXT : it->second));
    };
    h.gl_worker_destroy = [](void *, uint64_t w) {
        if (const auto it = all->workers_.find(w); it != all->workers_.end()) {
            eglDestroyContext(display, it->second);
            all->workers_.erase(it);
        }
    };
}

// ---------- buffers ----------

bool Canvases::make(ms_handle node, Canvas &c) {
    gbm_bo *bo = gbm_bo_create_with_modifiers2(gbm_, uint32_t(c.w), uint32_t(c.h), GBM_FORMAT_ABGR8888, layouts_.data(), unsigned(layouts_.size()), GBM_BO_USE_RENDERING);
    if (!bo) return false;
    const uint64_t layout = gbm_bo_get_modifier(bo);
    const uint32_t stride = gbm_bo_get_stride(bo), offset = gbm_bo_get_offset(bo, 0);
    const int fd = gbm_bo_get_plane_count(bo) == 1 ? gbm_bo_get_fd_for_plane(bo, 0) : -1;
    gbm_bo_destroy(bo);  // the descriptor keeps the memory
    if (fd < 0) return false;
    const EGLint a[] = {EGL_WIDTH, c.w, EGL_HEIGHT, c.h, EGL_LINUX_DRM_FOURCC_EXT, EGLint(DRM_FORMAT_ABGR8888),
                        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLint(offset), EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLint(stride),
                        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLint(layout & 0xffffffff), EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLint(layout >> 32), EGL_NONE};
    Buffer b;
    b.image = ext.createImage(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a);
    bool ok = b.image != EGL_NO_IMAGE_KHR;
    if (ok) {
        b.texture = textureOf(b.image);
        glGenFramebuffers(1, &b.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, b.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b.texture, 0);
        ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (ok) {
        b.id = nextId_++;
        host_->canvas_buffer(host_->ctx, node, b.id, fd, stride, offset, layout);
        c.buffers.push_back(b);
    } else {
        drop(b);
    }
    ::close(fd);
    return ok;
}

void Canvases::drop(Buffer &b) {
    if (b.fbo) glDeleteFramebuffers(1, &b.fbo);
    if (b.texture) glDeleteTextures(1, &b.texture);
    if (b.image) ext.destroyImage(display, b.image);
    if (b.fence >= 0) ::close(b.fence);
    b = {};
}

// Everything of its size.
void Canvases::clear(Canvas &c) {
    for (Buffer &b : c.buffers) drop(b);
    c.buffers.clear();
    if (c.flyingSync) glDeleteSync(reinterpret_cast<GLsync>(c.flyingSync));
    c.flying = false, c.flyingSync = 0;
    c.newest = 0, c.waits = false, c.painted = false, c.whole = true;
    c.dirty.clear(), c.history.clear();
}

// The core may still be reading it: the GPU waits, not we.
void Canvases::waitFor(int &fence) {
    if (fence < 0) return;
    const EGLint a[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fence, EGL_NONE};
    const EGLSyncKHR s = ext.createSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, a);
    if (s == EGL_NO_SYNC_KHR) {
        ::close(fence);
    } else {  // (it has the descriptor)
        ext.waitSync(display, s, 0);
        ext.destroySync(display, s);
    }
    fence = -1;
}

bool Canvases::picture(ms_handle node, const ms_shared_texture &s) {
    unpicture(node);
    static constexpr EGLint kFd[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
    static constexpr EGLint kOffset[] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
    static constexpr EGLint kPitch[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
    static constexpr EGLint kLow[] = {EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
    static constexpr EGLint kHigh[] = {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
    std::vector<EGLint> a{EGL_WIDTH, s.width, EGL_HEIGHT, s.height, EGL_LINUX_DRM_FOURCC_EXT, EGLint(s.fourcc)};
    for (uint32_t k = 0; k < std::min(s.planes, 4u); ++k) {
        a.insert(a.end(), {kFd[k], s.fd[k], kOffset[k], EGLint(s.offset[k]), kPitch[k], EGLint(s.stride[k])});
        if (s.modifier != DRM_FORMAT_MOD_INVALID) a.insert(a.end(), {kLow[k], EGLint(s.modifier & 0xffffffff), kHigh[k], EGLint(s.modifier >> 32)});
    }
    a.push_back(EGL_NONE);
    int fence = s.fence;
    waitFor(fence);
    Picture p;
    p.image = ext.createImage(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a.data());
    if (p.image == EGL_NO_IMAGE_KHR) return false;
    p.t.texture = textureOf(p.image);
    p.t.format = GL_RGBA8, p.t.width = s.width, p.t.height = s.height;
    pictures_[node] = p;
    return true;
}
bool Canvases::picture(ms_handle node, ms_texture &t) const {
    const auto it = pictures_.find(node);
    if (it == pictures_.end()) return false;
    t = it->second.t;
    return true;
}
void Canvases::unpicture(ms_handle node) {
    const auto it = pictures_.find(node);
    if (it == pictures_.end()) return;
    glDeleteTextures(1, &it->second.t.texture);
    ext.destroyImage(display, it->second.image);
    pictures_.erase(it);
}

int Canvases::finish() {
    const EGLSyncKHR s = ext.createSync(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
    glFlush();  // it has a descriptor once it is submitted
    int fd = -1;
    if (s != EGL_NO_SYNC_KHR) {
        fd = ext.dupFence(display, s);
        ext.destroySync(display, s);
    }
    if (fd < 0) glFinish();
    return fd;
}

// ---------- what the plugin and the core say of a canvas ----------

int Canvases::size(ms_handle node, int32_t w, int32_t h, uint32_t flags) {
    if (w < 1 || h < 1 || w > 8192 || h > 8192) return 0;
    Canvas &c = canvases_[node];
    const bool opaque = flags & 1u;
    if (c.w == w && c.h == h && c.opaque == opaque) return 1;
    if (c.w != w || c.h != h) clear(c);
    c.w = w, c.h = h, c.opaque = opaque;
    return send_size_(host_->ctx, node, w, h, flags);
}

int Canvases::damage(ms_handle node, const ms_rect *r) {
    const auto it = canvases_.find(node);
    if (it == canvases_.end() || it->second.w <= 0) return 0;
    Canvas &c = it->second;
    if (!r || r->w < 0 || r->h < 0) {
        c.whole = true;
        c.hard = c.hard || r;
        return 1;
    }
    const int32_t x0 = std::clamp(r->x, 0, c.w), y0 = std::clamp(r->y, 0, c.h);
    const int32_t x1 = int32_t(std::clamp<int64_t>(int64_t(r->x) + r->w, 0, c.w)), y1 = int32_t(std::clamp<int64_t>(int64_t(r->y) + r->h, 0, c.h));
    if (x1 > x0 && y1 > y0 && !c.whole) c.dirty.push_back({x0, y0, x1 - x0, y1 - y0});
    return 1;
}

int Canvases::async(ms_handle node, bool on) {
    const auto it = canvases_.find(node);
    if (it == canvases_.end()) return 0;
    it->second.async = on;
    return 1;
}

void Canvases::gone(ms_handle node) {
    const auto it = canvases_.find(node);
    if (it == canvases_.end()) return;
    clear(it->second);
    canvases_.erase(it);
}

void Canvases::shown(ms_handle node, uint32_t shown, uint32_t freed, int fence) {
    const auto it = canvases_.find(node);
    if (it == canvases_.end()) return;
    Canvas &c = it->second;
    for (Buffer &b : c.buffers)
        if (freed && b.id == freed) {
            b.out = false;
            if (b.fence >= 0) ::close(b.fence);
            b.fence = fence >= 0 ? fcntl(fence, F_DUPFD_CLOEXEC, 5) : -1;
        }
    if (shown == c.newest) c.waits = false;
}

// ---------- painting ----------

bool Canvases::paint() {
    std::vector<ms_handle> due;
    for (auto &[node, c] : canvases_)
        if (c.w > 0 && !c.flying && !c.waits && (c.whole || !c.dirty.empty() || !c.painted)) due.push_back(node);
    for (ms_handle node : due) paintOne(node);
    return std::exchange(sent_, false);
}

bool Canvases::paintOne(ms_handle node) {
    auto it = canvases_.find(node);
    if (it == canvases_.end()) return false;
    Canvas *c = &it->second;
    auto free = std::find_if(c->buffers.begin(), c->buffers.end(), [](const Buffer &b) { return !b.out; });
    if (free == c->buffers.end()) {
        if (c->buffers.size() >= kBuffers) return false;
        if (!make(node, *c)) {
            const std::string m = "canvas " + std::to_string(c->w) + "x" + std::to_string(c->h) + ": no buffer";
            host_->log(host_->ctx, 1, ms_str{m.data(), m.size()});
            c->whole = false, c->painted = true, c->dirty.clear();  // (not again and again)
            return false;
        }
        free = c->buffers.end() - 1;
    }
    Buffer b = *free;
    waitFor(free->fence);
    // Since this buffer was the newest; or it can't be told: all of it.
    const bool reaches = b.age > 0 && c->painted && !c->history.empty() && c->history.front().first <= b.age + 1;
    const bool whole = c->whole || !reaches;
    std::vector<ms_rect> rects;
    if (whole) {
        rects = wholeOf(c->w, c->h);
    } else {
        for (const auto &[g, r] : c->history)
            if (g > b.age) rects.insert(rects.end(), r.begin(), r.end());
        rects.insert(rects.end(), c->dirty.begin(), c->dirty.end());
    }
    // What the core has to draw anew. (A buffer's first paint can differ by a shade anywhere.)
    std::vector<ms_rect> changed = c->whole || !c->painted || b.age == 0 ? wholeOf(c->w, c->h) : c->dirty;
    const bool compose = c->compose, async = c->async && !compose && c->painted;
    c->dirty.clear();
    c->whole = false;

    ms_canvas_target t{};
    t.fbo = async ? 0 : b.fbo;
    t.texture = b.texture;
    t.format = GL_RGBA8;
    t.fresh = async ? whole : b.age == 0;
    t.width = c->w, t.height = c->h;
    t.ndamage = uint32_t(rects.size());
    t.damage = rects.data();
    if (async) {
        t.reserved = MS_CANVAS_ASYNC;
        // Behind it: what the core was still reading, and a new buffer's making.
        t.wait_sync = uint64_t(uintptr_t(glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0)));
        glFlush();
        c->flying = true;
        c->flyingId = b.id;
        c->flyingRects = std::move(changed);
        c->flyingSync = t.wait_sync;
        module_->canvas_paint(module_->self, node, &t);
        return true;
    }
    auto bind = [&] {
        glBindFramebuffer(GL_FRAMEBUFFER, b.fbo);
        glViewport(0, 0, t.width, t.height);
        glDisable(GL_SCISSOR_TEST);
    };
    bind();
    if (compose) t.reserved = MS_CANVAS_RECORD;
    module_->canvas_paint(module_->self, node, &t);
    if (compose && module_->canvas_compose) {
        bind();
        t.reserved = 0;
        ms_canvas_backdrop none{};
        none.changed = 1;
        module_->canvas_compose(module_->self, node, &t, &none);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // (The plugin may have resized or destroyed it meanwhile.)
    if ((it = canvases_.find(node)) == canvases_.end()) return false;
    c = &it->second;
    free = std::find_if(c->buffers.begin(), c->buffers.end(), [&](const Buffer &o) { return o.id == b.id; });
    if (free == c->buffers.end()) return false;
    show(node, *c, *free, std::move(changed));
    return true;
}

void Canvases::show(ms_handle node, Canvas &c, Buffer &b, std::vector<ms_rect> rects) {
    ++c.generation;
    if (rects.size() == 1 && rects[0].w == c.w && rects[0].h == c.h) c.history.clear();
    b.age = c.generation;
    b.out = true;
    c.newest = b.id;
    c.waits = true;
    c.painted = true;
    if (std::exchange(c.hard, false)) host_->canvas_show(host_->ctx, node, b.id, std::vector<ms_rect>{{0, 0, -1, -1}}.data(), 1);
    else host_->canvas_show(host_->ctx, node, b.id, rects.data(), uint32_t(rects.size()));
    c.history.emplace_back(c.generation, std::move(rects));
    while (c.history.size() > kHistory) c.history.pop_front();
    sent_ = true;
}

int Canvases::ready(ms_handle node, uint32_t texture, uint64_t sync) {
    const auto s = reinterpret_cast<GLsync>(uintptr_t(sync));
    if (s) {
        glWaitSync(s, 0, GL_TIMEOUT_IGNORED);  // on the GPU: finish()'s fence is behind it
        glDeleteSync(s);
    }
    const auto it = canvases_.find(node);
    if (it == canvases_.end() || !it->second.flying) return 0;
    Canvas &c = it->second;
    const auto b = std::find_if(c.buffers.begin(), c.buffers.end(), [&](const Buffer &o) { return o.id == c.flyingId; });
    if (b == c.buffers.end() || b->texture != texture) return 0;
    c.flying = false;
    if (c.flyingSync) glDeleteSync(reinterpret_cast<GLsync>(uintptr_t(std::exchange(c.flyingSync, 0))));
    show(node, c, *b, std::exchange(c.flyingRects, {}));
    return 1;
}

}  // namespace split
