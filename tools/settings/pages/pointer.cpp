// Input > Mouse & touchpad: the Qt Settings' PointerPage. The values live
// in the core (plugin: input.conf, applied to libinput devices); this page
// reads them with GET_INPUT and sends SET_INPUT as a slider moves or a
// switch flips (pointer_prefs.hpp), so changes apply right away.
#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace settings {
using namespace kit;

namespace {

std::string speedText(float v) {
    const int pct = int(std::lround(v * 100.f));
    return pct == 0 ? "Default" : (pct > 0 ? "+" : "") + std::to_string(pct);
}
std::string factorText(float v) {
    if (std::fabs(v - 1.f) < 0.001f) return "Default";
    char b[16];
    std::snprintf(b, sizeof b, "%.2f", v);
    std::string s = b;
    if (s.back() == '0') s.pop_back();
    return s + "×";
}
bool isSpeed(const std::string &k) { return k == "mouse_speed" || k == "touchpad_speed"; }

void divider(Ui &ui, float x, float y, float w) { fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f)); }

constexpr float kSliderH = 102.f, kSwitchRowH = 64.f;

}  // namespace

double App::pointerPref(const std::string &k) const {
    if (auto it = pointerPrefs_.find(k); it != pointerPrefs_.end()) return it->second;
    if (auto it = keyboardDefaults().find(k); it != keyboardDefaults().end()) return it->second;
    return inputDefaults().at(k);
}

SliderRange App::pointerSliderRange(const std::string &k) const {
    const float v = float(pointerPref(k));
    return isSpeed(k) ? SliderRange{-1.f, 1.f, 0.05f, v} : SliderRange{0.25f, 3.f, 0.25f, v};
}

void App::setPointerPref(const std::string &k, double v) {
    if (auto it = pointerPrefs_.find(k); it != pointerPrefs_.end() && std::fabs(it->second - v) < 1e-6) return;
    pointerPrefs_[k] = v;
    if (!sendInputPref(k, v)) notify({Notice::Error, "The compositor didn't take the change (myshell-wm.sock)"});
}

