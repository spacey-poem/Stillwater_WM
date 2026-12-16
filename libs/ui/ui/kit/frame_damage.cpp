#include "ui/kit/frame_damage.hpp"

#include "include/core/SkBlender.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkData.h"
#include "include/core/SkDrawable.h"
#include "include/core/SkFlattenable.h"
#include "include/core/SkImageFilter.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPathEffect.h"
#include "include/core/SkRRect.h"
#include "include/core/SkRSXform.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSerialProcs.h"
#include "include/core/SkShader.h"
#include "include/core/SkTextBlob.h"
#include "include/core/SkTypeface.h"
#include "include/core/SkVertices.h"
#include "include/utils/SkNoDrawCanvas.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace stillwater::ui::kit {

namespace {

static bool isPartialEnabled() {
    static const bool on = [] {
        const char *v = std::getenv("MYSHELL_KIT_PARTIAL");
        if (v && (std::strcmp(v, "0") == 0 || std::strcmp(v, "false") == 0 || std::strcmp(v, "no") == 0)) {
            return false;
        }
        return true;
    }();
    return on;
}

inline uint64_t mix64(uint64_t a, uint64_t b) {
    uint64_t h = a ^ (b * 0xbf58476d1ce4e5b9ULL);
    h ^= h >> 31;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 32;
    return h;
}

static inline uint64_t hashData(const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    uint64_t h = 0xcbf29ce484222325ULL;
    while (len >= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        h = mix64(h, v);
        p += 8;
        len -= 8;
    }
    if (len > 0) {
        uint64_t v = 0;
        std::memcpy(&v, p, len);
        h = mix64(h, v);
    }
    return h;
}

class Hasher {
public:
    uint64_t hash = 0xcbf29ce484222325ULL;

    void addU64(uint64_t v) {
        hash = mix64(hash, v);
    }
    void addU32(uint32_t v) {
        addU64(static_cast<uint64_t>(v));
    }
    void addI32(int32_t v) {
        addU64(static_cast<uint64_t>(static_cast<uint32_t>(v)));
    }
    void addF32(float f) {
        uint32_t u;
        std::memcpy(&u, &f, sizeof(u));
        if ((u & 0x7fffffff) == 0) u = 0;
        addU32(u);
    }
    void addF64(double d) {
        uint64_t u;
        std::memcpy(&u, &d, sizeof(u));
        if ((u & 0x7fffffffffffffffULL) == 0) u = 0;
        addU64(u);
    }
    void addBytes(const void *data, size_t len) {
        if (!data || len == 0) return;
        addU64(hashData(data, len));
    }
    void addRect(const SkRect &r) {
        addF32(r.fLeft); addF32(r.fTop); addF32(r.fRight); addF32(r.fBottom);
    }
    void addRRect(const SkRRect &rr) {
        addRect(rr.rect());
        for (int i = 0; i < 4; ++i) {
            auto pt = rr.radii(static_cast<SkRRect::Corner>(i));
            addF32(pt.fX); addF32(pt.fY);
        }
    }
    void addMatrix(const SkMatrix &m) {
        for (int i = 0; i < 9; ++i) addF32(m[i]);
    }
};

struct SerializationCache {
    SkSerialProcs procs;
    std::unordered_map<const void *, uint64_t> effectHashes;
    std::unordered_map<const SkTextBlob *, uint64_t> textBlobHashes;

    SerializationCache() {
        procs.fImageProc = [](SkImage *img, void *) -> sk_sp<const SkData> {
            if (!img) return nullptr;
            uint32_t id = img->uniqueID();
            return SkData::MakeWithCopy(&id, sizeof(id));
        };
        procs.fTypefaceProc = [](SkTypeface *tf, void *) -> sk_sp<const SkData> {
            if (!tf) return nullptr;
            uint32_t id = tf->uniqueID();
            return SkData::MakeWithCopy(&id, sizeof(id));
        };
    }

    void reset() {
        effectHashes.clear();
        textBlobHashes.clear();
    }

    uint64_t hashEffect(const SkFlattenable *f) {
        if (!f) return 0;
        auto it = effectHashes.find(f);
        if (it != effectHashes.end()) return it->second;

        sk_sp<SkData> data = f->serialize(&procs);
        uint64_t h = 0xcbf29ce484222325ULL;
        if (data && data->size() > 0) {
            h = hashData(data->data(), data->size());
        }
        effectHashes[f] = h;
        return h;
    }

