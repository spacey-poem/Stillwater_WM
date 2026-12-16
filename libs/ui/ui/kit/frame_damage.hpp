#pragma once

#include "include/core/SkCanvas.h"
#include "include/core/SkPicture.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkBBHFactory.h"
#include "include/core/SkRegion.h"
#include "include/core/SkSurface.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace stillwater::ui::kit {

class FrameDamage {
public:
    static constexpr int kTileSize = 32;

    FrameDamage();
    ~FrameDamage();

    // Start recording a frame of the given logical dimensions and scale factor.
    // Returns the recording canvas (logical coordinates).
    SkCanvas *begin(float logicalW, float logicalH, float scale);

    // Concludes recording, plays back into hashing canvas, computes tile diffs and repaint region.
    // bufferAge is passed from EGL_BUFFER_AGE_EXT (0 if full repaint or unknown).
    const SkRegion &end(int bufferAge);

    // Paints the recorded picture into surface, clipped to repaint.
    // Fills damageRects with EGL bottom-left damage rectangles {x, y_bl, w, h}.
    // Returns true if content was painted, false if repaint region was empty.
    bool paint(SkSurface *surface, std::vector<int> &damageRects);

    // The last recorded frame (logical coordinates), e.g. to replay it as a transition's old content.
    sk_sp<SkPicture> lastPicture() const { return picture_; }

    // Invalidate state to force full window repaint on the next frame.
    void invalidate();

    // The device pixel dimensions of the current frame.
    int deviceWidth() const { return deviceW_; }
    int deviceHeight() const { return deviceH_; }
    int cols() const { return cols_; }
    int rows() const { return rows_; }

    // Whether partial repaint is enabled (MYSHELL_KIT_PARTIAL != 0).
    bool enabled() const { return enabled_; }

    // Access to current and previous tile hashes (useful for tests).
    const std::vector<uint64_t> &currentHashes() const { return currentTileHashes_; }
    const std::vector<uint64_t> &previousHashes() const { return prevTileHashes_; }
    const SkRegion &repaintRegion() const { return repaint_; }
    const SkRegion &frameDamageRegion() const { return frameDamage_; }

    // Static helper to flip SkIRect to EGL bottom-left rect {x, y_bl, w, h}.
    static void flipToEgl(const SkIRect &r, int surfaceH, int out[4]) {
        out[0] = r.fLeft;
        out[1] = surfaceH - r.fBottom;
        out[2] = r.width();
        out[3] = r.height();
    }

private:
    bool enabled_ = true;
    bool forceFull_ = true;
    float logicalW_ = 0;
    float logicalH_ = 0;
    float scale_ = 1.0f;
    int deviceW_ = 0;
    int deviceH_ = 0;
    int cols_ = 0;
    int rows_ = 0;

    SkRTreeFactory bbhFactory_;
    std::unique_ptr<SkPictureRecorder> recorder_;
    sk_sp<SkPicture> picture_;

    std::vector<uint64_t> currentTileHashes_;
    std::vector<uint64_t> prevTileHashes_;
    SkRegion frameDamage_;
    SkRegion repaint_;
    std::vector<SkRegion> history_; // Keep ~4 frames of damage history
};

}  // namespace stillwater::ui::kit
