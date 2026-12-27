#pragma once
// What PaletteBody.qml held, without drawing: the text per committed level,
// the space rules (lock / descend / swallow / type), the selection (kept by
// item across pushes), the item context menu, the filter chips, the
// calculator row and the activation dispatch (opensettings:, confirm:,
// category_fill:, settimer:, ...). shell_ui/launcher/command_palette.cpp draws it and feeds
// it keys; `msg plugin palette` drives it headless. What it decides comes
// out as actions for the interface to send (EVENT:SHELL_OPEN palette ...).

#include "services/calculator.hpp"
#include "services/palette_model.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace stillwater::svc {

struct PaletteAction {
    enum Kind {
        Opened,    // the palette opened: providers that fill in on demand (the focused app's menus)
        Activate,  // a = provider id, b = item id, c = action data, d = what Recent records ("" = nothing)
        Copy,      // a = text, for the clipboard (and its history)
        Settings,  // a = the Settings page to open
        Timer,     // a = "set" | "repeat" | "schedule", b = the setting key or schedule id
        Entered,   // a = provider id, b = item id, c = its action, "fill:...": went into a level that is filled in on demand
        Close,
    } kind;
    std::string a, b, c, d;
};

class PaletteController {
public:
    explicit PaletteController(PaletteModel &model) : model_(model) {}

    // ---- the host's calls ----
    void opened();   // before showing it (reset)
    void closed();   // once it is gone (cleanup)
    // The model took a push: keeps the selection on the same item, closes
    // the context menu only if the rows changed.
    void modelChanged();

    // ---- the search box ----
    const std::string &text() const { return text_; }
    // Bumped when the controller changed the text itself (a lock, a level
    // backed out of): the field takes text() with the caret at the end.
    uint64_t textRevision() const { return textRev_; }
    // The field's text after the user edited it.
    void edited(const std::string &text);
    std::string placeholder() const;

    // ---- keys (each returns whether it was used) ----
    void enter();
    void up();
    void down();
    void tab();
    void backtab();
    void escape();
    bool backspaceOnEmpty();
    bool copy();  // Ctrl+C: the calculator's highlighted form

    // ---- the pointer ----
    void hoverRow(int row);
    void clickRow(int row);
    void rightClickRow(int row);
    void hoverContext(int i);
    void clickContext(int i);
    void clickChip(const std::string &title);
    void hoverForm(int i);
    void clickForm(int i);

    // ---- what to draw ----
    int current() const { return current_; }
    int levelDepth() const { return model_.treeDepth() + (model_.scope().empty() ? 0 : 1); }
    const std::vector<PaletteChip> &chips() const { return chips_; }
    const std::string &activeChip() const { return activeChip_; }
    int contextRow() const { return ctxRow_; }
    const std::vector<PaletteEntry> &contextItems() const { return ctxItems_; }
    int contextIndex() const { return ctxIndex_; }
    static bool actionable(const PaletteEntry &e) { return !e.action.empty(); }
    // The Tab keycap shows on rows with a menu once something is typed.
    bool showsTabHint() const { return !text_.empty() || levelDepth() > 0; }

    bool calcMode() const;
    std::string calcExpression() const;
    const CalcResult &calcResult() const { return calc_; }
    // The answer shown: the current one, or the last while the expression
    // is unfinished (stale), so the row doesn't fold per key.
    const CalcResult *calcShown() const { return calcShown_ ? &*calcShown_ : nullptr; }
    bool calcStale() const { return !calc_.ok; }
    int formIndex() const { return formIndex_; }
    void setCopiedUntil(int64_t ms) { copiedUntil_ = ms; }
    int64_t copiedUntil() const { return copiedUntil_; }
    Calculator &calculator() { return calculator_; }

    // Bumped on every change worth a repaint.
    uint64_t revision() const { return revision_ + model_.revision(); }
    std::vector<PaletteAction> takeActions() { return std::exchange(actions_, {}); }

    // The clock for the "Copied" keycap (ms; the host's).
    int64_t nowMs = 0;

private:
    void runSearch();
    void setQuery(const std::string &text, bool search);
    std::string spaceVerdict(const std::string &prev) const;
    bool descendRow(int row, const std::string &restoreText);
    bool lockScope(const std::string &word);
    void ascendLevel();
    void refreshChips();
    void openContext(int row);
    void closeContext() { ctxRow_ = -1; }
    void stepContext(int step);
    void activateContextItem(int i);
    void activate(const std::string &providerId, const std::string &itemId, const std::string &action, int row);
    void activateSelected();
    void copyCalc(bool closeAfter);
    void updateCalc();
    void select(int row);
    void emit(PaletteAction a) { actions_.push_back(std::move(a)); ++revision_; }
    std::string keyOf(int row) const;

    PaletteModel &model_;
    Calculator calculator_;
    std::string text_, lastText_;
    uint64_t textRev_ = 0, revision_ = 0, identity_ = 0;
    std::vector<std::string> levelTexts_;
    int current_ = -1;
    std::string currentKey_;
    std::vector<PaletteChip> chips_;
    std::string activeChip_;
    int ctxRow_ = -1, ctxIndex_ = -1;
    std::vector<PaletteEntry> ctxItems_;
    CalcResult calc_;
    std::optional<CalcResult> calcShown_;
    std::string calcExpr_;
    int formIndex_ = 0;
    int64_t copiedUntil_ = 0;
    std::vector<PaletteAction> actions_;
};

}  // namespace stillwater::svc