    uint64_t hashTextBlob(const SkTextBlob *blob) {
        if (!blob) return 0;
        auto it = textBlobHashes.find(blob);
        if (it != textBlobHashes.end()) return it->second;

        sk_sp<SkData> data = blob->serialize(procs);
        uint64_t h = 0xcbf29ce484222325ULL;
        if (data && data->size() > 0) {
            h = hashData(data->data(), data->size());
        }
        textBlobHashes[blob] = h;
        return h;
    }
};

void hashPaint(Hasher &h, const SkPaint *paint, SerializationCache &cache) {
    if (!paint) {
        h.addU64(0ULL);
        return;
    }
    h.addU64(1ULL);
    auto c = paint->getColor4f();
    h.addF32(c.fR); h.addF32(c.fG); h.addF32(c.fB); h.addF32(c.fA);
    h.addU32(static_cast<uint32_t>(paint->getStyle()));
    h.addU32(paint->isAntiAlias() ? 1 : 0);
    h.addU32(paint->isDither() ? 1 : 0);
    h.addF32(paint->getStrokeWidth());
    h.addF32(paint->getStrokeMiter());
    h.addU32(static_cast<uint32_t>(paint->getStrokeCap()));
    h.addU32(static_cast<uint32_t>(paint->getStrokeJoin()));
    h.addU32(static_cast<uint32_t>(paint->getBlendMode_or(SkBlendMode::kSrcOver)));

    h.addU64(cache.hashEffect(paint->getShader()));
    h.addU64(cache.hashEffect(paint->getColorFilter()));
    h.addU64(cache.hashEffect(paint->getImageFilter()));
    h.addU64(cache.hashEffect(paint->getMaskFilter()));
    h.addU64(cache.hashEffect(paint->getPathEffect()));
    h.addU64(cache.hashEffect(paint->getBlender()));
}

void hashPath(Hasher &h, const SkPath &path) {
    h.addU32(static_cast<uint32_t>(path.getFillType()));
    auto pts = path.points();
    h.addU64(static_cast<uint64_t>(pts.size()));
    if (!pts.empty()) h.addBytes(pts.data(), pts.size_bytes());
    auto verbs = path.verbs();
    h.addU64(static_cast<uint64_t>(verbs.size()));
    if (!verbs.empty()) h.addBytes(verbs.data(), verbs.size_bytes());
    auto conics = path.conicWeights();
    h.addU64(static_cast<uint64_t>(conics.size()));
    if (!conics.empty()) h.addBytes(conics.data(), conics.size_bytes());
}

void hashSampling(Hasher &h, const SkSamplingOptions &s) {
    h.addI32(s.maxAniso);
    h.addU32(s.useCubic ? 1 : 0);
    if (s.useCubic) {
        h.addF32(s.cubic.B);
        h.addF32(s.cubic.C);
    } else {
        h.addU32(static_cast<uint32_t>(s.filter));
        h.addU32(static_cast<uint32_t>(s.mipmap));
    }
}

enum OpCode : uint32_t {
    kDrawPaint = 1,
    kDrawBehind,
    kDrawRect,
    kDrawRRect,
    kDrawDRRect,
    kDrawOval,
    kDrawArc,
    kDrawPath,
    kDrawPoints,
    kDrawRegion,
    kDrawTextBlob,
    kDrawImage2,
    kDrawImageRect2,
    kDrawImageLattice2,
    kDrawAtlas2,
    kDrawVerticesObject,
    kDrawPatch,
    kDrawShadowRec,
    kDrawEdgeAAQuad,
    kDrawEdgeAAImageSet2,
};

struct BackdropRecord {
    SkRect devRect;
    SkRect reach;
};

struct SaveState {
    bool isLayer = false;
    uint64_t clipHash = 0;
    uint64_t enclosingLayersHash = 0;
    const SkImageFilter *imageFilter = nullptr;
    SkMatrix matrix;
};

class HashCanvas : public SkNoDrawCanvas {
public:
    HashCanvas(int w, int h, int cols, int rows, std::vector<uint64_t> &tileHashes,
               std::vector<BackdropRecord> &backdropRecords)
        : SkNoDrawCanvas(w, h), w_(w), h_(h), cols_(cols), rows_(rows),
          tileHashes_(tileHashes), backdropRecords_(backdropRecords) {}

protected:
    void willSave() override {
        saveStack_.push_back({
            .isLayer = false,
            .clipHash = currentClipHash_,
            .enclosingLayersHash = currentEnclosingLayersHash_,
            .imageFilter = nullptr,
            .matrix = getTotalMatrix()
        });
        SkNoDrawCanvas::willSave();
    }

