// What a lock screen is drawn on: a GPU surface offscreen (EGL without a display, as Mesa has it), or, where
// there is none, plain memory. Either way a frame ends in one of the monitor's buffers, which the lock maps
// into the compositor as they are.
#pragma once

#include "ui/skia_gpu.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace lockview {

struct Buffer {
    int fd = -1;
    void *data = nullptr;
    size_t size = 0;
    bool busy = false;  // the lock's
    Buffer() = default;
    Buffer(const Buffer &) = delete;
    Buffer &operator=(const Buffer &) = delete;
    ~Buffer() { drop(); }
    bool make(int pw, int ph);  // sealed against resizing
    void drop();
};

class Graphics {
public:
    Graphics();
    ~Graphics();
    stillwater::ui::Gpu &gpu() { return *gpu_; }
    bool onGpu() const { return context_ != nullptr; }

private:
    void *egl_ = nullptr, *context_ = nullptr;
    std::unique_ptr<stillwater::ui::Gpu> gpu_;
};

// One monitor's.
class Target {
public:
    explicit Target(Graphics &g) : g_(g) {}
    ~Target() { drop(); }
    void resize(int pw, int ph);
    SkSurface *begin(Buffer &into);  // null: it can't be drawn
    bool end(Buffer &into);          // the frame is in `into`

private:
    void drop();
    Graphics &g_;
    uint32_t texture_ = 0, fbo_ = 0;
    int pw_ = 0, ph_ = 0;
    bool fresh_ = true, cpu_ = false;
    SkSurface *gpuSurface_ = nullptr;
    sk_sp<SkSurface> memory_;
};

}  // namespace lockview
