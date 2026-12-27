// Settings > System > Language & Region (pages/language.cpp):
//   - Display Language selector ('default' built-in + installed .swlang UI catalogs)
//   - Installed Language Packs summary & quick links to Plugins / Input & IME
//   - Live BiDi/RTL and plural-form preview for installed catalogs
#include "app.hpp"
#include "util/i18n.hpp"

#include <algorithm>

namespace settings {
using namespace kit;
namespace i18n = stillwater::i18n;
namespace plugins = stillwater::plugins;

namespace {

void sendWmCommand(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return;
    sendLine(fd, line + "\n");
    ::close(fd);
}

std::string groupDisplayTitle(const Group &g) {
    return i18n::tr("settings.group." + g.id, g.title);
}

}  // namespace

void App::languagePage(float x, float &y, float w) {
    pkgRefresh(false);
    langRefresh();
    const auto &P = ui_.pal();

    // ── Display Language ──
    section("display_language", i18n::tr("settings.language.displaySection", "Display Language"), x, y, w);
    {
        const float rowH = 64.f;
        card({x, y, w, float(uiLangs_.size()) * rowH + 8.f});
        float yy = y + 4.f;
        for (size_t i = 0; i < uiLangs_.size(); ++i) {
            const auto &u = uiLangs_[i];
            if (i > 0) fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            const bool active = (u.isDefault && (langCfg_.uiLanguage.empty() || langCfg_.uiLanguage == "default")) ||
                                (!u.isDefault && (langCfg_.uiLanguage == u.id || langCfg_.uiLanguage == u.pkgId ||
                                                  langCfg_.uiLanguage == u.locale));
            std::string sub = u.locale + (u.direction == "rtl" ? " · RTL" : " · LTR");
            if (!u.isDefault) {
                sub += " · " + i18n::trn("settings.language.msgCount", "{n} string", "{n} strings", int64_t(u.messageCount));
            } else {
                sub += " · " + i18n::tr("settings.language.builtinFallback", "Built-in fallback");
            }
            const PillSpec useBtn{
                .text = active ? i18n::tr("common.active", "Active") : i18n::tr("common.use", "Use"),
                .variant = active ? PillVariant::Filled : PillVariant::Tonal,
                .compact = true,
                .zoomHover = true,
                .enabled = !active && !readOnly_,
            };
            const float uw = pillWidth(ui_, useBtn);
            listRow(ui_, "lang/uiRow/" + u.id, {x + 4, yy, w - 8, rowH - 4.f},
                    {.icon = active ? "check_circle" : "translate",
                     .text = u.nativeName,
                     .supportingText = sub,
                     .trailingWidth = uw + 12.f,
                     .flags = kNoHover});
            pillButton(ui_, "lang/useUi/" + u.id, x + w - 16 - uw, yy + 14.f, useBtn);
            yy += rowH;
        }
        y += float(uiLangs_.size()) * rowH + 24.f;
    }

    // ── Installed Language Packs ──
    section("packs", i18n::tr("settings.language.packsSection", "Language Packs"), x, y, w);
    {
        std::vector<const plugins::Package *> langPkgs;
        for (const auto &p : pkgs_)
            if (!p.manifest.languages.empty()) langPkgs.push_back(&p);

        const float headerH = 68.f;
        const float packRowsH = langPkgs.empty() ? 56.f : float(langPkgs.size()) * 64.f;
        card({x, y, w, headerH + packRowsH + 8.f});
        float yy = y + 4.f;

        const PillSpec imeBtn{.text = i18n::tr("settings.language.inputBtn", "Input & IME"),
                              .icon = "keyboard",
                              .variant = PillVariant::Tonal,
                              .compact = true,
                              .zoomHover = true};
        const PillSpec pkgBtn{.text = i18n::tr("settings.ime.managePacks", "Manage packs"),
                              .icon = "extension",
                              .variant = PillVariant::Tonal,
                              .compact = true,
                              .zoomHover = true};
        const float iw = pillWidth(ui_, imeBtn), pw = pillWidth(ui_, pkgBtn);
        const float trailW = iw + pw + 20.f;
        const auto countSub = i18n::trn("settings.language.packCount", "{n} language pack installed",
                                        "{n} language packs installed", int64_t(langPkgs.size()));
        listRow(ui_, "lang/packsSummary", {x + 4, yy, w - 8, headerH - 4.f},
                {.icon = "language",
                 .text = i18n::tr("settings.language.installedTitle", "Installed .swlang packages"),
                 .supportingText = countSub,
                 .trailingWidth = trailW,
                 .flags = kNoHover});
        pillButton(ui_, "lang/openIme", x + w - 16 - iw - 8 - pw, yy + 16.f, pkgBtn);
        pillButton(ui_, "lang/goIme", x + w - 16 - iw, yy + 16.f, imeBtn);
        yy += headerH;

        if (langPkgs.empty()) {
            fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            label(ui_,
                  i18n::tr("settings.language.noneInstalled",
                           "No third-party language packs found in ~/Languages; using built-in 'default'."),
                  {x + 20, yy + 12, w - 40, 32}, type::bodySmall, P.colorOnSurfaceVariant);
        } else {
            for (const auto *p : langPkgs) {
                fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
                const bool on = pkgEnabled_.enabled(p->manifest.id);
                size_t inputs = 0, uis = 0;
                for (const auto &ld : p->manifest.languages) {
                    if (ld.ui && !ld.ui->catalog.empty()) ++uis;
                    inputs += ld.inputs.size();
                }
                std::string detail = on ? i18n::tr("common.enabled", "Enabled") : i18n::tr("common.disabled", "Disabled");
                if (uis) detail += " · " + i18n::trn("settings.language.uiCatalogs", "{n} UI catalog", "{n} UI catalogs", int64_t(uis));
                if (inputs) detail += " · " + i18n::trn("settings.language.inputSources", "{n} input", "{n} inputs", int64_t(inputs));
                if (!p->manifest.imePart.empty()) detail += " · WASM IME";
                if (plugins::hasCorrector(p->manifest)) detail += " · " + i18n::tr("settings.language.ownCorrector", "Own autocorrect");
                listRow(ui_, "lang/pkgRow/" + p->manifest.id, {x + 4, yy, w - 8, 60},
                        {.icon = on ? "translate" : "extension_off",
                         .text = p->manifest.name.empty() ? p->manifest.id : p->manifest.name,
                         .supportingText = detail,
                         .flags = kClick});
                yy += 64.f;
            }
        }
        y += headerH + packRowsH + 24.f;
    }

    // ── Preview ──
    section("preview", i18n::tr("settings.language.previewSection", "Localization & Direction Preview"), x, y, w);
    {
        const std::string loc = i18n::activeLocale();
        const std::string dir = i18n::activeRtl() ? "RTL" : "LTR";
        const std::string sampleOne = i18n::trn("settings.ime.sources", "{n} source available", "{n} sources available", 1);
        const std::string sampleMany = i18n::trn("settings.ime.sources", "{n} source available", "{n} sources available", 5);
        const std::string activeSummary =
            i18n::tr("settings.language.activeSummary", "Active locale") + ": " + loc + " (" + dir + ")";
        card({x, y, w, 128});
        float yy = y + 4.f;
        listRow(ui_, "lang/previewLocale", {x + 4, yy, w - 8, 56},
                {.icon = "text_rotation_none",
                 .text = activeSummary,
                 .supportingText = groupDisplayTitle(groups()[1]) + " · " + sampleOne + " / " + sampleMany,
                 .flags = kNoHover});
        yy += 56.f;
        fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        label(ui_,
              i18n::tr("settings.language.packHint",
                       "Install or scaffold .swlang packs with stillwater-pkg init-lang / pack / install."),
              {x + 20, yy + 14, w - 40, 36}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 144.f;
    }
}

bool App::languageEvent(const Event &e) {
    std::string tail;
    if (e.under("lang/useUi/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, i18n::tr("settings.readOnly.notice", "Read-only mode: language config not changed.")});
        } else {
            langCfg_.load();
            langCfg_.uiLanguage = tail;
            langCfg_.save();
            plugins::syncGlobalUiLanguage(langCfg_, pkgs_, pkgEnabled_);
            ui_.gpu().invalidateTextCache();
            sendWmCommand("SET_UI_LANGUAGE " + tail);
        }
        dirty_ = true;
        return true;
    }
    if (e.is("lang/openIme")) {
        navigate("plugins");
        return true;
    }
    if (e.is("lang/goIme")) {
        navigate("ime");
        return true;
    }
    if (e.under("lang/pkgRow/", &tail)) {
        navigate("plugins/" + tail);
        return true;
    }
    return false;
}

}  // namespace settings
