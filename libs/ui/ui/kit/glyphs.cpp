#include "ui/kit/glyphs.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/lottie_glyphs.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkPaint.h"
#include "modules/skottie/include/Skottie.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>

#include "ui/draw_util.hpp"

namespace stillwater::ui::kit {

namespace {

// Solid Play <-> Pause: two 4-point shapes morphing into the pause bars. They share a fill, so
// their union is the glyph. `ROUND` is spliced in before the fill: a rounded-corners modifier
// acts on every shape above it in the group, each on its own.
//
// Sharp: the play triangle is its top and bottom halves, meeting at a seam (the top bar's).
// Rounded: the halves would each get their corners rounded where they meet, notching the
// triangle's left edge (a heart), so there the play state is two identical full triangles:
// no seam, and a rounded triangle with a rounded tip; they part into the bars as it morphs.
constexpr const char *kZero = R"json("i":[[0,0],[0,0],[0,0],[0,0]],"o":[[0,0],[0,0],[0,0],[0,0]])json";

// One shape: from the vertex list `from` (play) to `to` (pause) over 60 frames.
std::string shape(const char *from, const char *to) {
    const std::string z = kZero;
    auto key = [&](const char *v) { return std::string(R"({"c":true,"v":)") + v + "," + z + "}"; };
    return R"({"ty":"sh","ks":{"a":1,"k":[{"t":0,"s":[)" + key(from) + R"(],"e":[)" + key(to) + R"(]},{"t":60,"s":[)" + key(to) + R"(]}]}},)";
}

constexpr const char *kLeftBar = "[[22,22],[42,22],[42,78],[22,78]]";
constexpr const char *kRightBar = "[[58,22],[78,22],[78,78],[58,78]]";
constexpr const char *kHead =
    R"json({"v":"5.5.7","fr":60,"ip":0,"op":60,"w":100,"h":100,"nm":"PlayPause","layers":[{"ty":4,"ip":0,"op":60,"ks":{"p":{"k":[50,50]},"a":{"k":[50,50]}},"shapes":[{"ty":"gr","it":[)json";
constexpr const char *kRound = R"json({"ty":"rd","r":{"a":0,"k":9}},)json";
constexpr const char *kTail = R"json({"ty":"fl","c":{"k":[1,1,1,1]}},{"ty":"tr"}]}]}]})json";

sk_sp<skottie::Animation> make(Morph m) {
    if (m == Morph::GridList) {
        return skottie::Animation::Make(lottie::kGridListJson, lottie::kGridListLen);
    }
    if (m == Morph::MuteUnmute || m == Morph::VolumeMute) {
        return skottie::Animation::Make(lottie::kVolumeMuteJson, lottie::kVolumeMuteLen);
    }
    if (m == Morph::VolumeLevel) {
        return skottie::Animation::Make(lottie::kVolumeLevelJson, lottie::kVolumeLevelLen);
    }
    if (m == Morph::BrightnessLevel) {
        return skottie::Animation::Make(lottie::kBrightnessLevelJson, lottie::kBrightnessLevelLen);
    }
    if (m == Morph::DriveActivity) {
        return skottie::Animation::Make(lottie::kDriveActivityJson, lottie::kDriveActivityLen);
    }
    if (m == Morph::PlayPauseLoading) {
        return skottie::Animation::Make(lottie::kPlayPauseLoadingJson, lottie::kPlayPauseLoadingLen);
    }
    std::string json = kHead;
    if (m == Morph::PlayPauseRounded) {
        const char *triangle = "[[28,22],[78,50],[78,50],[28,78]]";  // the whole triangle: both shapes start as it
        json += shape(triangle, kLeftBar) + shape(triangle, kRightBar) + kRound;
    } else {
        json += shape("[[28,22],[78,50],[78,50],[28,50]]", kLeftBar) + shape("[[28,50],[78,50],[78,50],[28,78]]", kRightBar);
    }
    json += kTail;
    return skottie::Animation::Make(json.data(), json.size());
}

skottie::Animation *get(Morph m) {
    static std::array<sk_sp<skottie::Animation>, 16> anims;
    sk_sp<skottie::Animation> &a = anims[size_t(m)];
    if (!a) a = make(m);
    return a.get();
}

}  // namespace

void drawMorph(Ui &ui, Morph m, Box b, float progress, Rgba color) {
    const float p = (m == Morph::VolumeMute) ? (1.f - progress) : progress;
    skottie::Animation *anim = get(m == Morph::VolumeMute ? Morph::MuteUnmute : m);
    if (!anim) return;
    if (m == Morph::PlayPauseLoading) {
        // play_to_pause is frames 0..30 out of 150 total frames
        anim->seek(std::clamp(p, 0.f, 1.f) * (30.f / 150.f));
    } else {
        anim->seek(std::clamp(p, 0.f, 1.f));
    }
    SkCanvas *c = ui.canvas();
    const SkRect dst = b.sk();
    SkPaint tint;
    tint.setColorFilter(SkColorFilters::Blend(sk(color).toSkColor(), SkBlendMode::kSrcIn));
    c->saveLayer(&dst, &tint);
    anim->render(c, &dst);
    c->restore();
}

void drawPlayPause(Ui &ui, Box b, float progress, bool loading, Rgba color) {
    if (!loading) {
        drawMorph(ui, Morph::PlayPauseLoading, b, progress, color);
        return;
    }
    skottie::Animation *anim = get(Morph::PlayPauseLoading);
    if (!anim) return;
    // loading_loop: frames 61..120 (59 frames duration). Loop every 1000ms.
    const float loopT = float(ui.now() % 1000) / 1000.f;
    anim->seek((61.f + loopT * 59.f) / 150.f);
    SkCanvas *c = ui.canvas();
    const SkRect dst = b.sk();
    SkPaint tint;
    tint.setColorFilter(SkColorFilters::Blend(sk(color).toSkColor(), SkBlendMode::kSrcIn));
    c->saveLayer(&dst, &tint);
    anim->render(c, &dst);
    c->restore();
    ui.wake();
}

void drawDriveActivity(Ui &ui, const std::string &key, Box b, bool active, Rgba color) {
    skottie::Animation *anim = get(Morph::DriveActivity);
    if (!anim) return;
    enum Phase { Idle, To, Loop, From };
    struct St { Phase phase = Idle; uint64_t t0 = 0; };
    static std::map<std::string, St> states;
    St &s = states[key];
    const uint64_t now = ui.now();
    constexpr uint64_t kToMs = 500, kLoopMs = 1000, kFromMs = 500;  // 30 / 59 / 29 frames at 60 fps, slowed
    if (s.phase == Idle && active) s = {To, now};
    if (s.phase == To && now - s.t0 >= kToMs) s = {active ? Loop : From, now};
    if (s.phase == Loop && !active && now - s.t0 >= kLoopMs) s = {From, now};
    if (s.phase == Loop) s.t0 += ((now - s.t0) / kLoopMs) * kLoopMs;  // keep the pass counter small
    if (s.phase == From && now - s.t0 >= kFromMs) s = {active ? To : Idle, now};
    float frame = 0.f;
    switch (s.phase) {
    case Idle: frame = 0.f; break;
    case To: frame = 30.f * float(now - s.t0) / kToMs; break;
    case Loop: frame = 31.f + 59.f * float((now - s.t0) % kLoopMs) / kLoopMs; break;
    case From: frame = 91.f + 29.f * float(now - s.t0) / kFromMs; break;
    }
    anim->seek(std::clamp(frame / 120.f, 0.f, 1.f));
    SkCanvas *c = ui.canvas();
    const SkRect dst = b.sk();
    SkPaint tint;
    tint.setColorFilter(SkColorFilters::Blend(sk(color).toSkColor(), SkBlendMode::kSrcIn));
    c->saveLayer(&dst, &tint);
    anim->render(c, &dst);
    c->restore();
    if (s.phase != Idle) ui.wake();
}

void drawFolderOpen(Ui &ui, Box b, float progress, Rgba sheetFill, Rgba sheetBorder,
                    const std::string &overlayGlyph) {
    // The sheet colours are baked into the JSON: one animation per theme colour pair
    static std::map<std::string, sk_sp<skottie::Animation>> cache;
    auto fmt = [](Rgba c) {
        const SkColor4f k = sk(c);
        char buf[96];
        std::snprintf(buf, sizeof buf, "[%.4f,%.4f,%.4f,1]", k.fR, k.fG, k.fB);
        return std::string(buf);
    };
    const std::string fill = fmt(sheetFill), border = fmt(sheetBorder);
    sk_sp<skottie::Animation> &a = cache[fill + border];
    if (!a) {
        std::string json(lottie::kFolderOpenJson, lottie::kFolderOpenLen);
        auto swap = [&json](const std::string &from, const std::string &to) {
            for (size_t p = json.find(from); p != std::string::npos; p = json.find(from, p + to.size()))
                json.replace(p, from.size(), to);
        };
        swap("\"c\":{\"a\":0,\"k\":[1,1,1,1]}", "\"c\":{\"a\":0,\"k\":" + fill + "}");
        swap("[0.835,0.863,0.878,1]", border);
        a = skottie::Animation::Make(json.data(), json.size());
    }
    if (!a) return;
    const float p = std::clamp(progress, 0.f, 1.f);
    a->seek(p);
    const SkRect dst = b.sk();
    a->render(ui.canvas(), &dst);

    // Follow FolderFront's opening transform (t = 0..16 of 50 frames, anchor [50, 83.009],
    // scale [1, 1] -> [1.06, 0.25], cubic-bezier(0.35, 0, 0.25, 1)) and fade out before
    // SheetExpand rises over the folder.
    if (!overlayGlyph.empty() && p < 0.34f) {
        const float u = std::clamp(p / 0.32f, 0.f, 1.f);
        auto bezier = [](float t, float p1, float p2) {
            const float mt = 1.f - t;
            return 3.f * mt * mt * t * p1 + 3.f * mt * t * t * p2 + t * t * t;
        };
        float lo = 0.f, hi = 1.f;
        for (int i = 0; i < 8; ++i) {
            const float mid = 0.5f * (lo + hi);
            if (bezier(mid, 0.35f, 0.25f) < u) lo = mid;
            else hi = mid;
        }
        const float e = bezier(0.5f * (lo + hi), 0.f, 1.f);
        const float sx = 1.f + 0.06f * e;
        const float sy = 1.f - 0.75f * e;
        const float alpha = 1.f - std::clamp((p - 0.18f) / 0.16f, 0.f, 1.f);
        if (alpha > 0.01f) {
            const float sz = std::min(b.w, b.h);
            const float anchorX = b.x + b.w * 0.5f;
            const float anchorY = b.y + b.h * 0.83009f;
            SkCanvas *c = ui.canvas();
            c->save();
            c->translate(anchorX, anchorY);
            c->scale(sx, sy);
            c->translate(-anchorX, -anchorY);
            glyph(ui, overlayGlyph, b.cx(), b.cy() + sz * 0.04f, sz * 0.42f,
                  fade(folderOverlayColor(), alpha), 1.f);
            c->restore();
        }
    }
}

void drawPlayingBars(Ui &ui, Box b, Rgba color, bool active) {
    if (color.a <= 0.002f || b.w <= 0.f || b.h <= 0.f) return;
    if (ui.canvas()->quickReject(b.sk())) return;  // scrolled out of its list: nothing to go on for
    const float sz = std::min(b.w, b.h);
    const float iconW = sz * 0.72f;
    const float iconH = sz * 0.76f;
    const float x0 = b.cx() - iconW * 0.5f;
    const float cy = b.cy();
    const float barW = std::max(1.5f, iconW * 0.13f);
    const float gap = (iconW - 5.f * barW) / 4.f;
    const float r = barW * 0.5f;

    const float t = active ? float(ui.now()) * 0.0068f : 0.f;
    static constexpr float kBase[5] = {0.26f, 0.56f, 0.84f, 0.56f, 0.26f};
    static constexpr float kAmp[5] = {0.22f, 0.32f, 0.16f, 0.34f, 0.22f};
    static constexpr float kFreq[5] = {1.35f, 1.05f, 1.55f, 0.92f, 1.25f};
    static constexpr float kPhase[5] = {0.0f, 1.4f, 2.7f, 4.1f, 5.2f};

    for (int i = 0; i < 5; ++i) {
        const float wave = active ? 0.5f + 0.5f * std::sin(t * kFreq[i] + kPhase[i]) : 0.5f;
        const float frac = std::clamp(kBase[i] + (wave - 0.5f) * 2.f * kAmp[i], 0.16f, 1.0f);
        const float bh = std::max(barW, iconH * frac);
        const float bx = x0 + float(i) * (barW + gap);
        fill(ui, Box{bx, cy - bh * 0.5f, barW, bh}, r, color);
    }
    if (active) ui.wakeIn(kSlowFrameMs);
}

}  // namespace stillwater::ui::kit
