#pragma once

#include "include/core/SkImage.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkRect.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkSurface.h"

#include <string>
#include <unordered_map>

class SkCanvas;

namespace settings {

class EdgeRim {
public:
    struct Params {
        float ringPx = 1.5f;
        float specular = 0.55f;
        float shininess = 5.0f;
        float backLight = 0.35f;
        float lift = 0.16f;
        float bloomStrength = 0.25f;
        float bloomPx = 5.0f;
        float bloomTail = 0.5f;
        float bloomBack = 1.0f;
        float bloomReflect = 1.0f;
        bool bloomAllSides = false;
        float toLightX = 0.0f;
        float toLightY = -1.0f;
        float lensBandPx = 14.0f;
        float lensBendPx = 10.0f;
        float lensCurve = 2.2f;
        bool lensRgbSplit = false;
    };

    // Reads the canvas's surface under `rr` (logical px) into this key's blurred 2D backdrop.
    void gather(SkCanvas *c, const std::string &key, const SkRRect &rr);
    // Draws the subtle glass ring (lens-bent transmissive + reflection) and bloom.
    void ring(SkCanvas *c, const std::string &key, const SkRRect &rr, float alpha, const Params &params);
    // Drops cached backdrops whose key wasn't used since the last call.
    void sweep();

private:
    struct Strip {
        sk_sp<SkSurface> surf;
        sk_sp<SkImage> blurred;
        SkIRect area;
        SkMatrix matrix;
        int w = 0, h = 0;
        bool used = false;
    };
    std::unordered_map<std::string, Strip> strips_;
};

}  // namespace settings
