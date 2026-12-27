// ── TextArea ── (QtQuick.Controls' TextArea, wrapMode Wrap, selectByMouse)
// A multi-line text the kit edits: word-wrapped to its box, a caret that
// blinks from the last edit (the owner repaints on a timer while focused), a selection (shift with the moves, a drag, a
// double click selects a word, a triple click the line), its own undo, and a
// vertical scroll that keeps the caret in view. The owner keeps it between
// frames, feeds it keys (key()) and the pointer (press/drag) and draws it
// (draw(), which also lays the text out for the next keys).
//
// An input method's composition (text-input-v3's preedit) is the owner's to receive: setPreedit
// shows it at the caret, underlined, until the owner commits it (insert) or clears it; caretBox
// says where the caret was drawn, for the input method's candidate window.
//
// What it does not do: rich text, tabs (Tab inserts four
// spaces), spell checking, bidirectional text, font fallback (a glyph the UI
// family lacks shows as its box).
#pragma once

#include "ui/kit/paint.hpp"
#include "ui/kit/ui.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::ui::kit {

struct TextAreaSpec {
    Font font = type::bodyMedium.px(13);
    std::string placeholder;
    bool focused = true;
    bool persistentSelection = false;  // the selection shows while unfocused (the find bar's match)
};

class TextArea {
public:
    enum class Key { No, Moved, Edited };

    const std::string &text() const { return text_; }
    // New text (another page): the caret at `cursor` (clamped), no selection, the undo gone.
    void setText(const std::string &t, size_t cursor = 0);
    // The text changed from outside (another machine's edit): the caret kept where it was.
    void replaceText(const std::string &t);
    size_t cursor() const { return cursor_; }
    void setCursor(size_t at, bool keepAnchor = false);
    bool hasSelection() const { return cursor_ != anchor_; }
    size_t selectionStart() const { return std::min(cursor_, anchor_); }
    size_t selectionEnd() const { return std::max(cursor_, anchor_); }
    std::string selected() const;
    void select(size_t from, size_t to);
    void deselect() { anchor_ = cursor_; }
    // Typed text in place of the selection.
    void insert(const std::string &utf8, uint64_t now);
    // The selection gone (Ctrl+X after its copy).
    void eraseSelection(uint64_t now);

    // A key (keysym, ms_mod bits). Moved: the caret or the selection only; Edited: the text.
    // Not taken here: Ctrl+C, Ctrl+X, Ctrl+V (the owner's clipboard), Escape.
    Key key(Ui &ui, uint32_t sym, uint32_t mods, uint64_t now);
    // The pointer, in the box's coordinates (as the last draw placed it): a press (clicks: 1, 2,
    // 3 for a double or triple click) puts the caret there; a drag extends the selection.
    void press(Ui &ui, float x, float y, bool extend, int clicks);
    void drag(Ui &ui, float x, float y);
    // Drag and drop: the character boundary at a point (box coordinates, as the last draw
    // placed it), whether it is inside the selection, the selection's bounds (box coordinates,
    // clipped to the box), a drop caret drawn at `at` (npos: none).
    size_t positionAt(Ui &ui, float x, float y) const { return hit(ui, x, y); }
    bool inSelection(size_t pos) const { return hasSelection() && pos >= std::min(cursor_, anchor_) && pos < std::max(cursor_, anchor_); }
    Box selectionBounds(Ui &ui) const;
    // What it says of itself (Ui::describe, on the region its owner made for it).
    Access access(const std::string &name, bool focused) const;
    void dropCaret(size_t at) { dropAt_ = at; }
    size_t dropCaretAt() const { return dropAt_; }
    // The text replaced with `t` as one undo step, `from`..`to` selected after (a move within it).
    void assign(const std::string &t, size_t from, size_t to, uint64_t now);
    // A wheel or touchpad over it (px, down positive).
    void scrollBy(float dy);
    // Scrolled so the caret is in view (with a third of the view above it: findMatch).
    void reveal(bool third = false) { reveal_ = third ? 2 : 1; }
    float scroll() const { return scroll_; }
    float contentHeight() const { return contentH_; }
    uint64_t edited() const { return edited_; }

    // Lays the text out to `b` and draws it there (in the frame's scope), clipped to it.
    void draw(Ui &ui, Box b, const TextAreaSpec &s);

    // An input method's composition at the caret ("" none); `cursor`: its caret, bytes into it
    // (-1: at its end).
    void setPreedit(const std::string &t, int cursor = -1) { preedit_ = t, preeditCursor_ = cursor; }
    const std::string &preedit() const { return preedit_; }
    // The caret as last drawn while focused (the frame's coordinates); w 0 before.
    Box caretBox() const { return caretBox_; }

private:
    struct Line {
        size_t start = 0, end = 0;  // bytes; end excludes the newline (a wrapped line keeps its space)
    };
    struct Snapshot {
        std::string text;
        size_t cursor = 0, anchor = 0;
    };
    void layout(Ui &ui, float width, Font f);
    size_t lineOf(size_t pos) const;
    float xOf(Ui &ui, size_t pos) const;
    size_t atX(Ui &ui, size_t line, float x) const;
    size_t hit(Ui &ui, float x, float y) const;
    void remember(uint64_t now, int kind);
    void edit(size_t from, size_t to, const std::string &with, uint64_t now, int kind);
    bool undo(bool redo);
    void keepInView(float viewH);
    void drawText(Ui &ui, Box b, const TextAreaSpec &s, size_t underlineFrom, size_t underlineTo);

    std::string text_;
    std::string preedit_;
    int preeditCursor_ = -1;
    Box caretBox_;
    size_t cursor_ = 0, anchor_ = 0;
    float scroll_ = 0, contentH_ = 0;
    float wantX_ = -1;  // up and down keep the column they started in
    uint64_t edited_ = 0;
    int reveal_ = 0;
    size_t dropAt_ = std::string::npos;
    float boxW_ = 0, boxH_ = 0;
    // The layout (redone when the text, the width or the font changed).
    std::vector<Line> lines_;
    uint64_t revision_ = 1, laidOut_ = 0;
    float laidW_ = 0, lineH_ = 18, viewH_ = 0;
    Font font_;
    // Undo: what the text was before each run of the same kind of edit.
    std::vector<Snapshot> undo_, redo_;
    uint64_t lastEdit_ = 0;
    int lastKind_ = 0;
    // A drag from a double or triple click extends by words or lines.
    int clickUnit_ = 1;
    size_t unitFrom_ = 0, unitTo_ = 0;
};

}  // namespace stillwater::ui::kit
