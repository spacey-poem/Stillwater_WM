#pragma once

#include <GLES2/gl2.h>
#include <cstdint>

namespace files {

class VideoSurface {
public:
    VideoSurface() = default;
    ~VideoSurface() { destroy(); }

    void resize(int w, int h) {
        if (w <= 0 || h <= 0) return;
        if (w == w_ && h == h_ && fbo_ != 0) return;
        destroy();
        w_ = w;
        h_ = h;

        glGenTextures(1, &tex_);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0);

        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void destroy() {
        if (fbo_) {
            glDeleteFramebuffers(1, &fbo_);
            fbo_ = 0;
        }
        if (tex_) {
            glDeleteTextures(1, &tex_);
            tex_ = 0;
        }
        w_ = 0;
        h_ = 0;
    }

    uint32_t fbo() const { return fbo_; }
    uint32_t texture() const { return tex_; }
    int width() const { return w_; }
    int height() const { return h_; }
    bool ready() const { return fbo_ != 0 && tex_ != 0; }

private:
    uint32_t fbo_ = 0;
    uint32_t tex_ = 0;
    int w_ = 0;
    int h_ = 0;
};

} // namespace files
