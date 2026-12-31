// PaletteBody.qml's logic (preview-rs shell/UI/PaletteBody.qml), function
// for function; the comments there apply here.

#include "services/palette_controller.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace stillwater::svc {
namespace {

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool startsWith(const std::string &s, std::string_view p) { return std::string_view(s).substr(0, p.size()) == p; }

// /^calc(\s|$)/i
bool calcPrefix(const std::string &s) {
    if (s.size() < 4) return false;
    for (size_t i = 0; i < 4; ++i)
        if (std::tolower(static_cast<unsigned char>(s[i])) != "calc"[i]) return false;
    return s.size() == 4 || std::isspace(static_cast<unsigned char>(s[4]));
}

}  // namespace

std::string PaletteController::keyOf(int row) const {
    const PaletteRow *r = model_.row(row);
    return r ? r->providerId() + '\n' + r->e->id + '\n' + r->e->action : std::string();
}

void PaletteController::select(int row) {
    current_ = row;
    currentKey_ = keyOf(row);
    ++revision_;
}

// ---- open, close, pushes ---------------------------------------------------

void PaletteController::opened() {
    emit({PaletteAction::Opened, {}, {}, {}, {}});
    model_.resetTree();
    levelTexts_.clear();
    closeContext();
    setQuery("", true);
}

void PaletteController::closed() {
    model_.resetTree();
    levelTexts_.clear();
    closeContext();
    setQuery("", true);
    copiedUntil_ = 0;
}

void PaletteController::modelChanged() {
    // Levels the model dropped (the item went away) lose their text too.
    if (int(levelTexts_.size()) > levelDepth()) levelTexts_.resize(size_t(levelDepth()));
    const std::vector<PaletteChip> before = chips_;
    const std::string chip = activeChip_;
    chips_ = model_.availableGroups();
    // A push re-ran the search, which drops a chip's filter: put it back
    // while that module still has rows.
    activeChip_.clear();
    if (!chip.empty() && std::any_of(chips_.begin(), chips_.end(), [&](const PaletteChip &c) { return c.title == chip; })) {
        activeChip_ = chip;
        model_.setGroupFilter(chip);
    }
    if (model_.identity() != identity_) {
        identity_ = model_.identity();
        // Different rows: the menu goes (onModelReset), the selection stays
        // on its item if that is still listed.
        closeContext();
        int found = -1;
        for (int i = 0; i < int(model_.rows().size()) && found < 0; ++i)
            if (keyOf(i) == currentKey_) found = i;
        select(found >= 0 ? found : model_.rows().empty() ? -1 : 0);
    } else if (ctxRow_ >= 0) {
        // Same rows: a menu re-pushed (a detail became known) updates in place.
        const PaletteRow *r = model_.row(ctxRow_);
        const auto *entries = r && r->p ? r->p->contextOf(r->e->id) : nullptr;
        if (!entries) {
            closeContext();
        } else {
            ctxItems_ = *entries;
            if (ctxIndex_ >= int(ctxItems_.size()) || (ctxIndex_ >= 0 && !actionable(ctxItems_[size_t(ctxIndex_)]))) {
                ctxIndex_ = -1;
                stepContext(1);
            }
        }
    }
    if (calcMode()) updateCalc();
    ++revision_;
}

// ---- the text --------------------------------------------------------------

void PaletteController::runSearch() {
    model_.search(trim(text_));
    identity_ = model_.identity();
    closeContext();
    refreshChips();
    select(model_.rows().empty() ? -1 : 0);
    updateCalc();
}

void PaletteController::setQuery(const std::string &text, bool search) {
    text_ = text;
    lastText_ = text;
    ++textRev_;
    ++revision_;
    if (search) runSearch();
    else updateCalc();
}

void PaletteController::edited(const std::string &text) {
    if (text == text_) return;
    const std::string prev = lastText_;
    text_ = lastText_ = text;
    ++revision_;
    // A space typed at the end: a lock, a descent, swallowed, or typed.
    if (text == prev + " ") {
        const std::string verdict = spaceVerdict(prev);
        if (verdict == "lock" && lockScope(prev)) return;
        if (verdict == "descend") {
            descendRow(current_, prev);
            return;
        }
        if (verdict == "swallow") {
            setQuery(prev, false);
            return;
        }
    }
    runSearch();
}

