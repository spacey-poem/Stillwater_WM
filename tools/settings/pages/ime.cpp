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

void App::ime(float x, float &y, float w) {
    ime_.refresh();
    pkgRefresh(false);
    langRefresh();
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
                 .supportingText = i18n::tr("settings.ime.autoclose.desc", "Automatically inserts closing ), ], }, ', and \" as you type"),
                 .zoomHover = true, .trailingWidth = 72.f, .flags = kClick});
        toggleSwitch(ui_, "ime/autoclose/sw", x + w - 64, yy + 18, ime_.autoclose(), true, false);
        y += 216;
    }

    // ── Suggested words ──
    section("suggestions", i18n::tr("settings.ime.suggestions", "Suggested words"), x, y, w);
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
                                "Words here are never autocorrected or underlined: in the shell, GTK apps, Chrome and Firefox. "
                                "Words added with “Add to Dictionary” in any of them show up here too. "
                                "Chrome and Firefox see changes after a restart.",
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
        const float introH = 16.f * float(intro.size());
        const float h = pad + introH + 12 + 38 + 24 + 38 + 8 + listH + pad;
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
            if (total > results.size())
                label(ui_, std::to_string(total - results.size()) + " more match — keep typing", {x + pad + 4, yy, inner, 28},
                      type::bodySmall, P.colorOnSurfaceVariant);
        }
        y += h + 16;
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
    else if (e.under("ime/del/", &tail)) ime_.remove(tail);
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
