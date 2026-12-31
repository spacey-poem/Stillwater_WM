// Input > IME: autocorrect, the words it learned (with the agy review),
// the personal dictionary and the vocabulary lists. The files and the
// duplicate check are ImeStore's (ime_store.hpp).
//
// The dictionary is a search box and an add box, not every word at once:
// it grows into the thousands (the browsers' lists are merged into it).
// The add box says as you type whether the word is already in the
// personal or the general dictionary, and Add stays off until it isn't.
#include "app.hpp"
#include "util/i18n.hpp"

#include <algorithm>

namespace settings {
using namespace kit;
namespace i18n = stillwater::i18n;
using stillwater::svc::monoMs;

namespace {
constexpr size_t kMaxResults = 30;      // dictionary matches shown
constexpr size_t kMaxSuggestions = 60;  // suggested words shown

void wmSendLine(const std::string &line) {
    const int fd = connectWm();
    if (fd < 0) return;
    sendLine(fd, line + "\n");
    ::close(fd);
}
}  // namespace

void App::langRefresh() {
    langCfg_.load();
    langSources_ = stillwater::plugins::collectInputSources(pkgs_, pkgEnabled_);
    uiLangs_ = stillwater::plugins::collectUiLanguages(pkgs_, pkgEnabled_);
    stillwater::plugins::syncGlobalUiLanguage(langCfg_, pkgs_, pkgEnabled_);
}

// Each language once: the inputs' (the active one's, where a language has several), then those whose pack is gone but
// whose words are still here.
std::vector<std::pair<std::string, stillwater::plugins::ResolvedInputSource>> App::imeLanguages() {
    namespace pl = stillwater::plugins;
    std::vector<std::pair<std::string, pl::ResolvedInputSource>> out;
    auto at = [&](const std::string &lang) {
        return std::find_if(out.begin(), out.end(), [&](const auto &l) { return pl::wordLanguage(l.second.locale) == lang; });
    };
    for (const auto &s : langSources_) {
        const std::string name = s.nativeName.substr(0, s.nativeName.find(" ("));
        if (const auto it = at(pl::wordLanguage(s.locale)); it == out.end()) out.emplace_back(name.empty() ? s.locale : name, s);
        else if (s.id == langCfg_.activeInput) it->second = s;
    }
    for (const std::string &lang : pl::PersonalWords::languages()) {
        if (at(lang) != out.end()) continue;
        pl::ResolvedInputSource s;
        s.locale = lang;
        if (pl::PersonalWords w; w.open(lang) && !w.words().empty()) out.emplace_back(lang, s);
    }
    return out;
}

void App::imeLanguageSync() {
    namespace pl = stillwater::plugins;
    const auto all = imeLanguages();
    if (all.empty()) return;
    const std::string active = pl::wordLanguage(pl::resolveInputSource(langCfg_.activeInput, langSources_).locale);
    const auto *pick = &all.front().second;
    for (const std::string &want : {active, imeLang_})
        for (const auto &l : all)
            if (pl::wordLanguage(l.second.locale) == want) pick = &l.second;
    const std::string lang = pl::wordLanguage(pick->locale);
    // (A read-only run makes no folder.)
    if (const auto have = pl::PersonalWords::languages(); readOnly_ && std::find(have.begin(), have.end(), lang) == have.end()) return;
    const std::string was = ime_.language();
    if (ime_.setLanguage(*pick) && ime_.language() != was) {
        imeNote_.clear();
        imeChromeNote_.clear();
    }
}

void App::ime(float x, float &y, float w) {
    pkgRefresh(false);
    langRefresh();
    imeLanguageSync();
    ime_.refresh();
    const auto &P = ui_.pal();

    // ── Input & Autocorrect ── (keep top section anchored here)
    // ── Languages & Input ──
    section("languages", i18n::tr("settings.ime.languages", "Languages & Input"), x, y, w);
    {
        const bool ext = langCfg_.imeMode == "external";
        card({x, y, w, 128});
        float yy = y + 4;
        const std::vector<Segment> modes = {
            {.value = "stillwater", .label = i18n::tr("settings.ime.mode.stillwater", "Stillwater")},
            {.value = "external", .label = i18n::tr("settings.ime.mode.external", "Fcitx5 / IBus")},
        };
        const float sw = segmentedWidth(ui_, modes);
        listRow(ui_, "ime/modeRow", {x + 4, yy, w - 8, 60},
                {.icon = "translate", .text = i18n::tr("settings.ime.backend", "Input method backend"),
                 .supportingText = ext ? i18n::tr("settings.ime.backend.external", "Stillwater steps aside so Fcitx5 or IBus can hold the seat")
                                       : i18n::tr("settings.ime.backend.stillwater", "Stillwater autocorrect and .swlang WASM input methods"),
                 .trailingWidth = sw + 12.f, .flags = kNoHover});
        segmented(ui_, "ime/mode", x + w - 16 - sw, yy + 12, modes, langCfg_.imeMode, true);
        yy += 60;
        fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        const PillSpec pkgBtn{.text = i18n::tr("settings.ime.managePacks", "Manage packs"), .icon = "extension", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float pw = pillWidth(ui_, pkgBtn);
        listRow(ui_, "ime/packsRow", {x + 4, yy, w - 8, 60},
                {.icon = "language", .text = i18n::tr("settings.ime.installedSources", "Installed language sources"),
                 .supportingText = i18n::trn("settings.ime.sources", "{n} source available", "{n} sources available", int64_t(langSources_.size())),
                 .trailingWidth = pw + 12.f, .flags = kNoHover});
        pillButton(ui_, "ime/managePacks", x + w - 16 - pw, yy + 14, pkgBtn);
        y += 144;

        card({x, y, w, float(langSources_.size()) * 64.f + 8.f});
        yy = y + 4;
        for (size_t i = 0; i < langSources_.size(); ++i) {
            const auto &s = langSources_[i];
            if (i > 0) fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            const bool active = s.id == langCfg_.activeInput || (i == 0 && langCfg_.activeInput.empty());
            std::string sub = s.locale;
            if (!s.xkb.layout.empty()) sub += " · XKB " + s.xkb.layout + (s.xkb.variant.empty() ? "" : "/" + s.xkb.variant);
            if (s.imeKind != "none") sub += " · IME (" + s.imeKind + ")";
            if (s.autocorrect.any()) sub += " · autocorrect";
            const PillSpec useBtn{.text = active ? i18n::tr("common.active", "Active") : i18n::tr("common.use", "Use"),
                                  .variant = active ? PillVariant::Filled : PillVariant::Tonal,
                                  .compact = true, .zoomHover = true, .enabled = !active && !readOnly_};
            const float uw = pillWidth(ui_, useBtn);
            listRow(ui_, "ime/srcRow/" + s.id, {x + 4, yy, w - 8, 60},
                    {.icon = active ? "radio_button_checked" : "keyboard",
                     .text = s.title + (s.badge.empty() ? "" : " [" + s.badge + "]"),
                     .supportingText = sub,
                     .trailingWidth = uw + 12.f, .flags = kNoHover});
            pillButton(ui_, "ime/useSrc/" + s.id, x + w - 16 - uw, yy + 14, useBtn);
            yy += 64;
        }
        y += float(langSources_.size()) * 64.f + 24.f;
    }

    // ── Input & Autocorrect ──
    section("input", i18n::tr("settings.ime.typing", "Typing & Autocorrect"), x, y, w);
    {
        card({x, y, w, 200});
        float yy = y + 4;
        listRow(ui_, "ime/sentenceGestures", {x + 4, yy, w - 8, 64},
                {.icon = "keyboard_double_arrow_left", .text = i18n::tr("settings.ime.sentenceGestures", "Sentence gestures"),
                 .supportingText = "Double-tap and hold Backspace to delete a sentence, or Left/Right to jump between sentences",
                 .zoomHover = true, .trailingWidth = 72.f, .flags = kClick});
        toggleSwitch(ui_, "ime/sentenceGestures/sw", x + w - 64, yy + 18, ime_.sentenceGestures(), true, false);
        yy += 64;

        listRow(ui_, "ime/autocorrect", {x + 4, yy, w - 8, 64},
                {.icon = "spellcheck", .text = i18n::tr("settings.ime.autocorrect", "Autocorrect"),
                 .supportingText = i18n::tr("settings.ime.autocorrect.desc", "Fixes obvious typos as you finish a word, in apps that support it"),
                 .zoomHover = true, .trailingWidth = 72.f, .flags = kClick});
        toggleSwitch(ui_, "ime/autocorrect/sw", x + w - 64, yy + 18, ime_.autocorrect(), true, false);
        yy += 64;

        listRow(ui_, "ime/autoclose", {x + 4, yy, w - 8, 64},
                {.icon = "code", .text = i18n::tr("settings.ime.autoclose", "Auto-close brackets & quotes"),
                 .supportingText = i18n::tr("settings.ime.autoclose.desc", "Puts in the closing ), ], } or \" as you type the opening one"),
                 .zoomHover = true, .trailingWidth = 72.f, .flags = kClick});
        toggleSwitch(ui_, "ime/autoclose/sw", x + w - 64, yy + 18, ime_.autoclose(), true, false);
        y += 216;
    }

    // ── Suggested words ──
    std::string whose;  // the language, where there are several
    section("suggestions", i18n::tr("settings.ime.suggestions", "Suggested words"), x, y, w);
    // ── Whose words ── (each language has its own)
    if (const auto all = imeLanguages(); all.size() > 1) {
        for (const auto &[name, s] : all)
            if (stillwater::plugins::wordLanguage(s.locale) == ime_.language()) whose = name + ". ";
        label(ui_, i18n::tr("settings.ime.wordsFor", "Your words in"), {x + 4, y, w - 8, 20}, type::labelLarge, P.colorOnSurfaceVariant);
        y += 26;
        float px = x;
        for (const auto &[name, s] : all) {
            const std::string lang = stillwater::plugins::wordLanguage(s.locale);
            const bool on = lang == ime_.language();
            const PillSpec pill{.text = name, .variant = on ? PillVariant::Filled : PillVariant::Tonal, .compact = true, .zoomHover = true,
                                .enabled = on || !ime_.languageBusy()};
            const float pw = pillWidth(ui_, pill);
            if (px > x && px + pw > x + w) px = x, y += 40;
            pillButton(ui_, "ime/lang/" + lang, px, y, pill);
            px += pw + 8;
        }
        y += 52;
    }
    cliAgentCard(x, y, w);
    {
        const auto &sugs = ime_.suggestions();
        const bool reviewRow = ime_.reviewAvailable() || ime_.reviewState() != "idle";
        if (sugs.empty() && !reviewRow) {
            card({x, y, w, 64});
            row("ime/sug/none", i18n::tr("settings.ime.nothingToReview", "Nothing to review"),
                i18n::tr("settings.ime.nothingToReview.desc", "Words you undo a correction of, or keep typing on different days, show up here."), "history", x, y, w);
            y += 24;
        } else {
            const size_t shown = std::min(sugs.size(), kMaxSuggestions);
            const bool more = sugs.size() > shown;
            const float h = 8.f + 64.f * float(shown + (reviewRow ? 1 : 0)) + (more ? 32.f : 0.f);
            card({x, y, w, h});
            float yy = y + 4;
            if (reviewRow) {
                // agy sorts the queue in batches: real words and terms go into
                // the dictionary (one already there is rejected instead), typos
                // stay here with its reason. It sees only the words.
                const PillSpec pill{.text = ime_.reviewState() == "failed" ? "Try again" : "Review", .icon = "auto_awesome",
                                    .variant = PillVariant::Filled, .zoomHover = true, .enabled = ime_.reviewAvailable()};
                const float pw = pillWidth(ui_, pill);
                listRow(ui_, "ime/reviewRow", {x + 4, yy, w - 8, 64},
                        {.icon = "auto_awesome", .text = "Let the CLI agent go through these",
                         .supportingText = ime_.reviewState() == "idle"
                                               ? "It adds the real words and terms and leaves typos for you. The words are sent to the agent."
                                               : ime_.reviewText(),
                         .trailingWidth = pw + 16.f, .flags = kNoHover});
                pillButton(ui_, "ime/review", x + w - 16 - pw, yy + 16, pill);
                yy += 64;
            }
            const PillSpec add{.text = "Add", .icon = "add", .variant = PillVariant::Filled, .zoomHover = true};
            const PillSpec later{.text = "Not now", .variant = PillVariant::Tonal, .zoomHover = true};
            const PillSpec never{.text = "Never", .variant = PillVariant::Text, .zoomHover = true};
            const float aw = pillWidth(ui_, add), lw = pillWidth(ui_, later), nw = pillWidth(ui_, never);
            const float trail = aw + lw + nw + 32.f;
            for (size_t i = 0; i < shown; ++i) {
                const auto &s = sugs[i];
                listRow(ui_, "ime/sugRow/" + s.word, {x + 4, yy, w - 8, 64},
                        {.icon = s.source == "undo" ? "undo" : "history", .text = s.word,
                         .supportingText = !s.note.empty()        ? "agy: " + s.note
                                           : s.source == "undo" ? "You undid autocorrect's change to this word"
                                                                : "You've typed this on several days and autocorrect doesn't know it",
                         .trailingWidth = trail, .flags = kNoHover});
                float px = x + w - 16 - nw;
                pillButton(ui_, "ime/sug/never/" + s.word, px, yy + 16, never);
                px -= 8 + lw;
                pillButton(ui_, "ime/sug/later/" + s.word, px, yy + 16, later);
                px -= 8 + aw;
                pillButton(ui_, "ime/sug/add/" + s.word, px, yy + 16, add);
                yy += 64;
            }
            if (more)
                label(ui_, std::to_string(sugs.size() - shown) + " more after these", {x + 20, yy, w - 40, 28}, type::bodySmall,
                      P.colorOnSurfaceVariant);
            y += h + 16;
        }
    }

    // ── Dictionary ──
    section("dictionary", i18n::tr("settings.ime.dictionary", "Dictionary"), x, y, w);
    {
        const float pad = 16, inner = w - 2 * pad;
        const auto intro = wrap(ui_,
                                whose + (ime_.shared()
                                    ? i18n::tr("settings.ime.dictionary.shared", "Words here are never autocorrected. GTK apps have them too, and what you add to the dictionary there shows up here.")
                                    : i18n::tr("settings.ime.dictionary.private", "Words here are never autocorrected. They are for autocorrect only.")),
                                type::bodySmall, inner, 4);

        // The add box's verdict: the last add's outcome, else the live check.
        std::string verdict;
        bool verdictOk = false;
        const bool typed = !imeAdd_.text.empty() && imeAdd_.text.find_first_not_of(' ') != std::string::npos;
        std::string addError = typed ? ime_.check(imeAdd_.text) : std::string();
        if (!imeNote_.empty()) { verdict = imeNote_; verdictOk = imeNoteOk_; }
        else if (typed) {
            verdict = addError.empty() ? "Not in your dictionary or the general one." : addError;
            verdictOk = addError.empty();
        }

        size_t total = 0;
        const bool searching = !imeSearch_.text.empty();
        const auto results = searching ? ime_.search(imeSearch_.text, kMaxResults, total) : std::vector<std::string>{};
        const float listH = searching ? (results.empty() ? 28.f : 40.f * float(results.size())) + (total > results.size() ? 28.f : 0.f)
                                      : 28.f;
        const bool hasTransferNote = !ime_.transferNote().empty();
        const float transferH = 12.f + 36.f + (hasTransferNote ? 22.f : 0.f);
        const float introH = 16.f * float(intro.size());
        const float h = pad + introH + 12 + 38 + 24 + 38 + 8 + listH + transferH + pad;
        card({x, y, w, h});
        float yy = y + pad;
        lines(ui_, intro, x + pad, yy + 12, 16, type::bodySmall, P.colorOnSurfaceVariant);
        yy += introH + 12;

        // Add
        const PillSpec addBtn{.text = i18n::tr("common.add", "Add"), .icon = "add", .variant = PillVariant::Filled, .zoomHover = true,
                              .enabled = typed && addError.empty()};
        const float aw = pillWidth(ui_, addBtn);
        imeAddBox_ = {x + pad, yy, inner - aw - 8, 38};
        searchField(ui_, "ime/add", imeAddBox_, imeAdd_, {.placeholder = i18n::tr("settings.ime.addWord", "Add a word"), .focused = focus_ == 5});
        if (focus_ == 5) preedit(imeAddBox_, imeAdd_, false);
        pillButton(ui_, "ime/addWord", x + w - pad - aw, yy + 3, addBtn);
        yy += 38;
        if (!verdict.empty()) {
            glyph(ui_, verdictOk ? "check_circle" : "info", x + pad + 10, yy + 12, 14, verdictOk ? P.primary : P.errorColor);
            label(ui_, verdict, {x + pad + 22, yy + 2, inner - 22, 20}, type::bodySmall, verdictOk ? P.primary : P.errorColor);
        }
        yy += 24;

        // Search
        const size_t count = ime_.personal().size();
        imeSearchBox_ = {x + pad, yy, inner, 38};
        searchField(ui_, "ime/search", imeSearchBox_, imeSearch_,
                    {.placeholder = i18n::trn("settings.ime.searchWords", "Search {n} word", "Search {n} words", int64_t(count)), .focused = focus_ == 4});
        if (focus_ == 4) preedit(imeSearchBox_, imeSearch_, false);
        yy += 38 + 8;
        if (!searching) {
            label(ui_, count ? "Type to find a word; remove it from its row." : "No words yet.", {x + pad + 4, yy, inner, 28},
                  type::bodySmall, P.colorOnSurfaceVariant);
        } else if (results.empty()) {
            label(ui_, "No match.", {x + pad + 4, yy, inner, 28}, type::bodySmall, P.colorOnSurfaceVariant);
        } else {
            for (const auto &word : results) {
                listRow(ui_, "ime/wordRow/" + word, {x + 4, yy, w - 8, 40},
                        {.icon = "dictionary", .text = word, .trailingWidth = 48.f, .flags = kNoHover});
                iconButton(ui_, "ime/del/" + word, x + w - 48, yy + 2, {.icon = "delete", .size = 36, .zoomHover = true, .tip = "Remove"});
                yy += 40;
            }
            if (total > results.size()) {
                label(ui_, std::to_string(total - results.size()) + " more match — keep typing", {x + pad + 4, yy, inner, 28},
                      type::bodySmall, P.colorOnSurfaceVariant);
                yy += 28;
            }
        }
        if (!searching || results.empty()) yy += 28;

        // Import / Export (host-side file chooser; import handles added words only, compatible with Chrome Custom Dictionary.txt)
        yy += 12;
        const bool busy = ime_.transferBusy();
        const PillSpec importBtn{.text = i18n::tr("settings.ime.importWords", "Import…"), .icon = "upload",
                                 .variant = PillVariant::Tonal, .compact = true, .zoomHover = true, .enabled = !busy && !readOnly_};
        const PillSpec exportBtn{.text = i18n::tr("settings.ime.exportWords", "Export words…"), .icon = "download",
                                 .variant = PillVariant::Tonal, .compact = true, .zoomHover = true, .enabled = !busy};
        const PillSpec exportRemBtn{.text = i18n::tr("settings.ime.exportRemoved", "Export removed…"), .icon = "delete_sweep",
                                    .variant = PillVariant::Text, .compact = true, .zoomHover = true,
                                    .enabled = !busy && !ime_.removed().empty()};
        float bx = x + pad;
        pillButton(ui_, "ime/importWords", bx, yy, importBtn);
        bx += pillWidth(ui_, importBtn) + 8;
        pillButton(ui_, "ime/exportWords", bx, yy, exportBtn);
        bx += pillWidth(ui_, exportBtn) + 8;
        pillButton(ui_, "ime/exportRemoved", bx, yy, exportRemBtn);
        yy += 36;
        if (hasTransferNote) {
            glyph(ui_, ime_.transferOk() ? "check_circle" : "info", x + pad + 10, yy + 10, 14,
                  ime_.transferOk() ? P.primary : P.errorColor);
            label(ui_, ime_.transferNote(), {x + pad + 22, yy, inner - 22, 20}, type::bodySmall,
                  ime_.transferOk() ? P.primary : P.errorColor);
        }
        y += h + 16;
    }
    imeSharing(x, y, w);

    // ── Google Chrome sync ──
    {
        ime_.refreshChromeDicts();
        const auto &chromes = ime_.chromeDicts();
        if (imeChromeIdx_ >= chromes.size()) imeChromeIdx_ = 0;
        const float pad = 16, inner = w - 2 * pad;
        if (chromes.empty()) {
            card({x, y, w, 72});
            listRow(ui_, "ime/chrome/none", {x + 4, y + 4, w - 8, 64},
                    {.icon = "sync", .text = i18n::tr("settings.ime.chromeSync", "Google Chrome dictionary sync"),
                     .supportingText = i18n::tr("settings.ime.chromeSync.none", "No Google Chrome profile found in ~/.config/google-chrome"),
                     .flags = kNoHover});
            y += 88;
        } else {
            const auto &ch = chromes[imeChromeIdx_];
            const std::string sub = ch.running
                ? ch.label + " · Close Chrome before pushing so it doesn't overwrite the file"
                : ch.exists
                      ? ch.label + " · Syncs added words directly (removed words stay local)"
                      : ch.label + " · No custom dictionary yet — push creates one";
            const bool hasNote = !imeChromeNote_.empty();
            const float profH = chromes.size() > 1 ? 40.f : 0.f;
            const float noteH = hasNote ? 24.f : 0.f;
            const float chH = pad + 56.f + profH + 40.f + noteH + pad;
            card({x, y, w, chH});
            float yy = y + 4;
            listRow(ui_, "ime/chrome/row", {x + 4, yy, w - 8, 56},
                    {.icon = "sync", .text = i18n::tr("settings.ime.chromeSync", "Google Chrome dictionary sync"),
                     .supportingText = sub, .flags = kNoHover});
            yy += 60;
            if (chromes.size() > 1) {
                std::vector<Segment> segs;
                for (size_t i = 0; i < chromes.size(); ++i) segs.push_back({.value = std::to_string(i), .label = chromes[i].label});
                segmented(ui_, "ime/chromeProf", x + pad, yy, segs, std::to_string(imeChromeIdx_), true);
                yy += 40;
            }
            const PillSpec pullBtn{.text = i18n::tr("settings.ime.chromePull", "Pull from Chrome"), .icon = "download",
                                   .variant = PillVariant::Tonal, .compact = true, .zoomHover = true,
                                   .enabled = ch.exists && !readOnly_};
            const PillSpec pushBtn{.text = i18n::tr("settings.ime.chromePush", "Push to Chrome"), .icon = "upload",
                                   .variant = PillVariant::Filled, .compact = true, .zoomHover = true,
                                   .enabled = !ch.running};
            float bx = x + pad;
            pillButton(ui_, "ime/chromePull", bx, yy, pullBtn);
            bx += pillWidth(ui_, pullBtn) + 8;
            pillButton(ui_, "ime/chromePush", bx, yy, pushBtn);
            yy += 40;
            if (hasNote) {
                glyph(ui_, imeChromeOk_ ? "check_circle" : "info", x + pad + 10, yy + 10, 14,
                      imeChromeOk_ ? P.primary : P.errorColor);
                label(ui_, imeChromeNote_, {x + pad + 22, yy, inner - 22, 20}, type::bodySmall,
                      imeChromeOk_ ? P.primary : P.errorColor);
            }
            y += chH + 16;
        }
    }

    // ── Vocabulary ──
    section("vocabulary", i18n::tr("settings.ime.vocabulary", "Vocabulary"), x, y, w);
    {
        const std::string note = ime_.medicalBusy() ? (ime_.medical() ? "Removing…" : "Downloading and installing…")
                                 : !ime_.medicalError().empty()
                                     ? ime_.medicalError()
                                     : "About 90,000 clinical terms for autocorrect and spell check (a 1 MB download)";
        card({x, y, w, 72});
        listRow(ui_, "ime/medical", {x + 4, y + 4, w - 8, 64},
                {.icon = "medical_services", .text = i18n::tr("settings.ime.medicalTerms", "Medical terms"), .supportingText = note, .zoomHover = true,
                 .enabled = !ime_.medicalBusy(), .trailingWidth = 72.f, .flags = kClick});
        toggleSwitch(ui_, "ime/medical/sw", x + w - 64, y + 22, ime_.medical(), !ime_.medicalBusy(), false);
        y += 88;
    }
}

// Whether GTK apps' spell check has these words; and those it has from before they were private.
void App::imeSharing(float x, float &y, float w) {
    const size_t left = ime_.alsoInApps();
    const bool can = !readOnly_ && !ime_.language().empty();
    card({x, y, w, left ? 136.f : 72.f});
    listRow(ui_, "ime/share", {x + 4, y + 4, w - 8, 64},
            {.icon = ime_.shared() ? "share" : "lock", .text = i18n::tr("settings.ime.share", "Share with GTK apps"),
             .supportingText = ime_.shared()
                                   ? i18n::tr("settings.ime.share.on", "They are on those apps' spelling lists too. Turning this off takes them out again")
                                   : i18n::tr("settings.ime.share.off", "Text editors and others stop underlining them. Off, the words are for autocorrect only"),
             .zoomHover = true, .enabled = can, .trailingWidth = 72.f, .flags = kClick});
    toggleSwitch(ui_, "ime/share/sw", x + w - 64, y + 22, ime_.shared(), can, false);
    if (left) {
        const PillSpec out{.text = i18n::tr("settings.ime.takeOut", "Take out"), .variant = PillVariant::Tonal, .compact = true, .zoomHover = true,
                           .enabled = can};
        const float pw = pillWidth(ui_, out);
        listRow(ui_, "ime/leftRow", {x + 4, y + 68, w - 8, 64},
                {.icon = "history", .text = i18n::trn("settings.ime.leftInApps", "{n} of these words is on GTK apps' list", "{n} of these words are on GTK apps' list", int64_t(left)),
                 .supportingText = i18n::tr("settings.ime.leftInApps.desc", "Shared before, or added there. Taken out, they stay in your dictionary here"),
                 .trailingWidth = pw + 12.f, .flags = kNoHover});
        pillButton(ui_, "ime/takeOut", x + w - 16 - pw, y + 84, out);
    }
    y += left ? 152.f : 88.f;
}

bool App::imeEvent(const Event &e) {
    if (cliAgentEvent(e)) return true;
    std::string tail;
    if (e.is("ime/sentenceGestures") || e.is("ime/sentenceGestures/sw")) ime_.setSentenceGestures(!ime_.sentenceGestures());
    else if (e.is("ime/autocorrect") || e.is("ime/autocorrect/sw")) ime_.setAutocorrect(!ime_.autocorrect());
    else if (e.is("ime/autoclose") || e.is("ime/autoclose/sw")) ime_.setAutoclose(!ime_.autoclose());
    else if (e.is("ime/review")) ime_.review();
    else if (e.under("ime/sug/add/", &tail)) ime_.accept(tail);
    else if (e.under("ime/sug/later/", &tail)) ime_.dismiss(tail);
    else if (e.under("ime/sug/never/", &tail)) ime_.reject(tail);
    else if (e.is("ime/addWord")) {
        std::string word = imeAdd_.text;
        word.erase(0, word.find_first_not_of(' '));
        word.erase(word.find_last_not_of(' ') + 1);
        const std::string err = ime_.add(word);
        imeNoteOk_ = err.empty();
        imeNote_ = err.empty() ? "Added “" + word + "”." : err;
        if (err.empty()) imeAdd_.clear(monoMs());
        focus(5);
    } else if (e.is("ime/add/clear")) { imeAdd_.clear(monoMs()); imeNote_.clear(); focus(5); }
    else if (e.is("ime/search/clear")) { imeSearch_.clear(monoMs()); focus(4); }
    else if (e.is("ime/importWords")) ime_.startTransfer(ImeStore::TransferKind::ImportWords);
    else if (e.is("ime/exportWords")) ime_.startTransfer(ImeStore::TransferKind::ExportWords);
    else if (e.is("ime/exportRemoved")) ime_.startTransfer(ImeStore::TransferKind::ExportRemoved);
    else if (e.under("ime/chromeProf/", &tail)) {
        const size_t idx = size_t(std::strtoul(tail.c_str(), nullptr, 10));
        if (idx < ime_.chromeDicts().size()) imeChromeIdx_ = idx;
    } else if (e.is("ime/chromePull")) {
        const auto rep = ime_.pullFromChrome(imeChromeIdx_);
        imeChromeOk_ = rep.ok;
        if (!rep.ok) {
            imeChromeNote_ = "Pull failed: " + rep.error;
        } else {
            imeChromeNote_ = "Pulled " + std::to_string(rep.added) + (rep.added == 1 ? " word" : " words") + " from Chrome";
            std::vector<std::string> skipped;
            if (rep.duplicates) skipped.push_back(std::to_string(rep.duplicates) + " already known");
            if (rep.skippedRemoved) skipped.push_back(std::to_string(rep.skippedRemoved) + " previously removed");
            if (rep.invalid) skipped.push_back(std::to_string(rep.invalid) + " invalid");
            if (!skipped.empty()) {
                imeChromeNote_ += " (skipped ";
                for (size_t i = 0; i < skipped.size(); ++i) imeChromeNote_ += (i ? ", " : "") + skipped[i];
                imeChromeNote_ += ")";
            }
            imeChromeNote_ += ".";
        }
    } else if (e.is("ime/chromePush")) {
        const auto rep = ime_.pushToChrome(imeChromeIdx_);
        imeChromeOk_ = rep.ok;
        imeChromeNote_ = !rep.ok ? "Push failed: " + rep.error
                       : rep.added == 0 ? "Chrome is already up to date (" + std::to_string(rep.total) + " words)."
                                        : "Pushed " + std::to_string(rep.added) + (rep.added == 1 ? " word" : " words") +
                                              " to Chrome (" + std::to_string(rep.total) + " total).";
    }
    else if (e.under("ime/del/", &tail)) {
        if (const std::string err = ime_.remove(tail); !err.empty()) notify({Notice::Error, err});
    } else if (e.under("ime/lang/", &tail)) {
        if (!ime_.languageBusy()) imeLang_ = tail;
    } else if (e.is("ime/share") || e.is("ime/share/sw")) {
        if (const std::string err = readOnly_ ? std::string() : ime_.setShared(!ime_.shared()); !err.empty()) notify({Notice::Error, err});
    } else if (e.is("ime/takeOut")) {
        if (const std::string err = readOnly_ ? std::string() : ime_.takeOutOfApps(); !err.empty()) notify({Notice::Error, err});
    }
    else if (e.is("ime/medical") || e.is("ime/medical/sw")) { if (!ime_.medicalBusy()) ime_.setMedical(!ime_.medical()); }
    else if (e.under("ime/mode/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: language config not changed."});
        } else if (tail == "stillwater" || tail == "external") {
            langCfg_.imeMode = tail;
            langCfg_.save();
            wmSendLine("SET_IME_MODE " + tail);
        }
    } else if (e.under("ime/useSrc/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: input source not changed."});
        } else {
            langCfg_.activeInput = tail;
            if (std::find(langCfg_.inputSources.begin(), langCfg_.inputSources.end(), tail) == langCfg_.inputSources.end()) {
                if (langCfg_.inputSources.empty()) langCfg_.inputSources.push_back("default");
                if (tail != "default") langCfg_.inputSources.push_back(tail);
            }
            langCfg_.save();
            wmSendLine("SET_INPUT_SOURCE " + tail);
        }
    } else if (e.is("ime/managePacks")) {
        navigate("plugins");
    }
    else return false;
    dirty_ = true;
    return true;
}

}  // namespace settings