    SaveLayerStrategy getSaveLayerStrategy(const SaveLayerRec &rec) override {
        uint64_t prevLayersHash = currentEnclosingLayersHash_;
        Hasher lh;
        lh.addU64(prevLayersHash);
        hashPaint(lh, rec.fPaint, cache_);
        if (rec.fBackdrop) {
            lh.addU64(cache_.hashEffect(rec.fBackdrop));
            lh.addU32(static_cast<uint32_t>(rec.fBackdropTileMode));
        }
        lh.addU32(static_cast<uint32_t>(rec.fSaveLayerFlags));
        currentEnclosingLayersHash_ = lh.hash;

        const SkImageFilter *imgFilter = rec.fPaint ? rec.fPaint->getImageFilter() : nullptr;

        saveStack_.push_back({
            .isLayer = true,
            .clipHash = currentClipHash_,
            .enclosingLayersHash = prevLayersHash,
            .imageFilter = imgFilter,
            .matrix = getTotalMatrix()
        });

        if (rec.fBackdrop) {
            SkRect bounds;
            if (rec.fBounds) bounds = *rec.fBounds;
            else bounds = SkRect::Make(getDeviceClipBounds());
            SkRect devRect;
            getTotalMatrix().mapRect(&devRect, bounds);
            devRect.intersect(SkRect::Make(getDeviceClipBounds()));
            if (!devRect.isEmpty()) {
                SkRect reach = rec.fBackdrop->computeFastBounds(devRect);
                reach.intersect(SkRect::Make(getDeviceClipBounds()));
                backdropRecords_.push_back({devRect, reach});
            }
        }

        return SkNoDrawCanvas::getSaveLayerStrategy(rec);
    }

    void willRestore() override {
        if (!saveStack_.empty()) {
            const auto &top = saveStack_.back();
            currentClipHash_ = top.clipHash;
            currentEnclosingLayersHash_ = top.enclosingLayersHash;
            saveStack_.pop_back();
        }
        SkNoDrawCanvas::willRestore();
    }

    void onClipRect(const SkRect &rect, SkClipOp op, ClipEdgeStyle edgeStyle) override {
        Hasher h;
        h.addU64(currentClipHash_);
        h.addU64(0x101ULL);
        h.addU32(static_cast<uint32_t>(op));
        h.addU32(static_cast<uint32_t>(edgeStyle));
        h.addRect(rect);
        h.addMatrix(getTotalMatrix());
        currentClipHash_ = h.hash;
        SkNoDrawCanvas::onClipRect(rect, op, edgeStyle);
    }

    void onClipRRect(const SkRRect &rrect, SkClipOp op, ClipEdgeStyle edgeStyle) override {
        Hasher h;
        h.addU64(currentClipHash_);
        h.addU64(0x102ULL);
        h.addU32(static_cast<uint32_t>(op));
        h.addU32(static_cast<uint32_t>(edgeStyle));
        h.addRRect(rrect);
        h.addMatrix(getTotalMatrix());
        currentClipHash_ = h.hash;
        SkNoDrawCanvas::onClipRRect(rrect, op, edgeStyle);
    }

    void onClipPath(const SkPath &path, SkClipOp op, ClipEdgeStyle edgeStyle) override {
        Hasher h;
        h.addU64(currentClipHash_);
        h.addU64(0x103ULL);
        h.addU32(static_cast<uint32_t>(op));
        h.addU32(static_cast<uint32_t>(edgeStyle));
        hashPath(h, path);
        h.addMatrix(getTotalMatrix());
        currentClipHash_ = h.hash;
        SkNoDrawCanvas::onClipPath(path, op, edgeStyle);
    }

    void onClipShader(sk_sp<SkShader> shader, SkClipOp op) override {
        Hasher h;
        h.addU64(currentClipHash_);
        h.addU64(0x104ULL);
        h.addU32(static_cast<uint32_t>(op));
        h.addU64(cache_.hashEffect(shader.get()));
        h.addMatrix(getTotalMatrix());
        currentClipHash_ = h.hash;
        SkNoDrawCanvas::onClipShader(std::move(shader), op);
    }

