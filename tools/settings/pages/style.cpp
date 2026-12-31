// Settings > Appearance > Theme > Style: which style the controls are drawn in (docs/styles.md), each shown by controls that can be tried.
#include "ui/kit/window_chrome.hpp"
#include "app.hpp"
#include "util/qsettings_ini.hpp"
#include <algorithm>
#include <tuple>

namespace settings {
using namespace kit;
namespace st = stillwater::ui::style;
namespace winbtn = stillwater::winbuttons;

// Looks at the files again; true if anything is another than before.
bool App::styleRefresh() {
    std::string now = stillwater::qs::textValue(stillwater::qs::shellConfPath(), "Style", "name");
    if (now.empty()) now = st::kBuiltin;
    auto found = st::all();
    std::erase_if(found, [](const st::Found &f) { return f.packaged; });  // (the copies: here as their packages have them)
    pkgRefresh(false);
    for (const auto &p : pkgs_) {
        if (!p.error.empty() || !pkgEnabled_.enabled(p.manifest.id)) continue;
        for (const auto &d : p.manifest.styles) {
            st::Found f{st::packageId(p.manifest.id, d.id), d.title, d.description, {}, false, true, {}, nullptr};
            if (const std::string text = stillwater::plugins::styleText(p.dir, d, f.why); !text.empty()) f.style = st::parse(text, &f.why);
            if (f.style) f.name = f.style->name, f.description = f.style->description;
            f.path = p.manifest.name;
            found.push_back(std::move(f));
        }
    }
    const auto same = [](const StyleShown &a, const st::Found &b) {
        const auto &f = a.found;
        return f.id == b.id && f.why == b.why && !f.style == !b.style && (!f.style || *f.style == *b.style);
    };
    if (stylesRead_ && now == styleNow_ && std::equal(styles_.begin(), styles_.end(), found.begin(), found.end(), same)) return false;
    stylesRead_ = true, styleNow_ = std::move(now), stylesOf_.reset();
    styles_.clear();
    for (auto &f : found) styles_.push_back({std::move(f), {}});
    return true;
}

// Controls in that style, as many as there is room for. Pressing one only tries it.
void App::styleSamples(const std::string &id, const stillwater::ui::Theme &theme, float x, float cy, float right) {
    const Ui::Styled in(ui_, theme);
    StyleTry &t = styleTry_[id];
    const std::string at = "appear/style/try/" + id + "/";
    const auto put = [&](float w, auto &&draw) {
        if (x + w <= right) draw(x);
        x += w + 12.f;
    };
    // A window's own buttons, on its bar.
    const auto places = kit::windowButtonPlaces(ui_.style());
    put(2 * places.step + places.w + 20, [&](float px) {
        const float bw = 2 * places.step + places.w + 20;
        rect(ui_, {px, cy - 20, bw, 40}, 10, barMaterial(ui_, true, 1), 1, barSeam(ui_, .6f));
        const bool near = ui_.hit(at + "window", {px, cy - 20, bw, 40}, 10);
        float mid = px + 10 + places.w / 2;
        for (const auto b : {winbtn::Button::Close, winbtn::Button::Minimize, winbtn::Button::Maximize}) {
            windowButton(ui_, b, mid, cy, false, true, !ui_.style().buttons.marksOnHover || near ? 1.f : 0.f, 0);
            mid += places.step;
        }
    });
    for (const auto &[key, text, v] : {std::tuple{"filled", "Save", PillVariant::Filled}, {"tonal", "Open", PillVariant::Tonal}, {"outlined", "More", PillVariant::Outlined}}) {
        const PillSpec p{.text = text, .variant = v, .compact = true, .zoomHover = true};
        put(pillWidth(ui_, p), [&](float px) { pillButton(ui_, at + key, px, cy - pillHeight(p) / 2, p); });
    }
    put(36, [&](float px) {
        iconButton(ui_, at + "icon", px, cy - 18, {.icon = "favorite", .variant = Variant::Tonal, .checkable = true, .checked = t.icon, .size = 36, .zoomHover = true, .tip = "Favourite"});
    });
    const std::vector<Segment> two = {{"a", "Day", "", ""}, {"b", "Week", "", ""}};
    put(segmentedWidth(ui_, two, 12.f), [&](float px) { segmented(ui_, at + "seg", px, cy - 18, two, t.week ? "b" : "a", true, 12.f); });
    put(kSwitchW, [&](float px) { toggleSwitch(ui_, at + "switch", px, cy - kSwitchH / 2, t.on); });
    const ChipSpec c{.text = "Photos", .checkable = true, .selected = t.chip};
    put(chipWidth(ui_, c), [&](float px) { chip(ui_, at + "chip", px, cy - 16, c); });
}

void App::styleCard(float x, float &y, float w) {
    const auto &p = ui_.pal();
    if (!stylesRead_) styleRefresh();
    if (!stylesOf_ || !(*stylesOf_ == theme_)) {
        stylesOf_ = theme_;
        for (auto &s : styles_) s.theme = theme_, s.theme.style = s.found.style;
    }
    section("style", "Style", x, y, w);
    label(ui_, "How buttons and switches look and answer the pointer, in the shell and in every app. Try them here.", {x + 4, y - 6, w - 8, 22}, type::bodyMedium,
          p.colorOnSurfaceVariant);
    y += 24;
    const bool gone = std::none_of(styles_.begin(), styles_.end(), [&](const StyleShown &s) { return s.found.id == styleNow_ && s.found.style; });
    constexpr float kHead = 64, kRow = 124;
    float h = 0;
    for (const auto &s : styles_) h += s.found.style ? kRow : kHead + 4;
    card({x, y, w, h});
    bool first = true;
    for (const auto &[f, theme] : styles_) {
        if (!first) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(p.outlineVariant, 0.6f));
        first = false;
        const bool inUse = f.id == styleNow_ || (gone && f.id == st::kBuiltin);
        const PillSpec pill{.text = inUse ? "In use" : "Use", .variant = inUse ? PillVariant::Tonal : PillVariant::Filled, .compact = true, .enabled = !inUse && !readOnly_ && f.style != nullptr};
        const float pw = pillWidth(ui_, pill);
        const std::string about = !f.style ? "Can't be used: " + f.why : f.packaged ? "From " + f.path + (f.description.empty() ? "" : " \u00b7 " + f.description) : f.own ? f.description.empty() ? "Your own" : "Your own \u00b7 " + f.description : f.description;
        const Box slot = listRow(ui_, "appear/style/row/" + f.id, {x + 4, y + 4, w - 8, kHead - 4}, {.text = f.name, .supportingText = about, .trailingWidth = pw, .flags = kNoHover});
        if (f.style) pillButton(ui_, "appear/style/use/" + f.id, slot.right() - pw, slot.cy() - pillHeight(pill) / 2, pill);
        if (f.style) styleSamples(f.id, theme, x + 16, y + kHead + 24, x + w - 16);
        y += f.style ? kRow : kHead + 4;
    }
    y += 8;
    for (const char *line : {"Your own: a file in ~/.local/share/stillwater/styles, checked and shown here as you save it.",
                             "Password and permission cards and the lock screen keep the built-in look."}) {
        label(ui_, line, {x + 4, y, w - 8, 18}, type::bodySmall, p.colorOnSurfaceVariant);
        y += 18;
    }
    y += 16;
}

bool App::styleEvent(const Event &e) {
    std::string tail;
    if (e.under("appear/style/use/", &tail)) {
        if (readOnly_) return true;
        if (st::isPackageId(tail)) styleAsk(tail);
        else if (!st::choose(tail)) notify({Notice::Error, "Could not save TelemetryService.conf"});
        styleRefresh(), nextTheme_ = 0;  // here at once; the others see the file change
    } else if (e.under("appear/style/try/", &tail)) {
        const size_t cut = tail.find('/');
        if (cut == std::string::npos) return true;
        StyleTry &t = styleTry_[tail.substr(0, cut)];
        const std::string what = tail.substr(cut + 1);
        if (what == "icon") t.icon = !t.icon;
        else if (what == "switch") t.on = !t.on;
        else if (what == "chip") t.chip = !t.chip;
        else if (what.rfind("seg/", 0) == 0) t.week = what == "seg/b";
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

}  // namespace settings