std::string PaletteController::placeholder() const {
    if (model_.scope() == "Calculator") return "Type an expression...";
    if (model_.levelAsks()) return "Say what it should do, then Enter";
    if (model_.treeDepth() > 0) return "Type to filter, Enter to apply";
    if (!model_.scope().empty()) return "Search " + model_.scope() + "...";
    return "Search apps, open windows, and more...";
}

std::string PaletteController::spaceVerdict(const std::string &prev) const {
    if (ctxRow_ >= 0) return "swallow";
    if (levelDepth() == 0 && prev.find(' ') == std::string::npos && !model_.scopeFor(prev).empty()) return "lock";
    if (model_.levelAsks()) return "type";
    const bool inTree = model_.treeDepth() > 0;
    const bool locked = levelDepth() > 0;
    if (!locked && !model_.prefixScoped()) return "type";
    const size_t sp = prev.find(' ');
    const std::string levelText = locked ? trim(prev) : trim(sp == std::string::npos ? std::string() : prev.substr(sp + 1));
    const PaletteRow *r = model_.row(current_);
    if (!levelText.empty() && r && r->hasChildren()) return "descend";
    return inTree ? "swallow" : "type";
}

bool PaletteController::descendRow(int row, const std::string &restoreText) {
    const PaletteRow *r = model_.row(row);
    if (!r) return false;
    const PaletteAction into{PaletteAction::Entered, r->providerId(), r->e->id, r->e->action, {}};
    if (!model_.descend(row)) return false;
    if (startsWith(into.c, "fill:")) emit(into);
    closeContext();
    levelTexts_.push_back(restoreText);
    setQuery("", true);
    return true;
}

bool PaletteController::lockScope(const std::string &word) {
    const std::string group = model_.scopeFor(word);
    if (group.empty()) return false;
    closeContext();
    model_.setScope(group);
    levelTexts_ = {word};
    setQuery("", true);
    return true;
}

void PaletteController::ascendLevel() {
    std::string text;
    if (!levelTexts_.empty()) {
        text = levelTexts_.back();
        levelTexts_.pop_back();
    }
    closeContext();
    if (model_.treeDepth() > 0) model_.ascend();
    else model_.setScope("");
    setQuery(text, true);
}

void PaletteController::refreshChips() {
    chips_ = model_.availableGroups();
    activeChip_.clear();
}

void PaletteController::clickChip(const std::string &title) {
    if (activeChip_ == title) {
        activeChip_.clear();
        model_.setGroupFilter("");
    } else {
        activeChip_ = title;
        model_.setGroupFilter(title);
    }
    identity_ = model_.identity();
    closeContext();
    select(model_.rows().empty() ? -1 : 0);
}

// ---- the calculator --------------------------------------------------------

bool PaletteController::calcMode() const {
    return model_.scope() == "Calculator" || (levelDepth() == 0 && calcPrefix(text_));
}

std::string PaletteController::calcExpression() const {
    if (model_.scope() == "Calculator") return text_;
    // text.replace(/^calc\s*/i, "")
    if (text_.size() < 4 || !calcPrefix(text_.substr(0, 4))) return text_;
    size_t i = 4;
    while (i < text_.size() && std::isspace(static_cast<unsigned char>(text_[i]))) ++i;
    return text_.substr(i);
}

void PaletteController::updateCalc() {
    if (!calcMode()) {
        calcShown_.reset();
        calcExpr_.clear();
        calc_ = {};
        return;
    }
    const std::string expr = calcExpression();
    if (expr == calcExpr_ && (calc_.ok || calc_.incomplete || !calc_.error.empty())) return;
    if (expr != calcExpr_) copiedUntil_ = 0;
    calcExpr_ = expr;
    calc_ = calculator_.evaluate(expr);
    if (calc_.ok) calcShown_ = calc_;
    else if (trim(expr).empty()) calcShown_.reset();
    const size_t forms = calcShown_ ? calcShown_->forms.size() : 0;
    if (size_t(formIndex_) >= forms) formIndex_ = 0;
    ++revision_;
}

