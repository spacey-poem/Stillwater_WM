#include "ui/kit/text_area.hpp"

#include "ui/kit/controls.hpp"
#include "stillwater/plugin.h"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stillwater::ui::kit {

namespace {
constexpr uint32_t kBack = 0xff08, kTab = 0xff09, kReturn = 0xff0d, kEnter = 0xff8d, kDel = 0xffff;
constexpr uint32_t kHome = 0xff50, kLeft = 0xff51, kUp = 0xff52, kRight = 0xff53, kDown = 0xff54, kPgUp = 0xff55, kPgDn = 0xff56,
                   kEnd = 0xff57, kIsoLeftTab = 0xfe20;
constexpr size_t kUndoMax = 200;
constexpr uint64_t kUndoMergeMs = 1000;
enum Kind { kType = 1, kErase = 2, kOther = 3 };

bool cont(unsigned char c) { return (c & 0xC0) == 0x80; }
size_t prevChar(const std::string &s, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && cont(static_cast<unsigned char>(s[i]))) --i;
    return i;
}
size_t nextChar(const std::string &s, size_t i) {
    if (i >= s.size()) return s.size();
    ++i;
    while (i < s.size() && cont(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}
// A word's character: not a space, not punctuation (ASCII; anything else counts as a letter).
bool wordChar(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u >= 0x80 || std::isalnum(u) || c == '_';
}
size_t wordLeft(const std::string &s, size_t i) {
    while (i > 0 && !wordChar(s[i - 1])) i = prevChar(s, i);
    while (i > 0 && wordChar(s[i - 1])) i = prevChar(s, i);
    return i;
}
size_t wordRight(const std::string &s, size_t i) {
    while (i < s.size() && !wordChar(s[i])) i = nextChar(s, i);
    while (i < s.size() && wordChar(s[i])) i = nextChar(s, i);
    return i;
}
}  // namespace

void TextArea::setText(const std::string &t, size_t cursor) {
    text_ = t;
    cursor_ = anchor_ = std::min(cursor, text_.size());
    while (cursor_ > 0 && cursor_ < text_.size() && cont(static_cast<unsigned char>(text_[cursor_]))) anchor_ = --cursor_;
    scroll_ = 0;
    wantX_ = -1;
    undo_.clear();
    redo_.clear();
    lastKind_ = 0;
    ++revision_;
    reveal_ = 1;
}

void TextArea::replaceText(const std::string &t) {
    if (t == text_) return;
    text_ = t;
    cursor_ = std::min(cursor_, text_.size());
    while (cursor_ > 0 && cursor_ < text_.size() && cont(static_cast<unsigned char>(text_[cursor_]))) --cursor_;
    anchor_ = cursor_;
    lastKind_ = 0;
    ++revision_;
}

void TextArea::setCursor(size_t at, bool keepAnchor) {
    cursor_ = std::min(at, text_.size());
    if (!keepAnchor) anchor_ = cursor_;
    wantX_ = -1;
    reveal_ = 1;
}

std::string TextArea::selected() const {
    const size_t a = std::min(cursor_, anchor_), b = std::max(cursor_, anchor_);
    return text_.substr(a, b - a);
}

void TextArea::select(size_t from, size_t to) {
    anchor_ = std::min(from, text_.size());
    cursor_ = std::min(to, text_.size());
    wantX_ = -1;
}

// What the text was before a run of edits of one kind (typing, erasing): one undo step each.
void TextArea::remember(uint64_t now, int kind) {
    if (kind != lastKind_ || kind == kOther || now - lastEdit_ > kUndoMergeMs || undo_.empty()) {
        undo_.push_back({text_, cursor_, anchor_});
        if (undo_.size() > kUndoMax) undo_.erase(undo_.begin());
    }
    redo_.clear();
    lastKind_ = kind;
    lastEdit_ = now;
}

void TextArea::edit(size_t from, size_t to, const std::string &with, uint64_t now, int kind) {
    remember(now, kind);
    text_.replace(from, to - from, with);
    cursor_ = anchor_ = from + with.size();
    edited_ = now;
    wantX_ = -1;
    reveal_ = 1;
    ++revision_;
}

bool TextArea::undo(bool redo) {
    auto &from = redo ? redo_ : undo_;
    auto &to = redo ? undo_ : redo_;
    if (from.empty()) return false;
    to.push_back({text_, cursor_, anchor_});
    const Snapshot s = std::move(from.back());
    from.pop_back();
    text_ = s.text;
    cursor_ = std::min(s.cursor, text_.size());
    anchor_ = std::min(s.anchor, text_.size());
    lastKind_ = 0;
    wantX_ = -1;
    reveal_ = 1;
    ++revision_;
    return true;
}

void TextArea::insert(const std::string &u, uint64_t now) {
    const size_t a = std::min(cursor_, anchor_), b = std::max(cursor_, anchor_);
    edit(a, b, u, now, a == b && u.find('\n') == std::string::npos && u.size() <= 4 ? kType : kOther);
}

void TextArea::eraseSelection(uint64_t now) {
    if (!hasSelection()) return;
    const size_t a = std::min(cursor_, anchor_), b = std::max(cursor_, anchor_);
    edit(a, b, {}, now, kOther);
}

// ── Layout ──────────────────────────────────────────────────────────────────────

// Each paragraph broken into lines no wider than `width`, at spaces (a word
// wider than the line breaks where it must).
void TextArea::layout(Ui &ui, float width, Font f) {
    if (laidOut_ == revision_ && std::fabs(laidW_ - width) < 0.5f && f.size == font_.size && f.weight == font_.weight) return;
    laidOut_ = revision_;
    laidW_ = width;
    font_ = f;
    lineH_ = std::ceil(lineHeight(ui, f) * 1.15f);
    lines_.clear();
    auto w = [&](size_t a, size_t b) { return textWidth(ui, text_.substr(a, b - a), f); };
    size_t p = 0;
    for (;;) {
        const size_t nl = text_.find('\n', p);
        const size_t pe = nl == std::string::npos ? text_.size() : nl;
        size_t s = p;
        if (s == pe) lines_.push_back({s, s});
        while (s < pe) {
            // The longest run from s that fits, ending after a space if one does.
            if (w(s, pe) <= width) {
                lines_.push_back({s, pe});
                break;
            }
            size_t fit = s, lastSpace = std::string::npos;
            for (size_t i = s; i < pe;) {
                const size_t n = nextChar(text_, i);
                if (w(s, n) > width) break;
                fit = n;
                if (text_[i] == ' ') lastSpace = n;
                i = n;
            }
            size_t e = lastSpace != std::string::npos && lastSpace > s ? lastSpace : fit;
            if (e == s) e = nextChar(text_, s);  // not even one character fits
            lines_.push_back({s, e});
            s = e;
        }
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
    contentH_ = float(lines_.size()) * lineH_;
}

size_t TextArea::lineOf(size_t pos) const {
    // The last line starting at or before pos (a wrap point belongs to the line it starts).
    size_t lo = 0, hi = lines_.size();
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        if (lines_[mid].start <= pos) lo = mid;
        else hi = mid;
    }
    // At a wrapped line's very end the caret shows at the next line's start, except at the text's end.
    return lo;
}

float TextArea::xOf(Ui &ui, size_t pos) const {
    if (lines_.empty()) return 0;
    const Line &l = lines_[lineOf(pos)];
    return textWidth(ui, text_.substr(l.start, std::min(pos, l.end) - l.start), font_);
}

// The character boundary on `line` nearest to x.
size_t TextArea::atX(Ui &ui, size_t line, float x) const {
    if (lines_.empty()) return 0;
    const Line &l = lines_[std::min(line, lines_.size() - 1)];
    // A wrapped line's last boundary is the next line's start: stop before its trailing space.
    size_t end = l.end;
    const bool wrapped = line + 1 < lines_.size() && lines_[line + 1].start == l.end;
    if (wrapped && end > l.start) end = prevChar(text_, end);
    float prevW = 0;
    for (size_t i = l.start; i < end;) {
        const size_t n = nextChar(text_, i);
        const float nw = textWidth(ui, text_.substr(l.start, n - l.start), font_);
        if (x < (prevW + nw) / 2) return i;
        prevW = nw;
        i = n;
    }
    return end;
}

size_t TextArea::hit(Ui &ui, float x, float y) const {
    if (lines_.empty()) return 0;
    const float cy = y + scroll_;
    const long line = std::clamp(long(std::floor(cy / lineH_)), 0L, long(lines_.size()) - 1);
    return atX(ui, size_t(line), x);
}

void TextArea::keepInView(float viewH) {
    if (viewH <= 0) return;
    const float maxScroll = std::max(0.f, contentH_ - viewH);
    if (reveal_ && !lines_.empty()) {
        const float y = float(lineOf(cursor_)) * lineH_;
        if (reveal_ == 2) scroll_ = y - viewH / 3;
        else if (y < scroll_) scroll_ = y;
        else if (y + lineH_ > scroll_ + viewH) scroll_ = y + lineH_ - viewH;
    }
    reveal_ = 0;
    scroll_ = std::clamp(scroll_, 0.f, maxScroll);
}

// ── Input ───────────────────────────────────────────────────────────────────────

TextArea::Key TextArea::key(Ui &ui, uint32_t sym, uint32_t mods, uint64_t now) {
    const bool ctrl = mods & MS_MOD_CTRL, shift = mods & MS_MOD_SHIFT;
    if (mods & (MS_MOD_ALT | MS_MOD_LOGO)) return Key::No;
    const size_t a = std::min(cursor_, anchor_), b = std::max(cursor_, anchor_);
    auto move = [&](size_t to, bool keepCol = false) {
        if (!keepCol) wantX_ = -1;
        cursor_ = std::min(to, text_.size());
        if (!shift) anchor_ = cursor_;
        reveal_ = 1;
        edited_ = now;  // the caret shows at once
        return Key::Moved;
    };
    if (ctrl) {
        switch (sym) {
        case 'a': case 'A':
            anchor_ = 0, cursor_ = text_.size(), wantX_ = -1;
            return Key::Moved;
        case 'z': return undo(false) ? Key::Edited : Key::Moved;
        case 'Z': case 'y': case 'Y': return undo(true) ? Key::Edited : Key::Moved;
        case kLeft: return move(wordLeft(text_, cursor_));
        case kRight: return move(wordRight(text_, cursor_));
        case kHome: return move(0);
        case kEnd: return move(text_.size());
        case kBack:
            if (a != b) edit(a, b, {}, now, kErase);
            else if (cursor_ > 0) edit(wordLeft(text_, cursor_), cursor_, {}, now, kErase);
            else return Key::No;
            return Key::Edited;
        case kDel:
            if (a != b) edit(a, b, {}, now, kErase);
            else if (cursor_ < text_.size()) edit(cursor_, wordRight(text_, cursor_), {}, now, kErase);
            else return Key::No;
            return Key::Edited;
        default: return Key::No;
        }
    }
    switch (sym) {
    case kLeft:
        if (a != b && !shift) return move(a);
        return move(prevChar(text_, cursor_));
    case kRight:
        if (a != b && !shift) return move(b);
        return move(nextChar(text_, cursor_));
    case kUp:
    case kDown:
    case kPgUp:
    case kPgDn: {
        if (lines_.empty()) return Key::Moved;
        if (wantX_ < 0) wantX_ = xOf(ui, cursor_);
        const long step = sym == kUp ? -1 : sym == kDown ? 1 : long(std::max(1.f, std::floor(viewH_ / lineH_) - 1)) * (sym == kPgUp ? -1 : 1);
        const long line = long(lineOf(cursor_)) + step;
        if (line < 0) return move(0, true);
        if (line >= long(lines_.size())) return move(text_.size(), true);
        return move(atX(ui, size_t(line), wantX_), true);
    }
    case kHome:
        if (lines_.empty()) return move(0);
        return move(lines_[lineOf(cursor_)].start);
    case kEnd: {
        if (lines_.empty()) return move(text_.size());
        const size_t li = lineOf(cursor_);
        size_t e = lines_[li].end;
        if (li + 1 < lines_.size() && lines_[li + 1].start == e && e > lines_[li].start) e = prevChar(text_, e);
        return move(e);
    }
    case kBack:
        if (a != b) edit(a, b, {}, now, kErase);
        else if (cursor_ > 0) edit(prevChar(text_, cursor_), cursor_, {}, now, kErase);
        else return Key::No;
        return Key::Edited;
    case kDel:
        if (a != b) edit(a, b, {}, now, kErase);
        else if (cursor_ < text_.size()) edit(cursor_, nextChar(text_, cursor_), {}, now, kErase);
        else return Key::No;
        return Key::Edited;
    case kTab:
    case kIsoLeftTab:
        if (shift) return Key::No;
        insert("    ", now);
        return Key::Edited;
    case kReturn:
    case kEnter: {
        if (shift) {
            insert("\n", now);
            return Key::Edited;
        }
        // ScratchpadPopout.qml: a "-", "*" or "•" bullet, or "1." / "1)", carries on to the next
        // line; Enter on an empty item ends the list.
        const size_t ls = a == 0 ? 0 : text_.rfind('\n', a - 1) == std::string::npos ? 0 : text_.rfind('\n', a - 1) + 1;
        const std::string line = text_.substr(ls, a - ls);
        size_t i = 0;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        const std::string indent = line.substr(0, i);
        std::string marker;
        size_t bodyAt = std::string::npos;
        if (i < line.size() && (line[i] == '-' || line[i] == '*') && i + 1 < line.size() && line[i + 1] == ' ') {
            marker = line.substr(i, 1);
            bodyAt = i + 2;
        } else if (line.compare(i, 3, "\xE2\x80\xA2") == 0 && i + 3 < line.size() && line[i + 3] == ' ') {
            marker = "\xE2\x80\xA2";
            bodyAt = i + 4;
        } else {
            size_t d = i;
            while (d < line.size() && std::isdigit(static_cast<unsigned char>(line[d]))) ++d;
            if (d > i && d + 1 < line.size() && (line[d] == '.' || line[d] == ')') && line[d + 1] == ' ') {
                marker = std::to_string(std::stol(line.substr(i, d - i)) + 1) + line[d];
                bodyAt = d + 2;
            }
        }
        if (bodyAt != std::string::npos) {
            while (bodyAt < line.size() && line[bodyAt] == ' ') ++bodyAt;
            if (bodyAt >= line.size() && a == b) {
                edit(ls, a, {}, now, kOther);  // an empty item: the list ends
                return Key::Edited;
            }
            insert("\n" + indent + marker + " ", now);
            return Key::Edited;
        }
        insert("\n", now);
        return Key::Edited;
    }
    default: break;
    }
    const std::string t = keysymText(sym);
    if (t.empty()) return Key::No;
    insert(t, now);
    return Key::Edited;
}

void TextArea::press(Ui &ui, float x, float y, bool extend, int clicks) {
    const size_t at = hit(ui, x, y);
    wantX_ = -1;
    clickUnit_ = std::clamp(clicks, 1, 3);
    if (clickUnit_ == 1) {
        cursor_ = at;
        if (!extend) anchor_ = at;
        return;
    }
    if (clickUnit_ == 2) {
        size_t s = at, e = at;
        while (s > 0 && wordChar(text_[s - 1])) s = prevChar(text_, s);
        while (e < text_.size() && wordChar(text_[e])) e = nextChar(text_, e);
        unitFrom_ = s, unitTo_ = e;
    } else {
        const size_t s = at == 0 ? 0 : text_.rfind('\n', at - 1) == std::string::npos ? 0 : text_.rfind('\n', at - 1) + 1;
        const size_t nl = text_.find('\n', at);
        unitFrom_ = s, unitTo_ = nl == std::string::npos ? text_.size() : nl;
    }
    anchor_ = unitFrom_, cursor_ = unitTo_;
}

void TextArea::drag(Ui &ui, float x, float y) {
    const size_t at = hit(ui, x, y);
    reveal_ = 1;
    if (clickUnit_ == 1) {
        cursor_ = at;
        return;
    }
    // By whole words (a double click) or lines (a triple click), the first one kept.
    auto unitStart = [&](size_t i) {
        if (clickUnit_ == 3) return i == 0 ? size_t(0) : text_.rfind('\n', i - 1) == std::string::npos ? size_t(0) : text_.rfind('\n', i - 1) + 1;
        while (i > 0 && wordChar(text_[i - 1])) i = prevChar(text_, i);
        return i;
    };
    auto unitEnd = [&](size_t i) {
        if (clickUnit_ == 3) {
            const size_t nl = text_.find('\n', i);
            return nl == std::string::npos ? text_.size() : nl;
        }
        while (i < text_.size() && wordChar(text_[i])) i = nextChar(text_, i);
        return i;
    };
    if (at < unitFrom_) anchor_ = unitTo_, cursor_ = unitStart(at);
    else anchor_ = unitFrom_, cursor_ = std::max(unitEnd(at), unitTo_);
}

void TextArea::scrollBy(float dy) { scroll_ += dy; }

void TextArea::assign(const std::string &t, size_t from, size_t to, uint64_t now) {
    remember(now, kOther);
    text_ = t;
    anchor_ = std::min(from, text_.size());
    cursor_ = std::min(to, text_.size());
    edited_ = now;
    wantX_ = -1;
    reveal_ = 1;
    ++revision_;
}

Box TextArea::selectionBounds(Ui &ui) const {
    if (!hasSelection() || lines_.empty()) return {};
    const size_t sa = std::min(cursor_, anchor_), sb = std::max(cursor_, anchor_);
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (size_t li = lineOf(sa); li < lines_.size() && lines_[li].start <= sb; ++li) {
        const Line &l = lines_[li];
        if (sb <= l.start && li != lineOf(sa)) break;
        const size_t from = std::max(sa, l.start), to = std::min(sb, l.end);
        const float a = textWidth(ui, text_.substr(l.start, from - l.start), font_);
        const float b = textWidth(ui, text_.substr(l.start, to - l.start), font_);
        const float y = float(li) * lineH_ - scroll_;
        x0 = std::min(x0, a), x1 = std::max(x1, std::max(b, a + 4));
        y0 = std::min(y0, y), y1 = std::max(y1, y + lineH_);
    }
    x0 = std::max(0.f, x0), y0 = std::max(0.f, y0);
    x1 = std::min(boxW_, x1), y1 = std::min(boxH_, y1);
    if (x1 <= x0 || y1 <= y0) return {};
    return {x0, y0, x1 - x0, y1 - y0};
}

Access TextArea::access(const std::string &name, bool focused) const {
    Access a;
    a.role = Role::Entry;
    a.name = name;
    a.states = kAccMultiLine | accIf(focused, kAccFocused);
    a.text = text_;
    a.caret = cursor_;
    a.selFrom = std::min(cursor_, anchor_), a.selTo = std::max(cursor_, anchor_);
    return a;
}

// ── Drawing ─────────────────────────────────────────────────────────────────────

void TextArea::draw(Ui &ui, Box b, const TextAreaSpec &s) {
    if (preedit_.empty() || !s.focused) {
        drawText(ui, b, s, 0, 0);
        return;
    }
    // A composition: drawn in place at the caret (over a selection's start), underlined, with
    // its own caret; the text itself is untouched (the commit inserts it).
    const std::string saved = text_;
    const size_t savedCursor = cursor_, savedAnchor = anchor_;
    const size_t at = std::min(cursor_, anchor_);
    text_.insert(at, preedit_);
    const size_t pc = preeditCursor_ < 0 ? preedit_.size() : std::min(size_t(preeditCursor_), preedit_.size());
    cursor_ = anchor_ = at + pc;
    ++revision_;
    reveal_ = 1;
    drawText(ui, b, s, at, at + preedit_.size());
    text_ = saved;
    cursor_ = savedCursor, anchor_ = savedAnchor;
    ++revision_;
}

void TextArea::drawText(Ui &ui, Box b, const TextAreaSpec &s, size_t underlineFrom, size_t underlineTo) {
    const Palette &P = ui.pal();
    layout(ui, std::max(10.f, b.w - 2), s.font);
    viewH_ = b.h;
    boxW_ = b.w, boxH_ = b.h;
    keepInView(b.h);
    // On whole device pixels: the text snaps its baselines to them, so a scroll between pixels
    // would step the lines against the box (kit::pixelOffset).
    scroll_ = pixelOffset(ui, scroll_);
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRect(b.sk());
    if (text_.empty()) {
        if (!s.placeholder.empty()) kit::text(ui, s.placeholder, b.x, b.y + midBaseline(ui, s.font, 0, lineH_), s.font, P.colorOnSurfaceVariant);
    }
    const size_t first = size_t(std::max(0.f, std::floor(scroll_ / lineH_)));
    const size_t last = std::min(lines_.size(), size_t(std::ceil((scroll_ + b.h) / lineH_)) + 1);
    const size_t sa = std::min(cursor_, anchor_), sb = std::max(cursor_, anchor_);
    const bool showSel = sa != sb && (s.focused || s.persistentSelection);
    const Rgba selColor = fade(P.primary, s.focused ? 0.32f : 0.22f);
    for (size_t li = first; li < last; ++li) {
        const Line &l = lines_[li];
        const float y = b.y + float(li) * lineH_ - scroll_;
        if (showSel && sb > l.start && sa <= l.end) {
            const size_t from = std::max(sa, l.start), to = std::min(sb, l.end);
            const float x0 = textWidth(ui, text_.substr(l.start, from - l.start), font_);
            float x1 = textWidth(ui, text_.substr(l.start, to - l.start), font_);
            // The newline itself selected: a little past the line's end, as a text field shows it.
            const bool hard = l.end < text_.size() && text_[l.end] == '\n';
            if (sb > l.end && hard) x1 += 6;
            if (x1 > x0) fill(ui, {b.x + x0, y, x1 - x0, lineH_}, 2, selColor);
        }
        if (l.end > l.start) kit::text(ui, text_.substr(l.start, l.end - l.start), b.x, y + midBaseline(ui, font_, 0, lineH_), font_, P.colorOnSurface);
        // The composition's underline, on each line it covers.
        if (underlineTo > underlineFrom && underlineTo > l.start && underlineFrom < l.end) {
            const size_t from = std::max(underlineFrom, l.start), to = std::min(underlineTo, l.end);
            const float x0 = textWidth(ui, text_.substr(l.start, from - l.start), font_);
            const float x1 = textWidth(ui, text_.substr(l.start, to - l.start), font_);
            fill(ui, {b.x + x0, y + lineH_ - 2.5f, x1 - x0, 1.5f}, 0, P.primary);
        }
    }
    // Where a drag would drop: a caret of its own, steady.
    if (dropAt_ != std::string::npos && !lines_.empty()) {
        const size_t li = lineOf(std::min(dropAt_, text_.size()));
        const float x = textWidth(ui, text_.substr(lines_[li].start, std::min(dropAt_, lines_[li].end) - lines_[li].start), font_);
        fill(ui, {b.x + x - 0.5f, b.y + float(li) * lineH_ - scroll_, 2, lineH_}, 1, P.secondary);
    }
    if (s.focused && dropAt_ == std::string::npos && !lines_.empty()) {
        const size_t li = lineOf(cursor_);
        const float x = textWidth(ui, text_.substr(lines_[li].start, std::min(cursor_, lines_[li].end) - lines_[li].start), font_);
        const float y = b.y + float(li) * lineH_ - scroll_;
        caretBox_ = {b.x + x, y, 1.5f, lineH_};
        if (((ui.now() - edited_) / 530) % 2 == 0 || underlineTo > underlineFrom) fill(ui, {b.x + x, y + 1, 1.5f, lineH_ - 2}, 0, P.primary);
    }
    c->restore();
}

}  // namespace stillwater::ui::kit
