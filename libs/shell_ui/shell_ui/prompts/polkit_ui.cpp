#include "shell_ui/prompts/polkit_ui.hpp"

#include "ui/kit/paint.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kPad = 28, kGap = 20, kRadius = 28, kDetailsMax = 180;  // kRadius: OverlayContent::radius()
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d;
constexpr Font kTitle{24, 700}, kMsg{14, 400}, kChipName{13, 700}, kChipLogin{11, 400}, kNote{12, 400}, kDetKey{11, 400},
    kDetVal{12, 400}, kDetHead{12, 700};

// QML's shake: -12, 10, -6, 3, 0 over 50, 70, 60, 50, 40 ms.
float shakeAt(uint64_t ms) {
    static const struct { float to; uint64_t d; } steps[] = {{-12, 50}, {10, 70}, {-6, 60}, {3, 50}, {0, 40}};
    float from = 0;
    uint64_t t = 0;
    for (auto &s : steps) {
        if (ms < t + s.d) return from + (s.to - from) * float(ms - t) / float(s.d);
        from = s.to, t += s.d;
    }
    return 0;
}
}  // namespace

PolkitPrompt::PolkitPrompt(const Host &host, CriticalOverlay &overlay) : host_(host), overlay_(overlay) {}

PolkitPrompt::~PolkitPrompt() { close(); }

void PolkitPrompt::close() {
    if (blink_) host_.timerCancel(blink_), blink_ = 0;
    if (shake_) host_.timerCancel(shake_), shake_ = 0;
    if (id_) overlay_.close(id_), id_ = 0;
    shakeX_ = 0;
}

void PolkitPrompt::setView(const svc::PolkitView &v) {
    const bool was = open_;
    const bool newRequest = !was || v.actionId != view_.actionId || v.identityIndex != view_.identityIndex;
    const bool failed = v.failures != seenFailures_;
    const bool missed = v.scanMisses != seenMisses_;
    view_ = v;
    if (!v.active) {
        open_ = false;
        field_.clear(host_.timeMs());
        close();
        details_ = false;
        seenFailures_ = 0;
        seenMisses_ = 0;
        return;
    }
    if (!was) {
        open_ = true;
        details_ = false;
        detailsScroll_ = 0;
        field_.clear(host_.timeMs());
        seenFailures_ = v.failures;
        seenMisses_ = v.scanMisses;
        id_ = overlay_.show(this, Backdrop::Translucent, 0.6f, CriticalOverlay::kPriorityPolkit);
        blink_ = host_.timerStart(500, true);
        return;
    }
    if (newRequest) field_.clear(host_.timeMs());
    if (failed || missed) {
        if (failed) field_.clear(host_.timeMs());
        seenFailures_ = v.failures;
        seenMisses_ = v.scanMisses;
        shakeAt_ = host_.timeMs();
        if (!shake_) shake_ = host_.timerStart(16, true);
    }
    overlay_.relayout(id_);
}

void PolkitPrompt::shakeStep() {
    const uint64_t t = host_.timeMs() - shakeAt_;
    shakeX_ = t >= 270 ? 0.f : shakeAt(t);
    overlay_.relayout(id_, true);
    if (t >= 270 && shake_) host_.timerCancel(shake_), shake_ = 0;
}

void PolkitPrompt::submit() {
    if (view_.busy) return;
    emit({PolkitPromptAction::Submit, field_.text, 0});
    field_.clear(host_.timeMs());
}

void PolkitPrompt::click(const Event &e) {
    std::string rest;
    if (e.is("cancel")) emit({PolkitPromptAction::Cancel, {}, 0});
    else if (e.is("auth")) submit();
    else if (e.is("details")) details_ = !details_, detailsScroll_ = 0, overlay_.relayout(id_);
    else if (e.under("chip/", &rest)) emit({PolkitPromptAction::Select, {}, std::atoi(rest.c_str())});
}