void PaletteController::copyCalc(bool closeAfter) {
    if (!calc_.ok || size_t(formIndex_) >= calc_.forms.size()) return;
    emit({PaletteAction::Copy, calc_.forms[size_t(formIndex_)].copy, {}, {}, {}});
    calculator_.remember(calc_.value);
    copiedUntil_ = nowMs + 1400;
    if (closeAfter) emit({PaletteAction::Close, {}, {}, {}, {}});
}

bool PaletteController::copy() {
    if (!calcMode()) return false;
    copyCalc(false);
    return true;
}

void PaletteController::hoverForm(int i) {
    if (calcStale() || !calcShown_ || i < 0 || size_t(i) >= calcShown_->forms.size() || formIndex_ == i) return;
    formIndex_ = i;
    ++revision_;
}

void PaletteController::clickForm(int i) {
    if (calcStale() || !calcShown_ || i < 0 || size_t(i) >= calcShown_->forms.size()) return;
    formIndex_ = i;
    copyCalc(false);
}

// ---- the context menu ------------------------------------------------------

void PaletteController::stepContext(int step) {
    const int n = int(ctxItems_.size());
    for (int k = 1; k <= n; ++k) {
        const int i = ((ctxIndex_ + step * k) % n + n) % n;
        if (actionable(ctxItems_[size_t(i)])) {
            ctxIndex_ = i;
            ++revision_;
            return;
        }
    }
}

void PaletteController::openContext(int row) {
    const PaletteRow *r = model_.row(row);
    const auto *entries = r && r->p ? r->p->contextOf(r->e->id) : nullptr;
    if (!entries || entries->empty()) return;
    ctxItems_ = *entries;
    ctxIndex_ = -1;
    for (int i = 0; i < int(ctxItems_.size()) && ctxIndex_ < 0; ++i)
        if (actionable(ctxItems_[size_t(i)])) ctxIndex_ = i;
    ctxRow_ = row;
    select(row);
}

void PaletteController::activateContextItem(int i) {
    if (i < 0 || size_t(i) >= ctxItems_.size() || !actionable(ctxItems_[size_t(i)])) return;
    // "dismiss" closes the menu and does nothing else.
    if (ctxItems_[size_t(i)].action == "dismiss") {
        closeContext();
        ++revision_;
        return;
    }
    const PaletteRow *r = model_.row(ctxRow_);
    if (!r) return;
    activate(r->providerId(), r->e->id, ctxItems_[size_t(i)].action, -1);
}

void PaletteController::hoverContext(int i) {
    if (i >= 0 && size_t(i) < ctxItems_.size() && actionable(ctxItems_[size_t(i)]) && ctxIndex_ != i) {
        ctxIndex_ = i;
        ++revision_;
    }
}

void PaletteController::clickContext(int i) { activateContextItem(i); }

// ---- activation ------------------------------------------------------------

void PaletteController::activateSelected() {
    const PaletteRow *r = model_.row(current_);
    if (r) activate(r->providerId(), r->e->id, r->e->action, current_);
}