    void onClipRegion(const SkRegion &deviceRgn, SkClipOp op) override {
        Hasher h;
        h.addU64(currentClipHash_);
        h.addU64(0x105ULL);
        h.addU32(static_cast<uint32_t>(op));
        for (SkRegion::Iterator it(deviceRgn); !it.done(); it.next()) {
            const auto &r = it.rect();
            h.addI32(r.fLeft); h.addI32(r.fTop); h.addI32(r.fRight); h.addI32(r.fBottom);
        }
        currentClipHash_ = h.hash;
        SkNoDrawCanvas::onClipRegion(deviceRgn, op);
    }

    void onResetClip() override {
        currentClipHash_ = 0xcbf29ce484222325ULL;
        SkNoDrawCanvas::onResetClip();
    }

    void onDrawPaint(const SkPaint &paint) override {
        auto h = startOpHash(kDrawPaint, &paint);
        mixOp(SkRect::Make(getDeviceClipBounds()), h.hash);
    }

    void onDrawBehind(const SkPaint &paint) override {
        auto h = startOpHash(kDrawBehind, &paint);
        mixOp(SkRect::Make(getDeviceClipBounds()), h.hash);
    }

    void onDrawRect(const SkRect &rect, const SkPaint &paint) override {
        auto h = startOpHash(kDrawRect, &paint);
        h.addRect(rect);
        mixOp(computeDevBounds(rect, &paint), h.hash);
    }

    void onDrawRRect(const SkRRect &rrect, const SkPaint &paint) override {
        auto h = startOpHash(kDrawRRect, &paint);
        h.addRRect(rrect);
        mixOp(computeDevBounds(rrect.rect(), &paint), h.hash);
    }

    void onDrawDRRect(const SkRRect &outer, const SkRRect &inner, const SkPaint &paint) override {
        auto h = startOpHash(kDrawDRRect, &paint);
        h.addRRect(outer);
        h.addRRect(inner);
        mixOp(computeDevBounds(outer.rect(), &paint), h.hash);
    }

    void onDrawOval(const SkRect &rect, const SkPaint &paint) override {
        auto h = startOpHash(kDrawOval, &paint);
        h.addRect(rect);
        mixOp(computeDevBounds(rect, &paint), h.hash);
    }

    void onDrawArc(const SkRect &rect, SkScalar startAngle, SkScalar sweepAngle, bool useCenter, const SkPaint &paint) override {
        auto h = startOpHash(kDrawArc, &paint);
        h.addRect(rect);
        h.addF32(startAngle);
        h.addF32(sweepAngle);
        h.addU32(useCenter ? 1 : 0);
        mixOp(computeDevBounds(rect, &paint), h.hash);
    }

    void onDrawPath(const SkPath &path, const SkPaint &paint) override {
        auto h = startOpHash(kDrawPath, &paint);
        hashPath(h, path);
        mixOp(computeDevBounds(path.getBounds(), &paint), h.hash);
    }

    void onDrawPoints(PointMode mode, size_t count, const SkPoint pts[], const SkPaint &paint) override {
        auto h = startOpHash(kDrawPoints, &paint);
        h.addU32(static_cast<uint32_t>(mode));
        h.addU64(static_cast<uint64_t>(count));
        SkRect bounds = SkRect::MakeEmpty();
        if (count > 0 && pts) {
            bounds.setBounds(SkSpan<const SkPoint>(pts, count));
            h.addBytes(pts, count * sizeof(SkPoint));
        }
        mixOp(computeDevBounds(bounds, &paint, count > 0), h.hash);
    }

    void onDrawRegion(const SkRegion &region, const SkPaint &paint) override {
        auto h = startOpHash(kDrawRegion, &paint);
        for (SkRegion::Iterator it(region); !it.done(); it.next()) {
            const auto &r = it.rect();
            h.addI32(r.fLeft); h.addI32(r.fTop); h.addI32(r.fRight); h.addI32(r.fBottom);
        }
        mixOp(computeDevBounds(SkRect::Make(region.getBounds()), &paint), h.hash);
    }

    void onDrawTextBlob(const SkTextBlob *blob, SkScalar x, SkScalar y, const SkPaint &paint) override {
        auto h = startOpHash(kDrawTextBlob, &paint);
        h.addF32(x);
        h.addF32(y);
        h.addU64(cache_.hashTextBlob(blob));
        SkRect bounds = blob ? blob->bounds().makeOffset(x, y) : SkRect::MakeEmpty();
        mixOp(computeDevBounds(bounds, &paint, blob != nullptr), h.hash);
    }

