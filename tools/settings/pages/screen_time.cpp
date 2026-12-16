#include "app.hpp"

#include "ui/draw_util.hpp"
#include "util/time_format.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkRRect.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace settings {
using namespace kit;
using stillwater::ui::Rgba;
using stillwater::ui::sk;

namespace {

std::string lowerStr(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string comparisonText(double prev, double now, const std::string &range, int offset) {
    if (prev < 60.0 || now < 60.0) return {};
    const int pct = int(std::llround((now - prev) / prev * 100.0));
    const std::string than = range == "day" ? (offset == 0 ? "yesterday" : "the day before") : "the 7 days before";
    if (pct == 0) return "Same as " + than;
    return (pct > 0 ? "↑ " : "↓ ") + std::to_string(std::abs(pct)) + "% " + (pct > 0 ? "more" : "less") + " than " + than;
}

struct StackSeg {
    std::string name;
    double value = 0.0;
    Rgba color;
};

void drawTopRoundedBar(SkCanvas *c, Box b, float r, Rgba color) {
    if (b.h <= 0.5f || b.w <= 0.5f) return;
    const float rad = std::min({r, b.w * 0.5f, b.h});
    SkPaint paint;
    paint.setAntiAlias(true);
    paint.setColor4f(sk(color));
    const SkVector radii[4] = {{rad, rad}, {rad, rad}, {0, 0}, {0, 0}};
    SkRRect rr;
    rr.setRectRadii(b.sk(), radii);
    c->drawRRect(rr, paint);
}

}  // namespace

void App::refreshScreenTime() {
    screenUsage_.refresh(true);
    nextScreenUsage_ = stillwater::svc::monoMs() + 60000;
    dirty_ = true;
}

bool App::screenTimeEvent(const Event &e) {
    if (e.is("screentime/range/day")) {
        stRange_ = "day";
        stOffset_ = 0;
        stSelected_.clear();
        return true;
    }
    if (e.is("screentime/range/week")) {
        stRange_ = "week";
        stOffset_ = 0;
        stSelected_.clear();
        return true;
    }
    if (e.is("screentime/prev")) {
        ++stOffset_;
        stSelected_.clear();
        return true;
    }
    if (e.is("screentime/next")) {
        if (stOffset_ > 0) {
            --stOffset_;
            stSelected_.clear();
        }
        return true;
    }
    if (e.is("screentime/clear_sel")) {
        stSelected_.clear();
        return true;
    }
    std::string appId;
    if (e.under("screentime/app/", &appId)) {
        stSelected_ = (stSelected_ == appId) ? std::string() : appId;
        return true;
    }
    if (e.is("screentime/search")) {
        focus(17);
        return true;
    }
    if (e.is("screentime/search/clear")) {
        stSearch_.clear(stillwater::svc::monoMs());
        focus(17);
        return true;
    }
    if (e.is("screentime/last_toggle")) {
        stExpanded_ = !stExpanded_;
        return true;
    }
    return false;
}

void App::screenTime(float x, float &y, float w) {
    const auto &P = ui_.pal();
    if (!wsApps_) wsApps_ = std::make_unique<stillwater::svc::Apps>();
    wsApps_->poll();
    const auto catalog = wsApps_->get();

    const int spanDays = stRange_ == "day" ? 1 : 7;
    const std::string endIso = ScreenUsage::shiftIsoDate(ScreenUsage::todayIso(), -stOffset_ * spanDays);
    const ScreenPeriodStats stats = screenUsage_.period(endIso, spanDays, catalog.get());

    const ScreenAppUsage *selectedApp = nullptr;
    if (!stSelected_.empty()) {
        for (const auto &a : stats.apps) {
            if (a.id == stSelected_) {
                selectedApp = &a;
                break;
            }
        }
    }

    std::vector<const ScreenAppUsage *> topApps;
    for (const auto &a : stats.apps) {
        if (a.screen >= 60.0) {
            topApps.push_back(&a);
            if (topApps.size() == 3) break;
        }
    }

    const Rgba otherColor = fade(P.colorOnSurfaceVariant, 0.35f);
    const int nBuckets = stRange_ == "day" ? 24 : int(stats.days.size());

    auto bucketTotal = [&](int i) -> double {
        if (stRange_ == "day") return (i >= 0 && i < 24) ? stats.hours[size_t(i)] : 0.0;
        return (i >= 0 && i < int(stats.days.size())) ? stats.days[size_t(i)].screen : 0.0;
    };
    auto appBucketValue = [&](const ScreenAppUsage *a, int i) -> double {
        if (!a) return 0.0;
        if (stRange_ == "day") return (i >= 0 && i < 24) ? a->hours[size_t(i)] : 0.0;
        return (i >= 0 && i < int(a->days.size())) ? a->days[size_t(i)] : 0.0;
    };
    auto stackAt = [&](int i) -> std::vector<StackSeg> {
        if (selectedApp) {
            return {{selectedApp->name, appBucketValue(selectedApp, i), P.primary}};
        }
        std::vector<StackSeg> out;
        double rest = bucketTotal(i);
        for (size_t k = 0; k < topApps.size(); ++k) {
            const double v = appBucketValue(topApps[k], i);
            out.push_back({topApps[k]->name, v, P.chartSeries[k]});
            rest -= v;
        }
        out.push_back({"Other", std::max(0.0, rest), otherColor});
        return out;
    };

    double maxBucket = 0.0;
    for (int i = 0; i < nBuckets; ++i) {
        maxBucket = std::max(maxBucket, selectedApp ? appBucketValue(selectedApp, i) : bucketTotal(i));
    }

    // ── Header ──
    section("screen_time", "Screen time", x, y, w);
    const auto desc = wrap(ui_, "How long each app had the screen while you were using it. Time with the screen locked, or with no input for 5 minutes, doesn't count unless a video is playing.",
                           type::bodySmall, w - 8.f, 4);
    y = lines(ui_, desc, x + 4.f, y + 6.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant) + 12.f;

    // ── Period picker ──
    const std::vector<Segment> rangeOpts = {{"day", "Day"}, {"week", "Week"}};
    segmented(ui_, "screentime/range", x, y, rangeOpts, stRange_, true);
    const float navRight = x + w;
    iconButton(ui_, "screentime/next", navRight - 36.f, y,
               {.icon = "chevron_right", .size = 36.f, .enabled = stOffset_ > 0,
                .tip = stRange_ == "day" ? "Next day" : "Next week"});
    const std::string pLabel = ScreenUsage::formatPeriodLabel(stRange_, endIso, stOffset_);
    label(ui_, pLabel, {navRight - 36.f - 148.f, y, 144.f, 36.f}, type::titleSmall, P.colorOnSurface, Align::Center);
    iconButton(ui_, "screentime/prev", navRight - 36.f - 148.f - 36.f, y,
               {.icon = "chevron_left", .size = 36.f,
                .tip = stRange_ == "day" ? "Previous day" : "Previous week"});
    y += 48.f;

    // ── Summary + stacked chart card ──
    const bool showLegend = !selectedApp && !topApps.empty();
    const float legendH = showLegend ? 26.f : 0.f;
    const float chartH = 148.f;
    const float summaryH = 18.f + 74.f + 12.f + chartH + (showLegend ? 8.f + legendH : 0.f) + 16.f;
    card({x, y, w, summaryH});

    if (selectedApp) {
        iconButton(ui_, "screentime/clear_sel", x + w - 46.f, y + 10.f,
                   {.icon = "close", .size = 36.f, .tip = "Show all apps"});
    }

    const float ix = x + 18.f, iw = w - 36.f;
    float cy = y + 18.f;
    const std::string headLbl = selectedApp ? selectedApp->name
                                            : (stRange_ == "day" ? "Total" : "Daily average");
    label(ui_, elided(ui_, headLbl, type::bodySmall, iw - (selectedApp ? 44.f : 0.f)),
          {ix, cy, iw, 16.f}, type::bodySmall, P.colorOnSurfaceVariant);
    cy += 18.f;

    const double mainSecs = selectedApp ? selectedApp->screen
                                        : (stRange_ == "day" ? stats.screen : stats.screen / 7.0);
    label(ui_, ScreenUsage::formatDuration(mainSecs), {ix, cy, iw, 36.f},
          Font{32.f, 600, true}, P.colorOnSurface);
    cy += 38.f;

    std::string subStr;
    if (selectedApp) {
        subStr = "Open " + ScreenUsage::formatDuration(selectedApp->run) + " · opened " +
                 std::to_string(selectedApp->opens) + (selectedApp->opens == 1 ? " time" : " times");
    } else {
        const std::string cmp = comparisonText(stats.previous, stats.screen, stRange_, stOffset_);
        if (stRange_ == "week") {
            subStr = ScreenUsage::formatDuration(stats.screen) + " in all" + (cmp.empty() ? "" : " · " + cmp);
        } else {
            subStr = cmp;
        }
    }
    if (!subStr.empty()) {
        label(ui_, elided(ui_, subStr, type::bodySmall, iw), {ix, cy, iw, 18.f},
              type::bodySmall, P.colorOnSurfaceVariant);
    }
    cy += 30.f;

    // Stacked bars
    const float barsH = 120.f;
    const float gap = stRange_ == "day" ? 3.f : 12.f;
    const float slotW = nBuckets > 0 ? std::max(1.f, (iw - gap * float(nBuckets - 1)) / float(nBuckets)) : 0.f;
    if (maxBucket > 0.0) {
        fill(ui_, {ix, cy, iw, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
        label(ui_, ScreenUsage::formatDuration(maxBucket), {ix, cy + 2.f, iw, 14.f},
              type::labelSmall.tnum(), P.colorOnSurfaceVariant, Align::Right);
    }
    fill(ui_, {ix, cy + barsH, iw, 1.f}, 0.f, P.outlineVariant);

    SkCanvas *c = ui_.canvas();
    for (int i = 0; i < nBuckets; ++i) {
        const float bx = ix + float(i) * (slotW + gap);
        const std::string barId = "screentime/bar/" + std::to_string(i);
        ui_.hit(barId, {bx, cy, slotW, barsH}, 2.f, kNoHover);
        const bool hov = ui_.over(barId);
        const auto stack = stackAt(i);
        double total = 0.0;
        for (const auto &seg : stack) total += seg.value;

        if (hov && total > 0.0) {
            fill(ui_, {bx, cy, slotW, barsH}, 2.f, fade(P.colorOnSurface, 0.05f));
        }

        if (maxBucket > 0.0 && total > 0.0) {
            int topIdx = -1;
            for (int k = 0; k < int(stack.size()); ++k) {
                if (stack[size_t(k)].value > 0.0) topIdx = k;
            }
            float curY = cy + barsH;
            for (int k = 0; k <= topIdx; ++k) {
                const double v = stack[size_t(k)].value;
                if (v <= 0.0) continue;
                const float h = float(barsH * v / maxBucket);
                if (h < 0.5f) continue;
                curY -= h;
                if (k == topIdx) {
                    drawTopRoundedBar(c, {bx, curY, slotW, h}, 2.f, stack[size_t(k)].color);
                } else {
                    fill(ui_, {bx, curY, slotW, h}, 0.f, stack[size_t(k)].color);
                }
            }
        }

        if (total > 0.0) {
            std::string head;
            if (stRange_ == "day") {
                char buf[32];
                std::snprintf(buf, sizeof buf, "%02d:00–%02d:00", i, (i + 1) % 24);
                head = buf;
            } else if (i < int(stats.days.size())) {
                head = stats.days[size_t(i)].tipLabel;
            }
            std::string tip = head + ": " + ScreenUsage::formatDuration(total);
            int shownParts = 0;
            std::string detail;
            for (const auto &seg : stack) {
                if (seg.value >= 30.0) {
                    ++shownParts;
                    detail += "\n" + seg.name + " " + ScreenUsage::formatDuration(seg.value);
                }
            }
            if (shownParts > 1) tip += detail;
            ui_.tip(barId, tip);
        }
    }

    // Axis labels
    if (stRange_ == "day") {
        for (int h : {0, 6, 12, 18}) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "%02d:00", h);
            const float lx = ix + float(h) * (slotW + gap);
            label(ui_, buf, {lx, cy + barsH + 6.f, 44.f, 16.f}, type::labelSmall.tnum(), P.colorOnSurfaceVariant);
        }
    } else {
        for (int i = 0; i < int(stats.days.size()); ++i) {
            const float lx = ix + float(i) * (slotW + gap);
            const Font lf = (i == int(stats.days.size()) - 1) ? Font{type::labelSmall.size, 500, false} : type::labelSmall;
            label(ui_, stats.days[size_t(i)].shortLabel, {lx, cy + barsH + 6.f, slotW, 16.f},
                  lf, P.colorOnSurfaceVariant, Align::Center);
        }
    }

    if (showLegend) {
        float lx = ix;
        const float ly = cy + barsH + 30.f;
        auto drawLegendItem = [&](const std::string &name, Rgba col) {
            const float tw = textWidth(ui_, name, type::bodySmall);
            if (lx + 16.f + tw > ix + iw) return;
            fill(ui_, {lx, ly + 4.f, 10.f, 10.f}, 3.f, col);
            label(ui_, name, {lx + 16.f, ly, tw + 4.f, 18.f}, type::bodySmall, P.colorOnSurfaceVariant);
            lx += 16.f + tw + 16.f;
        };
        for (size_t k = 0; k < topApps.size(); ++k) drawLegendItem(topApps[k]->name, P.chartSeries[k]);
        drawLegendItem("Other", otherColor);
    }

    y += summaryH + 18.f;

    // ── Apps list ──
    section("screen_time_apps", "Apps", x, y, w);
    const int64_t nowSecs = int64_t(std::time(nullptr));
    const bool use12h = stillwater::timefmt::is12Hour();

    if (stats.apps.empty()) {
        card({x, y, w, 72.f});
        row("screentime/empty",
            std::string("Nothing recorded ") + (stOffset_ == 0 ? "yet" : "for this " + stRange_),
            "The compositor counts the time each app spends in front of you and saves it every minute.",
            "hourglass_empty", x, y, w);
        y += 24.f;
    } else {
        const float rowH = 66.f;
        const double maxScreen = stats.apps.front().screen;
        card({x, y, w, float(stats.apps.size()) * rowH + 8.f});
        float ry = y + 4.f;
        int iconBudget = 6;
        const Font durFont = type::bodyMedium.tnum();
        for (size_t i = 0; i < stats.apps.size(); ++i) {
            const auto &a = stats.apps[i];
            const bool picked = stSelected_ == a.id;
            const bool background = a.screen < 30.0;
            int topIdx = -1;
            for (int k = 0; k < int(topApps.size()); ++k) {
                if (topApps[size_t(k)]->id == a.id) {
                    topIdx = k;
                    break;
                }
            }

            if (i > 0) fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
            const Box hitBox{x + 4.f, ry + 2.f, w - 8.f, rowH - 4.f};
            if (picked) fill(ui_, hitBox, radiusSm, P.secondaryContainer);
            stateLayer(ui_, "screentime/app/" + a.id, hitBox, radiusSm,
                       picked ? P.colorOnSecondaryContainer : P.colorOnSurface, {.zoomHover = false});

            if (const sk_sp<SkImage> img = appIcon(a.iconPath, iconBudget)) {
                c->drawImageRect(img, SkRect::MakeXYWH(x + 18.f, ry + (rowH - 32.f) * 0.5f, 32.f, 32.f),
                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            } else {
                glyph(ui_, "apps", x + 34.f, ry + rowH * 0.5f, 24.f,
                      picked ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant);
            }

            const float cx = x + 64.f, cw = std::max(0.f, w - 82.f);
            const std::string durStr = background ? "In the background" : ScreenUsage::formatDuration(a.screen);
            const Rgba fg = picked ? P.colorOnSecondaryContainer : P.colorOnSurface;
            const Rgba subFg = picked ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant;
            const Font shownDurFont = background ? type::bodySmall : durFont;
            const float durW = textWidth(ui_, durStr, shownDurFont);

            text(ui_, elided(ui_, a.name, type::bodyMedium, std::max(0.f, cw - durW - 12.f)),
                 cx, ry + 21.f, type::bodyMedium, fg);
            text(ui_, durStr, cx + cw, ry + 21.f, shownDurFont, background ? subFg : fg, Align::Right);

            if (!background) {
                fill(ui_, {cx, ry + 30.f, cw, 4.f}, 2.f, fade(P.colorOnSurfaceVariant, 0.15f));
                const float fillW = maxScreen > 0.0 ? std::max(4.f, cw * float(a.screen / maxScreen)) : 0.f;
                const Rgba barCol = picked ? P.primary : (topIdx >= 0 ? P.chartSeries[topIdx] : otherColor);
                if (fillW > 0.f) fill(ui_, {cx, ry + 30.f, fillW, 4.f}, 2.f, barCol);
            }

            std::string sub = "Open " + ScreenUsage::formatDuration(a.run) + " · opened " +
                              std::to_string(a.opens) + (a.opens == 1 ? " time" : " times");
            if (a.lastUsed > 0) {
                sub += " · last used " + lowerStr(ScreenUsage::formatWhen(a.lastUsed, nowSecs, use12h));
            }
            text(ui_, elided(ui_, sub, type::bodySmall, cw), cx, ry + (background ? 44.f : 52.f),
                 type::bodySmall, subFg);
            ry += rowH;
        }
        y += float(stats.apps.size()) * rowH + 24.f;
    }

    // ── Last used ──
    sectionY_["last_used"] = y - 64.f;
    label(ui_, "Last used", {x + 4.f, y, std::max(0.f, w - 232.f), 40.f}, type::titleMedium, P.primary);
    stSearchBox_ = {x + w - 220.f, y, 220.f, 40.f};
    auto searchDisp = stSearch_;
    if (focus_ == 17 && !preedit_.empty()) searchDisp.text.insert(searchDisp.cursor, preedit_);
    searchField(ui_, "screentime/search", stSearchBox_, searchDisp,
                {.placeholder = "Find an app", .focused = focus_ == 17});
    if (focus_ == 17) preedit(stSearchBox_, stSearch_, false);
    y += 48.f;

    const auto allLast = screenUsage_.lastUsed(catalog.get());
    const std::string q = lowerStr(stSearch_.text);
    std::vector<const ScreenLastUsedRow *> matching;
    matching.reserve(allLast.size());
    for (const auto &r : allLast) {
        if (q.empty() || lowerStr(r.name).find(q) != std::string::npos) matching.push_back(&r);
    }

    constexpr size_t kLimit = 8;
    const bool showAll = stExpanded_ || !q.empty();
    const size_t shownCount = showAll ? matching.size() : std::min(kLimit, matching.size());
    const bool hasMore = q.empty() && matching.size() > kLimit;

    if (matching.empty()) {
        card({x, y, w, 56.f});
        label(ui_, "No app matches", {x + 18.f, y, w - 36.f, 56.f}, type::bodyMedium, P.colorOnSurfaceVariant);
        y += 72.f;
    } else {
        const float rowH = 52.f;
        const float btnH = hasMore ? 48.f : 0.f;
        card({x, y, w, float(shownCount) * rowH + btnH + 8.f});
        float ry = y + 4.f;
        int iconBudget = 6;
        for (size_t i = 0; i < shownCount; ++i) {
            const auto *r = matching[i];
            if (i > 0) fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
            if (const sk_sp<SkImage> img = appIcon(r->iconPath, iconBudget)) {
                c->drawImageRect(img, SkRect::MakeXYWH(x + 18.f, ry + (rowH - 28.f) * 0.5f, 28.f, 28.f),
                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            } else {
                glyph(ui_, "apps", x + 32.f, ry + rowH * 0.5f, 22.f, P.colorOnSurfaceVariant);
            }
            const std::string whenStr = ScreenUsage::formatWhen(r->lastUsed, nowSecs, use12h);
            const float whenW = textWidth(ui_, whenStr, type::bodySmall);
            const float nameW = std::max(0.f, w - 82.f - whenW - 12.f);
            label(ui_, elided(ui_, r->name, type::bodyMedium, nameW), {x + 60.f, ry, nameW, rowH},
                  type::bodyMedium, P.colorOnSurface);
            label(ui_, whenStr, {x + w - 18.f - whenW, ry, whenW, rowH},
                  type::bodySmall, r->lastUsed > 0 ? P.colorOnSurface : P.colorOnSurfaceVariant, Align::Right);
            ry += rowH;
        }
        if (hasMore) {
            fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0.f, fade(P.outlineVariant, 0.6f));
            const Box btnBox{x + 4.f, ry + 2.f, w - 8.f, btnH - 4.f};
            stateLayer(ui_, "screentime/last_toggle", btnBox, radiusSm, P.primary);
            const std::string lbl = stExpanded_ ? "Show fewer"
                                                : ("Show all " + std::to_string(matching.size()) + " apps");
            label(ui_, lbl, btnBox, type::labelLarge, P.primary, Align::Center);
        }
        y += float(shownCount) * rowH + btnH + 24.f;
    }
}

}  // namespace settings