bool PolkitPrompt::axis(double d) {
    if (!details_) return false;
    const float maxScroll = std::max(0.f, detailsContent_ - (kDetailsMax - 24));
    detailsScroll_ = std::clamp(detailsScroll_ + float(d), 0.f, maxScroll);
    overlay_.damage(id_);
    return true;
}

void PolkitPrompt::key(uint32_t sym, uint32_t mods) {
    // Super's bindings, modifiers on their own and the like are not text; the rest is the field's.
    if (sym == kEscape) return emit({PolkitPromptAction::Cancel, {}, 0});
    if (view_.busy) return;
    if (sym == kReturn || sym == kEnter) submit();
    else if (field_.key(sym, mods, host_.timeMs())) overlay_.damage(id_);
}

CardWords PolkitPrompt::words() const {
    CardWords w;
    w.what = "Authentication required" + (view_.message.empty() ? "" : ". " + view_.message);
    w.once = "Escape: cancel";
    w.again = view_.failures + view_.scanMisses;
    w.note = !view_.errorText.empty() ? view_.errorText : view_.waiting() ? "" : view_.infoText;
    if (view_.waiting()) {
        w.at = view_.infoText;
    } else if (!view_.busy) {
        w.at = view_.prompt.empty() ? "Password" : view_.prompt;
        while (!w.at.empty() && (w.at.back() == ' ' || w.at.back() == ':')) w.at.pop_back();
        if (const size_t i = size_t(view_.identityIndex); i < view_.identities.size()) w.at += ", " + view_.identities[i].realName;
    }
    return w;
}

bool PolkitPrompt::timer(ms_handle t) {
    if (!t) return false;
    if (t == blink_) return overlay_.damage(id_), true;
    if (t == shake_) return shakeStep(), true;
    return false;
}