    void onDrawImage2(const SkImage *image, SkScalar dx, SkScalar dy, const SkSamplingOptions &sampling, const SkPaint *paint) override {
        auto h = startOpHash(kDrawImage2, paint);
        h.addU32(image ? image->uniqueID() : 0);
        h.addF32(dx);
        h.addF32(dy);
        hashSampling(h, sampling);
        SkRect bounds = SkRect::MakeXYWH(dx, dy, image ? image->width() : 0, image ? image->height() : 0);
        mixOp(computeDevBounds(bounds, paint, image != nullptr), h.hash);
    }

    void onDrawImageRect2(const SkImage *image, const SkRect &src, const SkRect &dst,
                          const SkSamplingOptions &sampling, const SkPaint *paint, SrcRectConstraint constraint) override {
        auto h = startOpHash(kDrawImageRect2, paint);
        h.addU32(image ? image->uniqueID() : 0);
        h.addRect(src);
        h.addRect(dst);
        hashSampling(h, sampling);
        h.addU32(static_cast<uint32_t>(constraint));
        mixOp(computeDevBounds(dst, paint, image != nullptr), h.hash);
    }

    void onDrawImageLattice2(const SkImage *image, const Lattice &lattice, const SkRect &dst,
                             SkFilterMode filter, const SkPaint *paint) override {
        auto h = startOpHash(kDrawImageLattice2, paint);
        h.addU32(image ? image->uniqueID() : 0);
        h.addI32(lattice.fXCount);
        h.addI32(lattice.fYCount);
        if (lattice.fXDivs && lattice.fXCount > 0) h.addBytes(lattice.fXDivs, lattice.fXCount * sizeof(int));
        if (lattice.fYDivs && lattice.fYCount > 0) h.addBytes(lattice.fYDivs, lattice.fYCount * sizeof(int));
        h.addRect(dst);
        h.addU32(static_cast<uint32_t>(filter));
        mixOp(computeDevBounds(dst, paint, image != nullptr), h.hash);
    }

    void onDrawAtlas2(const SkImage *image, const SkRSXform xform[], const SkRect tex[],
                      const SkColor colors[], int count, SkBlendMode mode,
                      const SkSamplingOptions &sampling, const SkRect *cull, const SkPaint *paint) override {
        auto h = startOpHash(kDrawAtlas2, paint);
        h.addU32(image ? image->uniqueID() : 0);
        h.addI32(count);
        if (count > 0) {
            if (xform) h.addBytes(xform, count * sizeof(SkRSXform));
            if (tex) h.addBytes(tex, count * sizeof(SkRect));
            if (colors) h.addBytes(colors, count * sizeof(SkColor));
        }
        h.addU32(static_cast<uint32_t>(mode));
        hashSampling(h, sampling);
        if (cull) { h.addU32(1); h.addRect(*cull); } else h.addU32(0);
        SkRect bounds = cull ? *cull : SkRect::Make(getDeviceClipBounds());
        mixOp(computeDevBounds(bounds, paint, cull != nullptr), h.hash);
    }

    void onDrawVerticesObject(const SkVertices *vertices, SkBlendMode mode, const SkPaint &paint) override {
        auto h = startOpHash(kDrawVerticesObject, &paint);
        h.addU32(vertices ? vertices->uniqueID() : 0);
        h.addU32(static_cast<uint32_t>(mode));
        SkRect bounds = vertices ? vertices->bounds() : SkRect::MakeEmpty();
        mixOp(computeDevBounds(bounds, &paint, vertices != nullptr), h.hash);
    }

    void onDrawPatch(const SkPoint cubics[12], const SkColor colors[4], const SkPoint texCoords[4],
                     SkBlendMode mode, const SkPaint &paint) override {
        auto h = startOpHash(kDrawPatch, &paint);
        h.addBytes(cubics, 12 * sizeof(SkPoint));
        if (colors) h.addBytes(colors, 4 * sizeof(SkColor));
        if (texCoords) h.addBytes(texCoords, 4 * sizeof(SkPoint));
        h.addU32(static_cast<uint32_t>(mode));
        SkRect bounds;
        bounds.setBounds(SkSpan<const SkPoint>(cubics, 12));
        mixOp(computeDevBounds(bounds, &paint), h.hash);
    }