void App::pointer(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const float pad = 16.f;

    auto slider = [&](const std::string &key, const std::string &title, const std::string &sub, const std::string &icon) {
        const auto r = pointerSliderRange(key);
        const bool speed = isSpeed(key);
        const std::string value = speed ? speedText(r.value) : factorText(r.value);
        const PillSpec vp{.text = value, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp), rightX = x + w - pad - vw;
        rect(ui_, {rightX, y + 12, vw, 24}, 12, P.secondaryContainer);
        label(ui_, value, {rightX, y + 12, vw, 24}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
        glyph(ui_, icon, x + pad + 10, y + 22, 20, P.primary);
        const float tl = x + pad + 28, tw = std::max(80.f, rightX - tl - 8);
        label(ui_, title, {tl, y + 12, tw, 22}, type::titleSmall, P.colorOnSurface);
        label(ui_, sub, {tl, y + 32, tw, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        seekBar(ui_, "ptr/slider/" + key, {x + pad, y + 52, std::max(120.f, w - 2 * pad), 26}, {
            .range = r,
            .scaleStep = speed ? 0.5f : 0.75f,
            .scaleShown = true,
            .scaleAlways = true,
            .scaleText = speed ? std::function<std::string(float)>(speedText) : std::function<std::string(float)>(factorText),
        });
        y += kSliderH;
    };
    auto toggle = [&](const std::string &key, const std::string &title, const std::string &sub, const std::string &icon) {
        listRow(ui_, "ptr/sw/" + key, {x + 4, y + 4, w - 8, kSwitchRowH - 8},
                {.icon = icon, .text = title, .supportingText = sub, .zoomHover = true, .trailingWidth = kSwitchW + 8, .flags = kClick});
        toggleSwitch(ui_, "ptr/sw/" + key + "/sw", x + w - 16 - kSwitchW, y + (kSwitchRowH - kSwitchH) / 2, pointerPref(key) != 0, true, false);
        y += kSwitchRowH;
    };

    if (!pointerReached_) {
        card({x, y, w, 64});
        row("ptr/offline", "Showing the defaults", "The compositor didn't answer GET_INPUT; changes may not apply.", "info", x, y, w);
        y += 24;
    }

    const float inner = w - 2 * pad;
    const int btnDebounceMs = int(pointerPref("mouse_debounce_ms"));
    const int wheelDebounceMs = int(pointerPref("wheel_debounce_ms"));
    std::vector<std::pair<std::string, ChipSpec>> btnChips, wheelChips;
    for (const auto &[ms, text] : std::vector<std::pair<int, const char *>>{{0, "Off"}, {10, "10 ms"}, {20, "20 ms"}, {30, "30 ms"}, {50, "50 ms"}})
        btnChips.push_back({std::to_string(ms), {.text = text, .checkable = true, .selected = btnDebounceMs == ms}});
    for (const auto &[ms, text] : std::vector<std::pair<int, const char *>>{{0, "Off"}, {20, "20 ms"}, {40, "40 ms"}, {60, "60 ms"}, {80, "80 ms"}, {100, "100 ms"}})
        wheelChips.push_back({std::to_string(ms), {.text = text, .checkable = true, .selected = wheelDebounceMs == ms}});
    const float btnDebH = 52 + chipRows(ui_, "", btnChips, 0, 0, inner, false) + 8;
    const float wheelDebH = 52 + chipRows(ui_, "", wheelChips, 0, 0, inner, false) + 8;

    section("pointer", "Mouse", x, y, w);
    card({x, y, w, 2 * kSliderH + 2 * kSwitchRowH + btnDebH + wheelDebH + 5});
    slider("mouse_speed", "Pointer speed", "How far the pointer travels for a given mouse movement", "speed");
    divider(ui_, x, y, w); y += 1;
    toggle("mouse_accel", "Pointer acceleration", "Quick movements carry the pointer further; off moves it in step with the mouse", "trending_up");
    divider(ui_, x, y, w); y += 1;
    slider("mouse_scroll", "Scroll speed", "How far one notch of the wheel scrolls", "mouse");
    divider(ui_, x, y, w); y += 1;
    toggle("mouse_natural", "Natural scrolling", "Content moves the way the wheel turns, as on a touchscreen", "swap_vert");
    divider(ui_, x, y, w); y += 1;
    label(ui_, "Button debounce", {x + pad, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
    label(ui_, "Ignore a click right after release to filter switch bounce", {x + pad, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
    chipRows(ui_, "ptr/btn_debounce/", btnChips, x + pad, y + 52, inner, true);
    y += btnDebH;
    divider(ui_, x, y, w); y += 1;
    label(ui_, "Wheel debounce", {x + pad, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
    label(ui_, "Ignore quick opposite-direction wheel ticks from encoder bounce", {x + pad, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
    chipRows(ui_, "ptr/wheel_debounce/", wheelChips, x + pad, y + 52, inner, true);
    y += wheelDebH;
    y += 16;

    section("touchpad", "Touchpad", x, y, w);
    card({x, y, w, 3 * kSliderH + 2 * kSwitchRowH + 4});
    slider("touchpad_speed", "Pointer speed", "How far the pointer travels for a given finger movement", "speed");
    divider(ui_, x, y, w); y += 1;
    toggle("tap_to_click", "Tap to click", "One finger clicks, two right-click, three middle-click", "touch_app");
    divider(ui_, x, y, w); y += 1;
    slider("touchpad_scroll", "Two-finger scroll speed", "How far content scrolls for a two-finger swipe", "swipe_vertical");
    divider(ui_, x, y, w); y += 1;
    slider("touchpad_swipe", "Three-finger swipe speed", "How far a three-finger swipe moves between workspaces", "view_day");
    divider(ui_, x, y, w); y += 1;
    toggle("touchpad_natural", "Natural scrolling", "Content follows your fingers, as on a touchscreen", "swap_vert");
    y += 16;

    const PillSpec reset{.text = "Reset to defaults", .icon = "restart_alt", .variant = PillVariant::Tonal, .zoomHover = true};
    pillButton(ui_, "ptr/reset", x + w - pillWidth(ui_, reset), y, reset);
    y += 48;
}

bool App::pointerEvent(const Event &e) {
    std::string tail;
    if (e.under("ptr/sw/", &tail)) {
        if (tail.size() > 3 && tail.compare(tail.size() - 3, 3, "/sw") == 0) tail.resize(tail.size() - 3);
        if (!inputDefaults().count(tail)) return false;
        setPointerPref(tail, pointerPref(tail) != 0 ? 0 : 1);
    } else if (e.under("ptr/slider/", &tail)) {
        // A click on a scale tick: "<key>/tick/<value>".
        const size_t tk = tail.find("/tick/");
        if (tk == std::string::npos) return true;
        char *end = nullptr;
        const float v = std::strtof(tail.substr(tk + 6).c_str(), &end);
        if (end && *end == '\0' && inputDefaults().count(tail.substr(0, tk))) setPointerPref(tail.substr(0, tk), v);
    } else if (e.under("ptr/btn_debounce/", &tail)) {
        const int ms = std::atoi(tail.c_str());
        if (ms >= 0 && ms <= 200) setPointerPref("mouse_debounce_ms", ms);
    } else if (e.under("ptr/wheel_debounce/", &tail)) {
        const int ms = std::atoi(tail.c_str());
        if (ms >= 0 && ms <= 500) setPointerPref("wheel_debounce_ms", ms);
    } else if (e.is("ptr/reset")) {
        for (const auto &[k, v] : inputDefaults()) setPointerPref(k, v);
    } else return false;
    dirty_ = true;
    return true;
}

// Press and Drag: the value follows (and is sent: the Qt page applies it live too).
void App::dragPointerSlider(const std::string &key, const Event &e) {
    if (!inputDefaults().count(key)) return;
    pointerDragKey_ = key;
    const auto r = pointerSliderRange(key);
    float v = sliderValue(e, r);
    v = std::clamp(std::round(v / r.step) * r.step, r.from, r.to);
    setPointerPref(key, v);
    dirty_ = true;
}

void App::refreshPointerPrefs() {
    if (!pointerDragKey_.empty()) return;
    auto got = fetchInputPrefs();
    const bool reached = !got.empty();
    if (reached) {
        for (const auto &[k, v] : inputDefaults()) got.try_emplace(k, v);
        for (const auto &[k, v] : keyboardDefaults()) got.try_emplace(k, v);
        if (got != pointerPrefs_) { pointerPrefs_ = std::move(got); dirty_ = true; }
    }
    if (reached != pointerReached_) { pointerReached_ = reached; dirty_ = true; }
    if (page_ && page_->id == "keys")
        if (auto g = fetchGameKeys(); g != gameKeys_) { gameKeys_ = std::move(g); dirty_ = true; }
}

}  // namespace settings
