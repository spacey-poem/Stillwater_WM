#include "shell_ui/prompts/agent_card.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/state_glyph.hpp"

#include <algorithm>
#include <cstdlib>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kPad = 20, kRow = 40, kField = 44;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d, kUp = 0xff52, kDown = 0xff54, kTab = 0xff09, kBackTab = 0xfe20;
const Font kTitle = type::titleMedium, kWords = type::bodyLarge, kNote = type::bodySmall, kChoice = type::labelLarge;

std::string trimmed(const std::string &s) {
    const size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
}  // namespace

void AgentCard::heard(const std::string &words) {
    if (spec_.kind == AgentCardSpec::Hand || field_.text.size() + words.size() > kMost) return;
    field_.insert((field_.text.empty() || field_.text.back() == ' ' ? "" : " ") + trimmed(words), state.now);
    at_ = -1;
}

float AgentCard::draw(Ui &ui, float W) {
    const Palette &P = ui.pal();
    const float inner = W - 2 * kPad;
    const bool hand = spec_.kind == AgentCardSpec::Hand;
    const auto text = wrap(ui, spec_.text, kWords, inner, 12);
    const auto note = spec_.note.empty() ? std::vector<std::string>{} : wrap(ui, spec_.note, kNote, inner, 4);
    const float line = 23, small = 17;
    const float textTop = 60, noteTop = textTop + float(text.size()) * line + (note.empty() ? 0 : 6);
    const float choiceTop = noteTop + float(note.size()) * small + (spec_.choices.empty() ? 0 : 12);
    const float fieldTop = choiceTop + float(spec_.choices.size()) * (kRow + 6) + (hand ? 0 : 12);
    const float btnTop = hand ? choiceTop + 18 : fieldTop + kField + 14;
    const float H = btnTop + 32 + kPad - 4;

    rect(ui, {0, 0, W, H}, radius(), P.surfaceContainer, 1, P.outlineVariant);
    if (spec_.kind == AgentCardSpec::Done)
        glyph(ui, "check_circle", kPad + 12, 32, 24, P.primary, 1);
    else
        drawStateGlyph(ui, "agent-card", {kPad, 20, 24, 24}, {StateGlyph::Agent, 0, "waiting", false, 0}, P.surfaceContainer, 1);
    label(ui, spec_.title, {kPad + 34, 12, inner - 34 - (hand ? 74.f : 36.f), 40}, kTitle, P.colorOnSurface);
    const Box cross{W - 12 - 36, 14, 36, 36};
    stateLayer(ui, "close", cross, 18, P.colorOnSurface);
    glyph(ui, "close", cross.cx(), cross.cy(), 22, P.colorOnSurfaceVariant);
    ui.tip("close", spec_.kind == AgentCardSpec::Done ? "Close" : hand ? "I won't" : "No answer");
    if (hand) {
        const Box b{cross.x - 38, 14, 36, 36};
        stateLayer(ui, "fold", b, 18, P.colorOnSurface);
        glyph(ui, "keyboard_arrow_up", b.cx(), b.cy(), 22, P.colorOnSurfaceVariant);
        ui.tip("fold", "Out of the way");
    }

    lines(ui, text, kPad, textTop + line * .72f, line, kWords, P.colorOnSurface);
    lines(ui, note, kPad, noteTop + small * .72f, small, kNote, P.colorOnSurfaceVariant);
    for (size_t i = 0; i < spec_.choices.size(); ++i) {
        const Box b{kPad, choiceTop + float(i) * (kRow + 6), inner, kRow};
        const std::string id = "choice/" + std::to_string(i);
        const bool on = state.focused && at_ == int(i);
        rect(ui, b, 12, on ? P.secondaryContainer : P.surfaceContainerHigh, on ? 2 : 1, on ? P.primary : P.outlineVariant);
        stateLayer(ui, id, b, 12, P.colorOnSurface);
        label(ui, elided(ui, spec_.choices[i], kChoice, b.w - 28), {b.x + 14, b.y, b.w - 28, b.h}, kChoice, on ? P.colorOnSecondaryContainer : P.colorOnSurface);
    }
    if (!hand) {
        const float mic = spec_.voice ? kField + 6 : 0;
        textField(ui, "field", {kPad, fieldTop, inner - mic, kField}, field_,
                  {.placeholder = spec_.kind == AgentCardSpec::Done ? "Ask or tell it something else" : spec_.choices.empty() ? "Your answer" : "Or another answer", .focused = state.focused && at_ < 0});
        if (spec_.voice) {
            iconButton(ui, "mic", W - kPad - kField, fieldTop, {.icon = "mic", .variant = on_ ? Variant::Filled : Variant::Tonal, .size = kField, .iconSize = 22});
            ui.tip("mic", on_ ? "Stop listening" : "Say it");
        }
    }
    float x = W - kPad;
    const auto button = [&](const char *id, const PillSpec &p) { x -= pillWidth(ui, p), pillButton(ui, id, x, btnTop, p), x -= 8; };
    if (hand) button("go", {.text = "Go on"});
    else button("send", {.text = spec_.kind == AgentCardSpec::Done ? "Send" : "Answer", .enabled = !trimmed(field_.text).empty() || at_ >= 0});
    if (spec_.show) button("show", {.text = "Show its window", .variant = PillVariant::Tonal});
    float left = kPad;
    if (spec_.kind != AgentCardSpec::Done) left += pillButton(ui, "stop", kPad, btnTop, {.text = "Stop the agent", .variant = PillVariant::Outlined}) + 12;
    if (!step_.empty()) label(ui, elided(ui, step_, kNote, x - left), {left, btnTop, x - left, 32}, kNote, on_ ? P.primary : P.colorOnSurfaceVariant);
    return H;
}