    void onDrawShadowRec(const SkPath &path, const SkDrawShadowRec &) override {
        auto h = startOpHash(kDrawShadowRec, nullptr);
        hashPath(h, path);
        SkRect bounds = path.getBounds().makeOutset(32.f, 32.f);
        mixOp(computeDevBounds(bounds, nullptr), h.hash);
    }

    void onDrawEdgeAAQuad(const SkRect &rect, const SkPoint clip[4], QuadAAFlags aaFlags,
                          const SkColor4f &color, SkBlendMode mode) override {
        auto h = startOpHash(kDrawEdgeAAQuad, nullptr);
        h.addRect(rect);
        if (clip) h.addBytes(clip, 4 * sizeof(SkPoint));
        h.addU32(static_cast<uint32_t>(aaFlags));
        h.addF32(color.fR); h.addF32(color.fG); h.addF32(color.fB); h.addF32(color.fA);
        h.addU32(static_cast<uint32_t>(mode));
        mixOp(computeDevBounds(rect, nullptr), h.hash);
    }

    void onDrawEdgeAAImageSet2(const ImageSetEntry imageSet[], int count, const SkPoint dstClips[],
                               const SkMatrix preViewMatrices[], const SkSamplingOptions &sampling,
                               const SkPaint *paint, SrcRectConstraint constraint) override {
        auto h = startOpHash(kDrawEdgeAAImageSet2, paint);
        h.addI32(count);
        SkRect unionDst = SkRect::MakeEmpty();
        for (int i = 0; i < count; ++i) {
            const auto &e = imageSet[i];
            h.addU32(e.fImage ? e.fImage->uniqueID() : 0);
            h.addRect(e.fSrcRect); h.addRect(e.fDstRect);
            h.addI32(e.fMatrixIndex); h.addF32(e.fAlpha); h.addU32(e.fAAFlags); h.addU32(e.fHasClip ? 1 : 0);
            unionDst.join(e.fDstRect);
        }
        hashSampling(h, sampling);
        h.addU32(static_cast<uint32_t>(constraint));
        mixOp(computeDevBounds(unionDst, paint, count > 0), h.hash);
    }

    void onDrawPicture(const SkPicture *picture, const SkMatrix *matrix, const SkPaint *paint) override {
        if (!picture) return;
        if (matrix) { save(); concat(*matrix); }
        if (paint) saveLayer(picture->cullRect(), paint);
        picture->playback(this);
        if (paint) restore();
        if (matrix) restore();
    }

    void onDrawDrawable(SkDrawable *drawable, const SkMatrix *matrix) override {
        if (!drawable) return;
        if (matrix) { save(); concat(*matrix); }
        drawable->draw(this);
        if (matrix) restore();
    }

private:
    int w_ = 0, h_ = 0;
    int cols_ = 0, rows_ = 0;
    std::vector<uint64_t> &tileHashes_;
    std::vector<BackdropRecord> &backdropRecords_;
    SerializationCache cache_;
    uint64_t currentClipHash_ = 0xcbf29ce484222325ULL;
    uint64_t currentEnclosingLayersHash_ = 0;
    std::vector<SaveState> saveStack_;

    Hasher startOpHash(uint64_t opCode, const SkPaint *paint) {
        Hasher h;
        h.addU64(opCode);
        h.addMatrix(getTotalMatrix());
        h.addU64(currentClipHash_);
        h.addU64(currentEnclosingLayersHash_);
        hashPaint(h, paint, cache_);
        return h;
    }

    SkRect computeDevBounds(const SkRect &objBounds, const SkPaint *paint, bool hasKnownBounds = true) {
        if (!hasKnownBounds) return SkRect::Make(getDeviceClipBounds());
        SkRect bounds = objBounds;
        if (paint) {
            if (paint->canComputeFastBounds()) {
                SkRect storage;
                bounds = paint->computeFastBounds(bounds, &storage);
            } else {
                return SkRect::Make(getDeviceClipBounds());
            }
        }
        SkRect devBounds;
        getTotalMatrix().mapRect(&devBounds, bounds);

        for (auto it = saveStack_.rbegin(); it != saveStack_.rend(); ++it) {
            if (it->isLayer && it->imageFilter) {
                // A filter's geometry (a MatrixTransform's scale, a blur's sigma) is in the layer's
                // local space, which includes the output scale: take the bounds there, filter,
                // and bring them back, instead of filtering device pixels with local numbers.
                SkMatrix inv;
                if (it->matrix.invert(&inv)) {
                    SkRect local = inv.mapRect(devBounds);
                    local = it->imageFilter->computeFastBounds(local);
                    devBounds = it->matrix.mapRect(local);
                } else {
                    devBounds = it->imageFilter->computeFastBounds(devBounds);
                }
            }
        }
        devBounds.intersect(SkRect::Make(getDeviceClipBounds()));
        return devBounds;
    }

