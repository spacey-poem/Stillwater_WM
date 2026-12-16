#include "app.hpp"
#include <algorithm>
namespace settings {
using namespace kit;
namespace {

std::vector<Segment> toSegments(const std::vector<stillwater::video::Choice> &choices) {
    std::vector<Segment> out;
    out.reserve(choices.size());
    for (const auto &c : choices) out.push_back({c.value, c.label, {}, {}});
    return out;
}

float fitSegmentPadding(Ui &ui, const std::vector<Segment> &opts, float maxW) {
    for (float pad : {12.f, 9.f, 6.f}) {
        if (segmentedWidth(ui, opts, pad) <= maxW) return pad;
    }
    return 6.f;
}

}  // namespace

void App::drawPlayerBanner(float x, float &y, float w, bool dirty, const std::string &suffix) {
    const auto &p = ui_.pal();
    const PillSpec applySpec{.text = "Apply", .icon = "check", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !readOnly_};
    const PillSpec revertSpec{.text = "Revert", .icon = "undo", .variant = PillVariant::Text, .zoomHover = true};
    const float applyW = pillWidth(ui_, applySpec), revertW = pillWidth(ui_, revertSpec);
    const float btnsW = dirty ? (applyW + revertW + 24.f) : 0.f;
    const std::string title = dirty ? "Unsaved changes"
                                    : (playerNotice_.empty() ? "These are the settings in force." : playerNotice_);
    const std::string sub = dirty ? (readOnly_ ? "Read-only mode does not write player.conf."
                                               : "Apply to save and update any playing video.")
                                  : "";
    const float textMaxW = std::max(120.f, w - 68.f - btnsW);
    const auto titleLines = wrap(ui_, title, type::bodyMedium, textMaxW, 3);
    const auto subLines = sub.empty() ? std::vector<std::string>{} : wrap(ui_, sub, type::bodySmall, textMaxW, 2);
    const float textH = 18.f * float(titleLines.size()) + (subLines.empty() ? 0.f : 4.f + 16.f * float(subLines.size()));
    const float cardH = std::max(56.f, textH + 24.f);

    if (dirty) {
        rect(ui_, {x, y, w, cardH}, ui_.shapeRadius(cardH), fade(p.primaryContainer, 0.55f), 1, fade(p.primary, 0.35f));
    } else {
        card({x, y, w, cardH});
    }
    const auto fg = dirty ? p.colorOnPrimaryContainer : p.colorOnSurface;
    const auto fgSub = dirty ? fade(p.colorOnPrimaryContainer, 0.8f) : p.colorOnSurfaceVariant;
    glyph(ui_, dirty ? "tune" : "check_circle", x + 28, y + cardH / 2.f, 20, dirty ? p.primary : p.colorOnSurfaceVariant);

    const float textTop = y + (cardH - textH) / 2.f + 13.f;
    const float nextB = lines(ui_, titleLines, x + 50, textTop, 18, type::bodyMedium, fg);
    if (!subLines.empty()) lines(ui_, subLines, x + 50, nextB + 20, 16, type::bodySmall, fgSub);

    if (dirty) {
        const float by = y + (cardH - 40.f) / 2.f;
        pillButton(ui_, "player/revert" + suffix, x + w - 16 - applyW - 8 - revertW, by, revertSpec);
        pillButton(ui_, "player/apply" + suffix, x + w - 16 - applyW, by, applySpec);
    }
    y += cardH + 16;
}

stillwater::video::PrefMap App::playerShown() const {
    return stillwater::video::resolvePrefs(playerDraftPreset_, playerDraftValues_, status_.battery.profile == "power-saver");
}

bool App::playerDirty() const {
    return playerDraftPreset_ != playerSaved_.preset ||
           (playerDraftPreset_ == "custom" && playerDraftValues_ != playerSaved_.custom);
}

void App::player(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const auto shown = playerShown();
    const bool dirty = playerDirty();

    section("player", "Video player", x, y, w);
    const auto subLines = wrap(ui_,
        "How Music, YouTube and Watchlist play video inside the compositor (vo=libmpv OpenGL). Saver keeps the player cool; the rest is yours to tune.",
        type::bodySmall, w - 8, 3);
    if (!subLines.empty()) {
        lines(ui_, subLines, x + 4, y + 10, 16, type::bodySmall, p.colorOnSurfaceVariant);
        y += 8.f + 16.f * float(subLines.size());
    }

    drawPlayerBanner(x, y, w, dirty, "/top");

    // ── Mode ──
    label(ui_, "Mode", {x + 4, y, w - 8, 32}, type::titleMedium, p.primary);
    y += 36;

    const auto presetSegs = toSegments(stillwater::video::playerPresets());
    const float presetPad = fitSegmentPadding(ui_, presetSegs, w - 32);
    const auto presetHelp = wrap(ui_, stillwater::video::presetDescription(playerDraftPreset_), type::bodySmall, w - 36, 3);
    const float presetRowH = 38.f + 16.f * float(presetHelp.size()) + 44.f;
    const auto pathHelp = wrap(ui_,
        "Built-in OpenGL renderer (vo=libmpv) draws directly into a compositor canvas instead of an external window, so all decoding, scaling and output options apply.",
        type::bodySmall, w - 72, 3);
    const float pathRowH = 38.f + 16.f * float(pathHelp.size());
    card({x, y, w, presetRowH + pathRowH + 8.f});

    float ry = y + 4.f;
    glyph(ui_, "bolt", x + 28, ry + 20, 20, p.colorOnSurfaceVariant);
    text(ui_, "Preset", x + 50, ry + 24, type::bodyMedium, p.colorOnSurface);
    lines(ui_, presetHelp, x + 18, ry + 45, 16, type::bodySmall, p.colorOnSurfaceVariant);
    segmented(ui_, "player/preset", x + 16, ry + presetRowH - 42.f, presetSegs, playerDraftPreset_, true, presetPad);
    ry += presetRowH;

    fill(ui_, {x + 16, ry, w - 32, 1}, 0, fade(p.outlineVariant, 0.6f));
    glyph(ui_, "route", x + 28, ry + 20, 20, p.colorOnSurfaceVariant);
    text(ui_, "Picture path", x + 50, ry + 24, type::bodyMedium, p.colorOnSurface);
    text(ui_, "vo=libmpv OpenGL", x + w - 18, ry + 24, type::labelMedium, p.primary, Align::Right);
    lines(ui_, pathHelp, x + 50, ry + 45, 16, type::bodySmall, p.colorOnSurfaceVariant);
    y += presetRowH + pathRowH + 24.f;

    // ── Option groups ──
    static constexpr const char *kGroups[] = {"Frames", "Buffering", "Decoding", "Scaling", "Output"};
    const auto &allOpts = stillwater::video::playerOptions();
    for (const char *group : kGroups) {
        std::vector<const stillwater::video::PlayerOption *> groupOpts;
        for (const auto &o : allOpts) if (o.group == group) groupOpts.push_back(&o);
        if (groupOpts.empty()) continue;

        label(ui_, group, {x + 4, y, w - 8, 32}, type::titleMedium, p.primary);
        y += 36;

        struct LayoutRow {
            const stillwater::video::PlayerOption *opt;
            std::vector<Segment> segs;
            std::vector<std::string> helpLines;
            float pad;
            float height;
        };
        std::vector<LayoutRow> rows;
        float totalH = 8.f;
        for (const auto *o : groupOpts) {
            auto segs = toSegments(o->choices);
            const float pad = fitSegmentPadding(ui_, segs, w - 32);
            const std::string help = o->help + (o->live ? "" : " Takes effect from the next video.");
            auto hl = wrap(ui_, help, type::bodySmall, w - 36, 3);
            const float rh = 34.f + 16.f * float(hl.size()) + 44.f;
            totalH += rh;
            rows.push_back({o, std::move(segs), std::move(hl), pad, rh});
        }
        card({x, y, w, totalH});
        ry = y + 4.f;
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto &r = rows[i];
            if (i > 0) fill(ui_, {x + 16, ry, w - 32, 1}, 0, fade(p.outlineVariant, 0.6f));
            text(ui_, r.opt->label, x + 18, ry + 23, type::bodyMedium, p.colorOnSurface);
            if (!r.opt->live) text(ui_, "Next video", x + w - 18, ry + 23, type::labelSmall, p.colorOnSurfaceVariant, Align::Right);
            lines(ui_, r.helpLines, x + 18, ry + 43, 16, type::bodySmall, p.colorOnSurfaceVariant);
            const auto it = shown.find(r.opt->key);
            const std::string curVal = it != shown.end() ? it->second : "";
            segmented(ui_, "player/opt/" + r.opt->key, x + 16, ry + r.height - 42.f, r.segs, curVal, true, r.pad);
            ry += r.height;
        }
        y += totalH + 16.f;
    }

    if (dirty) drawPlayerBanner(x, y, w, true, "/bottom");
}

}  // namespace settings
