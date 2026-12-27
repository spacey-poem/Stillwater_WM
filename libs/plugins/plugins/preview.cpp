#include "plugins/preview.hpp"

#include "ui/kit/palette.hpp"
#include "ui/kit/ui.hpp"
#include "util/qsettings_ini.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkRRect.h"
#include "include/core/SkShader.h"
#include "include/effects/SkGradient.h"
#include "include/utils/SkParsePath.h"

#include <sys/stat.h>

#include <algorithm>
#include <cstdlib>

namespace stillwater::plugins::preview {
using namespace ui::kit;
using ui::Rgba;

float roundness() {
    // The file is asked again only once it changed: this is called for each tile of each frame.
    static int64_t seen = -1;
    static float share = 0;
    const std::string path = qs::shellConfPath();
    struct stat st{};
    const int64_t now = ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : 0;
    if (now != seen) {
        seen = now;
        const auto raw = qs::rawValue(path, "Frame", "radiusPx");
        share = std::clamp((raw ? float(std::atof(raw->c_str())) : 16.f) / 72.f, 0.f, 1.f / 3.f);
    }
    return share;
}

std::string icon(const Manifest &m, const std::string &dir) {
    const auto pick = [&](const std::string &i) {
        if (i.rfind("assets/", 0) != 0) return i;
        return dir.empty() ? std::string() : iconFile(dir, i);
    };
    std::string i = pick(m.icon);
    if (i.empty() && !m.settingsPages.empty()) i = pick(m.settingsPages.front().icon);
    if (i.empty() && !m.apps.empty()) i = pick(m.apps.front().icon);
    if (i.empty() && !m.barWidgets.empty()) i = pick(m.barWidgets.front().icon);
    if (i.empty() && !m.desktopWidgets.empty()) i = pick(m.desktopWidgets.front().icon);
    if (!i.empty()) return i;
    return !m.languages.empty() ? "translate" : !m.barStyles.empty() ? "toolbar" : !m.lockScreens.empty() ? "lock_clock" : "extension";
}

namespace {

// A colour by its name in the manifest: the theme's roles, "on..." for what is drawn on one.
Rgba role(const Palette &P, const std::string &name) {
    std::string n = name;
    if (n.size() > 2 && n.compare(0, 2, "on") == 0) n = "colorOn" + n.substr(2);
    if (n == "error") n = "errorColor";
#define X(r, d, l) if (n == #r) return P.r;
    MYSHELL_KIT_ROLES(X)
#undef X
    return P.outline;
}

// All that is drawn while it lives, this opaque, as one.
struct Faded {
    Faded(Ui &ui, Box b, float opacity) : c(opacity < 1 ? ui.canvas() : nullptr) {
        const SkRect r = SkRect::MakeXYWH(b.x, b.y, b.w, b.h);
        if (c) c->saveLayerAlphaf(&r, opacity);
    }
    ~Faded() {
        if (c) c->restore();
    }
    SkCanvas *c;
};

void ground(Ui &ui, Box b, Rgba c) { fill(ui, b, std::min(b.w, b.h) * roundness(), c); }

}  // namespace

Box rowSquare(Box row) {
    return {isRtl() ? row.right() - 12 - kRowSquare : row.x + 12, row.cy() - kRowSquare / 2, kRowSquare, kRowSquare};
}

void tile(Ui &ui, Box b, const std::string &icon, float opacity) {
    const Palette &P = ui.pal();
    const Faded faded(ui, b, opacity);
    ground(ui, b, P.secondaryContainer);
    glyph(ui, icon, b.cx(), b.cy(), std::min(b.w, b.h) * 0.52f, P.colorOnSecondaryContainer);
}

void tile(Ui &ui, Box b, const Manifest &m, const std::string &dir, float opacity) {
    if (m.preview.empty()) return tile(ui, b, icon(m, dir), opacity);
    const Palette &P = ui.pal();
    const Faded faded(ui, b, opacity);
    const float side = std::min(b.w, b.h), k = side / 100.f, share = roundness();
    SkCanvas *c = ui.canvas();
    ground(ui, b, P.surfaceContainerHigh);
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(b.x, b.y, side, side), side * share, side * share), true);
    for (const PreviewShape &s : m.preview) {
        if (s.kind == PreviewShape::Icon) {
            Rgba ink = role(P, s.fill);
            ink.a *= s.opacity;
            glyph(ui, s.text, b.x + s.at[0] * k, b.y + s.at[1] * k, s.at[2] * k, ink, 1);
            continue;
        }
        SkRect r = SkRect::MakeXYWH(b.x + s.at[0] * k, b.y + s.at[1] * k, s.at[2] * k, s.at[3] * k);
        SkPath path;
        if (s.kind == PreviewShape::Path) {
            const auto parsed = SkParsePath::FromSVGString(s.text.c_str());
            if (!parsed) continue;
            path = parsed->makeTransform(SkMatrix::Translate(b.x, b.y) * SkMatrix::Scale(k, k));
            r = path.getBounds();
        }
        SkPaint p;
        p.setAntiAlias(true);
        const auto ink = [&](const std::string &name) {
            const Rgba v = role(P, name);
            return SkColor4f{v.r, v.g, v.b, v.a * s.opacity};
        };
        p.setColor4f(ink(s.fill));
        if (!s.fillTo.empty()) {
            const SkPoint ends[2] = {{r.left(), r.top()}, {r.left(), r.bottom()}};
            const SkColor4f two[2] = {ink(s.fill), ink(s.fillTo)};
            p.setShader(SkShaders::LinearGradient(ends, SkGradient(SkGradient::Colors(two, SkTileMode::kClamp), {})));
        }
        if (s.stroke > 0) p.setStyle(SkPaint::kStroke_Style), p.setStrokeWidth(s.stroke * k), p.setStrokeCap(SkPaint::kRound_Cap), p.setStrokeJoin(SkPaint::kRound_Join);
        if (s.kind == PreviewShape::Path) {
            c->drawPath(path, p);
            continue;
        }
        // A box's corners are the theme's for its own size: `round` more or less of them, or a pill.
        const float least = std::min(r.width(), r.height());
        const float corner = s.round < 0 ? least / 2 : std::min(least * share * s.round, least / 2);
        c->drawRRect(SkRRect::MakeRectXY(r, corner, corner), p);
    }
    c->restore();
}

}  // namespace stillwater::plugins::preview