    void mixOp(const SkRect &devBounds, uint64_t opHash) {
        if (devBounds.isEmpty()) return;
        int minX = std::max(0, int(std::floor(devBounds.left())));
        int maxX = std::min(w_, int(std::ceil(devBounds.right())));
        int minY = std::max(0, int(std::floor(devBounds.top())));
        int maxY = std::min(h_, int(std::ceil(devBounds.bottom())));
        if (minX >= maxX || minY >= maxY) return;

        int minCol = minX / FrameDamage::kTileSize;
        int maxCol = (maxX - 1) / FrameDamage::kTileSize;
        int minRow = minY / FrameDamage::kTileSize;
        int maxRow = (maxY - 1) / FrameDamage::kTileSize;

        for (int r = minRow; r <= maxRow; ++r) {
            int rowOffset = r * cols_;
            for (int c = minCol; c <= maxCol; ++c) {
                uint64_t &th = tileHashes_[rowOffset + c];
                th = mix64(th, opHash);
            }
        }
    }
};

}  // namespace

FrameDamage::FrameDamage() : enabled_(isPartialEnabled()) {}

FrameDamage::~FrameDamage() = default;

void FrameDamage::invalidate() {
    forceFull_ = true;
    prevTileHashes_.clear();
    history_.clear();
}

SkCanvas *FrameDamage::begin(float logicalW, float logicalH, float scale) {
    logicalW_ = logicalW;
    logicalH_ = logicalH;

    const int newDevW = std::max(1, int(std::ceil(logicalW * scale)));
    const int newDevH = std::max(1, int(std::ceil(logicalH * scale)));
    if (newDevW != deviceW_ || newDevH != deviceH_ || scale != scale_) {
        deviceW_ = newDevW;
        deviceH_ = newDevH;
        scale_ = scale;
        cols_ = (deviceW_ + kTileSize - 1) / kTileSize;
        rows_ = (deviceH_ + kTileSize - 1) / kTileSize;
        invalidate();
    }

    if (!recorder_) recorder_ = std::make_unique<SkPictureRecorder>();
    picture_.reset();
    return recorder_->beginRecording(SkRect::MakeWH(logicalW, logicalH), &bbhFactory_);
}