// The act may delete this card: nothing of `this` is touched after it.
void AgentCard::fire(const char *what, std::string text) {
    if (!act_) return;
    const auto act = act_;
    act(what, text);
}

void AgentCard::submit() {
    if (spec_.kind == AgentCardSpec::Hand) return fire("go");
    if (at_ >= 0 && size_t(at_) < spec_.choices.size()) return fire("choice", spec_.choices[size_t(at_)]);
    if (const std::string t = trimmed(field_.text); !t.empty()) fire("answer", t);
}

void AgentCard::click(const Event &e) {
    std::string rest;
    if (e.under("choice/", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < spec_.choices.size()) fire("choice", spec_.choices[i]);
    } else if (e.is("send")) submit();
    else if (e.is("close")) fire("close");
    else if (e.is("stop")) fire("stop");
    else if (e.is("go")) fire("go");
    else if (e.is("show")) fire("show");
    else if (e.is("fold")) fire("fold");
    else if (e.is("mic")) fire("mic");
    else {
        if (e.is("field")) at_ = -1;
        fire("touched");
    }
}

// The shell's own keys go on: this card holds nobody up.
bool AgentCard::lets(uint32_t sym, uint32_t mods) const {
    return (mods & MS_MOD_LOGO) || sym == 0xffeb || sym == 0xffec || ((mods & MS_MOD_ALT) && (sym == kTab || sym == kBackTab)) || (sym >= 0x1008ff00 && sym <= 0x1008ffff);
}

void AgentCard::key(uint32_t sym, uint32_t mods) {
    if (sym == kEscape) return fire("close");
    if (sym == kReturn || sym == kEnter) return submit();
    const int n = int(spec_.choices.size());
    if (sym == kTab || sym == kBackTab || sym == kUp || sym == kDown) {
        // The answers from top to bottom, then the field, round and round.
        const int now = at_ < 0 ? n : at_, step = sym == kUp || sym == kBackTab || (sym == kTab && (mods & MS_MOD_SHIFT)) ? n : 1;
        at_ = (now + step) % (n + 1);
        if (at_ == n) at_ = -1;
    } else if (spec_.kind != AgentCardSpec::Hand) {
        const auto was = field_;
        if (field_.key(sym, mods, state.now)) at_ = -1;
        if (field_.text.size() > kMost) field_ = was;
    }
    fire("touched");
}

CardWords AgentCard::words() const {
    CardWords w;
    if (!told_) {
        addSentence(w.what, spec_.title);
        addSentence(w.what, spec_.text);
        addSentence(w.what, spec_.note);
    }
    const size_t n = spec_.choices.size();
    if (at_ >= 0 && size_t(at_) < n) w.at = spec_.choices[size_t(at_)] + ", " + std::to_string(at_ + 1) + " of " + std::to_string(n);
    else if (spec_.kind != AgentCardSpec::Hand) w.at = "Your answer, text field";
    if (n) addSentence(w.once, std::to_string(n) + (n == 1 ? " answer" : " answers") + " to choose from with the arrow keys");
    addSentence(w.once, spec_.kind == AgentCardSpec::Hand ? "Enter: go on" : "Enter: send");
    addSentence(w.once, "Escape: close");
    return w;
}

}  // namespace stillwater::ui