float PolkitPrompt::draw(Ui &ui, float W) {
    const Palette &P = ui.pal();
    const float inner = W - 2 * kPad;
    float y = kPad;
    // Laid out first (the card's height is what it adds up to), drawn after.
    const float iconTop = y;
    y += 64 + kGap;
    // Title and message.
    const float titleTop = y;
    y += lineHeight(ui, kTitle) + 6;
    std::vector<std::string> msg;
    if (!view_.message.empty()) msg = wrap(ui, view_.message, kMsg, inner, 6);
    const float msgTop = y;
    y += float(msg.size()) * lineHeight(ui, kMsg);
    y += kGap;
    // Who.
    float chipsTop = y;
    const bool several = view_.identities.size() > 1;
    float chipX = 0, chipRow = 0;
    struct ChipPos { float x, y, w; int i; };
    std::vector<ChipPos> chips;
    for (size_t i = 0; i < view_.identities.size(); ++i) {
        if (int(i) != view_.identityIndex && !several) continue;
        const auto &id = view_.identities[i];
        const float tw = std::max(textWidth(ui, id.realName, kChipName), id.realName != id.name ? textWidth(ui, id.name, kChipLogin) : 0.f);
        const float cw = 6 + 32 + 10 + tw + 18;
        if (chipX > 0 && chipX + cw > inner) chipX = 0, chipRow += 52;
        chips.push_back({chipX, chipsTop + chipRow, cw, int(i)});
        chipX += cw + 8;
    }
    y = chipsTop + (chips.empty() ? 0 : chipRow + 44) + (chips.empty() ? 0 : kGap);
    // Field and what PAM said.
    const float fieldTop = y;
    y += 48;
    // Waiting on a reader: its instruction is in the field's place, the note is only an error.
    const bool waiting = view_.waiting();
    const std::string note = !view_.errorText.empty() ? view_.errorText : waiting ? std::string() : view_.infoText;
    std::vector<std::string> noteLines;
    if (!note.empty()) noteLines = wrap(ui, note, kNote, inner - 4, 4);
    const float noteTop = y + 8;
    if (!noteLines.empty()) y += 8 + float(noteLines.size()) * lineHeight(ui, kNote);
    y += kGap;
    // Details.
    const float detTop = y;
    y += 20;
    float boxH = 0;
    std::vector<std::pair<std::string, std::vector<std::string>>> rows;
    if (details_) {
        y += 8;
        std::vector<std::pair<std::string, std::string>> all{{"Action", view_.actionId}};
        for (auto &d : view_.details) all.push_back(d);
        float content = 0;
        for (auto &[k, v] : all) {
            // WrapAnywhere: break the value at the box's width, whatever the characters.
            std::vector<std::string> ls;
            std::string cur;
            for (size_t i = 0; i < v.size();) {
                size_t n = 1;
                while (i + n < v.size() && (v[i + n] & 0xc0) == 0x80) ++n;
                const std::string next = cur + v.substr(i, n);
                if (!cur.empty() && textWidth(ui, next, kDetVal) > inner - 24) ls.push_back(cur), cur.clear();
                cur += v.substr(i, n);
                i += n;
            }
            ls.push_back(cur);
            content += lineHeight(ui, kDetKey) + 1 + float(ls.size()) * lineHeight(ui, kDetVal) + 8;
            rows.push_back({k, std::move(ls)});
        }
        content -= 8;
        detailsContent_ = content;
        boxH = std::min(content + 24, kDetailsMax);
        y += boxH;
    }
    y += kGap + 4;
    const float btnTop = y;
    y += 32 + kPad;
    const float H = y;

    // ── drawing ──
    rect(ui, {0, 0, W, H}, kRadius, P.surfaceContainer, 1, P.outlineVariant);
    circle(ui, W / 2, iconTop + 32, 32, P.primaryContainer);
    glyph(ui, "admin_panel_settings", W / 2, iconTop + 32, 32, P.colorOnPrimaryContainer);
    text(ui, "Authentication required", W / 2, titleTop + lineHeight(ui, kTitle) * 0.8f, kTitle, P.colorOnSurface, Align::Center);
    for (size_t i = 0; i < msg.size(); ++i)
        text(ui, msg[i], W / 2, msgTop + float(i) * lineHeight(ui, kMsg) + lineHeight(ui, kMsg) * 0.8f, kMsg, P.colorOnSurfaceVariant, Align::Center);
    // Chips.
    const float chipsW = [&] { float r = 0; for (auto &c : chips) r = std::max(r, c.x + c.w); return r; }();
    const float chipsX0 = kPad + (inner - chipsW) / 2;
    for (const ChipPos &c : chips) {
        const auto &id = view_.identities[size_t(c.i)];
        const bool sel = c.i == view_.identityIndex;
        const Box b{chipsX0 + c.x, c.y, c.w, 44};
        fill(ui, b, 22, sel ? P.secondaryContainer : P.surfaceContainerLow);
        if (!sel) stateLayer(ui, "chip/" + std::to_string(c.i), b, 22, P.colorOnSurface);
        circle(ui, b.x + 6 + 16, b.cy(), 16, sel ? P.primary : P.surfaceVariant);
        std::string initial = id.realName.substr(0, id.realName.empty() ? 0 : 1);
        for (auto &ch : initial) ch = char(std::toupper((unsigned char)ch));
        text(ui, initial, b.x + 6 + 16, midBaseline(ui, kChipName, b.cy() - 8, 16), kChipName, sel ? P.colorOnPrimary : P.colorOnSurface, Align::Center);
        const Rgba nameC = sel ? P.colorOnSecondaryContainer : P.colorOnSurface, loginC = sel ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant;
        const bool two = id.realName != id.name;
        const float tx = b.x + 6 + 32 + 10;
        const float th = lineHeight(ui, kChipName) + (two ? lineHeight(ui, kChipLogin) : 0);
        const float ty = b.cy() - th / 2;
        text(ui, id.realName, tx, ty + lineHeight(ui, kChipName) * 0.8f, kChipName, nameC);
        if (two) text(ui, id.name, tx, ty + lineHeight(ui, kChipName) + lineHeight(ui, kChipLogin) * 0.8f, kChipLogin, loginC);
    }
    // Field (kit::textField: the overlay's cards draw the same one).
    const Box fb{kPad, fieldTop, inner, 48};
    const bool err = !view_.errorText.empty();
    if (waiting) {
        std::string lower = view_.infoText;
        for (auto &ch : lower) ch = char(std::tolower((unsigned char)ch));
        const bool finger = lower.find("finger") != std::string::npos;
        fill(ui, fb, 24, P.secondaryContainer);
        glyph(ui, finger ? "fingerprint" : "touch_app", fb.x + 28, fb.cy(), 26, P.colorOnSecondaryContainer);
        std::vector<std::string> ls = wrap(ui, view_.infoText, kMsg, fb.w - 56 - 16, 2);
        const float lh = lineHeight(ui, kMsg), top = fb.cy() - float(ls.size()) * lh / 2;
        for (size_t i = 0; i < ls.size(); ++i)
            text(ui, ls[i], fb.x + 56, top + float(i) * lh + lh * 0.8f, kMsg, P.colorOnSecondaryContainer);
    } else {
        TextFieldSpec fs;
        std::string ph = view_.busy && view_.prompt.empty() ? "Please wait…" : (view_.prompt.empty() ? "Password" : view_.prompt);
        if (!view_.prompt.empty() && ph.back() == ':') ph.pop_back();
        fs.placeholder = ph;
        fs.icon = "lock";
        fs.password = true;
        fs.revealable = true;
        fs.reveal = view_.echo;
        fs.focused = !view_.busy;
        fs.error = err;
        textField(ui, "field", fb, field_, fs);
    }
    for (size_t i = 0; i < noteLines.size(); ++i)
        text(ui, noteLines[i], kPad + 4, noteTop + float(i) * lineHeight(ui, kNote) + lineHeight(ui, kNote) * 0.8f, kNote,
             err ? P.errorColor : P.colorOnSurfaceVariant);
    // Details.
    {
        const Box tb{kPad, detTop, 90, 20};
        ui.hit("details", tb, 4, kClick | kNoHover);
        glyph(ui, details_ ? "expand_less" : "expand_more", tb.x + 9, tb.cy(), 18, P.colorOnSurfaceVariant);
        text(ui, "Details", tb.x + 22, midBaseline(ui, kDetHead, tb.y, tb.h), kDetHead, P.colorOnSurfaceVariant);
    }
    if (details_) {
        const Box db{kPad, detTop + 28, inner, boxH};
        fill(ui, db, 16, P.surfaceContainerLow);
        Ui::Scope scope(ui, db.inset(12), db.x + 12, db.y + 12 - detailsScroll_);
        float ry = 0;
        for (auto &[k, ls] : rows) {
            text(ui, k, 0, ry + lineHeight(ui, kDetKey) * 0.8f, kDetKey, P.colorOnSurfaceVariant);
            ry += lineHeight(ui, kDetKey) + 1;
            for (auto &l : ls) {
                text(ui, l, 0, ry + lineHeight(ui, kDetVal) * 0.8f, kDetVal, P.colorOnSurface);
                ry += lineHeight(ui, kDetVal);
            }
            ry += 8;
        }
    }
    // Buttons.
    PillSpec cancel;
    cancel.text = "Cancel", cancel.variant = PillVariant::Tonal;
    pillButton(ui, "cancel", kPad, btnTop, cancel);
    PillSpec go;
    go.text = waiting ? "Waiting…" : view_.busy ? "Authenticating…" : "Authenticate", go.variant = PillVariant::Filled, go.enabled = !view_.busy;
    const float gw = pillWidth(ui, go);
    pillButton(ui, "auth", W - kPad - gw, btnTop, go);
    return H;
}

}  // namespace stillwater::ui