const SkRegion &FrameDamage::end(int bufferAge) {
    picture_ = recorder_->finishRecordingAsPicture();
    frameDamage_.setEmpty();
    repaint_.setEmpty();

    const SkIRect fullWindow = SkIRect::MakeWH(deviceW_, deviceH_);

    if (!enabled_ || forceFull_ || prevTileHashes_.size() != static_cast<size_t>(cols_ * rows_)) {
        forceFull_ = false;
        currentTileHashes_.assign(cols_ * rows_, 0xcbf29ce484222325ULL);
        std::vector<BackdropRecord> backdropRecords;
        HashCanvas hashCanvas(deviceW_, deviceH_, cols_, rows_, currentTileHashes_, backdropRecords);
        hashCanvas.scale(scale_, scale_);
        picture_->playback(&hashCanvas);
        prevTileHashes_ = currentTileHashes_;

        frameDamage_.setRect(fullWindow);
        repaint_.setRect(fullWindow);
        history_.clear();
        history_.push_back(frameDamage_);
        return repaint_;
    }

    // Playback into HashCanvas
    currentTileHashes_.assign(cols_ * rows_, 0xcbf29ce484222325ULL);
    std::vector<BackdropRecord> backdropRecords;
    HashCanvas hashCanvas(deviceW_, deviceH_, cols_, rows_, currentTileHashes_, backdropRecords);
    hashCanvas.scale(scale_, scale_);
    picture_->playback(&hashCanvas);

    // Identify changed tiles
    std::vector<bool> dirty(cols_ * rows_, false);
    bool anyChanged = false;
    for (size_t i = 0; i < currentTileHashes_.size(); ++i) {
        if (currentTileHashes_[i] != prevTileHashes_[i]) {
            dirty[i] = true;
            anyChanged = true;
        }
    }

    // Handle backdrop filter records:
    // If any change lands within the backdrop filter's reach, damage the whole rect.
    if (anyChanged && !backdropRecords.empty()) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (const auto &bd : backdropRecords) {
                int reachMinCol = std::max(0, int(std::floor(bd.reach.left() / float(kTileSize))));
                int reachMaxCol = std::min(cols_ - 1, int(std::floor((bd.reach.right() - 0.001f) / float(kTileSize))));
                int reachMinRow = std::max(0, int(std::floor(bd.reach.top() / float(kTileSize))));
                int reachMaxRow = std::min(rows_ - 1, int(std::floor((bd.reach.bottom() - 0.001f) / float(kTileSize))));

                bool hit = false;
                for (int r = reachMinRow; r <= reachMaxRow && !hit; ++r) {
                    for (int c = reachMinCol; c <= reachMaxCol && !hit; ++c) {
                        if (dirty[r * cols_ + c]) hit = true;
                    }
                }

                if (hit) {
                    int devMinCol = std::max(0, int(std::floor(bd.devRect.left() / float(kTileSize))));
                    int devMaxCol = std::min(cols_ - 1, int(std::floor((bd.devRect.right() - 0.001f) / float(kTileSize))));
                    int devMinRow = std::max(0, int(std::floor(bd.devRect.top() / float(kTileSize))));
                    int devMaxRow = std::min(rows_ - 1, int(std::floor((bd.devRect.bottom() - 0.001f) / float(kTileSize))));

                    for (int r = devMinRow; r <= devMaxRow; ++r) {
                        for (int c = devMinCol; c <= devMaxCol; ++c) {
                            if (!dirty[r * cols_ + c]) {
                                dirty[r * cols_ + c] = true;
                                changed = true;
                            }
                        }
                    }
                }
            }
        }
    }

    // Construct frameDamage_ region from dirty tiles
    for (int r = 0; r < rows_; ++r) {
        for (int c = 0; c < cols_; ++c) {
            if (dirty[r * cols_ + c]) {
                SkIRect tile = SkIRect::MakeXYWH(c * kTileSize, r * kTileSize, kTileSize, kTileSize);
                if (tile.intersect(fullWindow)) {
                    frameDamage_.op(tile, SkRegion::kUnion_Op);
                }
            }
        }
    }

    prevTileHashes_ = currentTileHashes_;

    // Nothing changed since the last frame: the front buffer already shows this one, so there is
    // nothing to repaint and nothing to swap. The history is left alone: it lists the damage of
    // frames that were swapped, one per buffer the age counts; an entry for a frame that never
    // reached a buffer would make an older back buffer miss what it lacks.
    if (frameDamage_.isEmpty()) return repaint_;

    // Buffer age tracking for repaint region:
    // age <= 0 or older than history: whole window
    // age == 1: frameDamage_
    // age > 1: frameDamage_ union history of last (age - 1) frames
    if (bufferAge <= 0 || history_.empty()) {
        repaint_.setRect(fullWindow);
    } else if (bufferAge == 1) {
        repaint_ = frameDamage_;
    } else if (bufferAge - 1 <= static_cast<int>(history_.size())) {
        repaint_ = frameDamage_;
        for (int k = 0; k < bufferAge - 1; ++k) {
            repaint_.op(history_[history_.size() - 1 - k], SkRegion::kUnion_Op);
        }
    } else {
        repaint_.setRect(fullWindow);
    }

    history_.push_back(frameDamage_);
    if (history_.size() > 4) {
        history_.erase(history_.begin());
    }

    return repaint_;
}

bool FrameDamage::paint(SkSurface *surface, std::vector<int> &damageRects) {
    damageRects.clear();
    if (!surface || !picture_ || repaint_.isEmpty()) return false;

    SkCanvas *c = surface->getCanvas();
    c->save();
    c->clipRegion(repaint_);
    c->clear(SK_ColorTRANSPARENT);
    c->scale(scale_, scale_);
    c->drawPicture(picture_);
    c->restore();

    for (SkRegion::Iterator it(repaint_); !it.done(); it.next()) {
        int rect[4];
        flipToEgl(it.rect(), deviceH_, rect);
        damageRects.push_back(rect[0]);
        damageRects.push_back(rect[1]);
        damageRects.push_back(rect[2]);
        damageRects.push_back(rect[3]);
    }

    return true;
}

}  // namespace stillwater::ui::kit