// `row` is the result row, or -1 for a context menu entry.
void PaletteController::activate(const std::string &providerId, const std::string &itemId, const std::string &action, int row) {
    if (row >= 0 && model_.levelAsks() && trim(text_).empty()) return;  // nothing said yet
    const PaletteRow *r = model_.row(row);
    const auto report = [&] {
        const std::string recent = model_.keepsRecents(providerId) ? model_.recentIdFor(providerId, itemId) : std::string();
        emit({PaletteAction::Activate, providerId, itemId, action, recent});
    };
    if (r && r->hasChildren()) {
        // A branch: Enter descends, like Space.
        descendRow(row, text_);
    } else if (startsWith(action, "confirm:")) {
        // Needs a choice first: the item's context menu holds the options.
        if (row >= 0) openContext(row);
    } else if (startsWith(action, "opensettings:")) {
        report();
        emit({PaletteAction::Settings, action.substr(13), {}, {}, {}});
        emit({PaletteAction::Close, {}, {}, {}, {}});
    } else if (action == "more:") {
        // The rest too, and on the first of it.
        model_.setWide(true);
        identity_ = model_.identity();
        refreshChips();
        int first = 0;
        for (int i = int(model_.rows().size()) - 1; i >= 0; --i)
            if (!model_.isEveryday(i)) first = i;
        select(model_.rows().empty() ? -1 : first);
    } else if (startsWith(action, "category_fill:")) {
        const size_t colon = action.find(':');
        const size_t end = action.find(':', colon + 1);
        lockScope(action.substr(colon + 1, end == std::string::npos ? std::string::npos : end - colon - 1));
    } else if (startsWith(action, "setrepeat:")) {
        closeContext();
        emit({PaletteAction::Timer, "repeat", action.substr(10), {}, {}});
    } else if (startsWith(action, "schedule:")) {
        closeContext();
        emit({PaletteAction::Timer, "schedule", action.substr(9), {}, {}});
    } else if (startsWith(action, "settimer:")) {
        // Still reported, so the setting lands in Recent; the provider
        // ignores it and the editor does the rest.
        report();
        closeContext();
        emit({PaletteAction::Timer, "set", action.substr(9), {}, {}});
    } else {
        report();
        emit({PaletteAction::Close, {}, {}, {}, {}});
    }
}

// ---- keys ------------------------------------------------------------------

void PaletteController::enter() {
    if (calcMode()) copyCalc(true);
    else if (ctxRow_ >= 0) activateContextItem(ctxIndex_);
    else activateSelected();
}

void PaletteController::down() {
    if (calcMode()) {
        if (calcShown_ && !calcShown_->forms.empty()) formIndex_ = (formIndex_ + 1) % int(calcShown_->forms.size()), ++revision_;
    } else if (ctxRow_ >= 0) {
        stepContext(1);
    } else if (current_ + 1 < int(model_.rows().size())) {
        select(current_ + 1);
    }
}

void PaletteController::up() {
    if (calcMode()) {
        if (calcShown_ && !calcShown_->forms.empty()) {
            const int n = int(calcShown_->forms.size());
            formIndex_ = (formIndex_ - 1 + n) % n;
            ++revision_;
        }
    } else if (ctxRow_ >= 0) {
        stepContext(-1);
    } else if (current_ > 0) {
        select(current_ - 1);
    }
}

// Empty box: Tab always opens the category list, even when the Recent
// list's top item has a context menu. Otherwise it singles out the
// selected item (or falls back to categories when nothing matched).
void PaletteController::tab() {
    if (ctxRow_ >= 0) {
        closeContext();
        ++revision_;
    } else if (levelDepth() > 0) {
        if (current_ >= 0) openContext(current_);
    } else if (text_.empty() || model_.rows().empty()) {
        ++textRev_;
        edited("> ");
    } else if (current_ >= 0) {
        openContext(current_);
    }
}

void PaletteController::backtab() {
    closeContext();
    ++revision_;
}

// Escape, peeling the layers off one at a time.
void PaletteController::escape() {
    if (ctxRow_ >= 0) {
        closeContext();
        ++revision_;
    } else if (levelDepth() > 0) {
        ascendLevel();
    } else if (!text_.empty()) {
        setQuery("", true);
    } else {
        emit({PaletteAction::Close, {}, {}, {}, {}});
    }
}

bool PaletteController::backspaceOnEmpty() {
    if (!text_.empty() || levelDepth() == 0) return false;
    ascendLevel();
    return true;
}

// ---- the pointer -----------------------------------------------------------

void PaletteController::hoverRow(int row) {
    if (ctxRow_ < 0 && row != current_ && model_.row(row)) select(row);
}

void PaletteController::clickRow(int row) {
    const PaletteRow *r = model_.row(row);
    if (!r) return;
    select(row);
    activate(r->providerId(), r->e->id, r->e->action, row);
}

void PaletteController::rightClickRow(int row) {
    const PaletteRow *r = model_.row(row);
    if (!r || !r->hasContext()) return;
    if (ctxRow_ == row) {
        closeContext();
        ++revision_;
    } else {
        openContext(row);
    }
}

}  // namespace stillwater::svc
