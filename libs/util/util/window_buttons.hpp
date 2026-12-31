// Where a window's buttons are: which of minimize, maximize and close stand at the titlebar's left end and which at its
// right, each side from left to right. Ours is a line in TelemetryService.conf, [WindowButtons] layout="close:minimize,maximize"
// (Settings > Appearance > Windows; Theme::windowButtons has it, so every titlebar follows it live). GNOME's and KDE's
// settings say the same in their own words; settingsd (svc/window_buttons.cpp) keeps the three in step.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::winbuttons {

enum class Button { Minimize, Maximize, Close };

struct Layout {
    std::vector<Button> left, right{Button::Minimize, Button::Maximize, Button::Close};
    bool operator==(const Layout &) const = default;
    bool has(Button b) const;
    // Taken from where it is and put before `index` of a side (counted without it).
    void place(Button b, bool onLeft, size_t index);
    void remove(Button b);
    // Everything on one side, in that side's usual order: close outermost.
    void toSide(bool onLeft);
    // On `b`'s usual side again: beside the others.
    void add(Button b);
};

// Always with a close button, no button twice; quotes round it and spaces in it are nothing.
Layout parse(std::string_view line);  // ours: "left:right", names with commas between
std::string text(const Layout &l);

// org.gnome.desktop.wm.preferences button-layout ("appmenu:minimize,maximize,close"). What isn't one of the three (menu,
// appmenu, icon, spacer) is passed over, and stays where it was in `was` when written.
Layout fromGnome(std::string_view value);
std::string toGnome(const Layout &l, std::string_view was);
// As GNOME ships it: a close button and nothing else, which says nothing about where somebody wants theirs.
bool gnomeStock(std::string_view value);

// kwinrc [org.kde.kdecoration2] ButtonsOnLeft / ButtonsOnRight: a letter a button (X close, I minimize, A maximize; M menu,
// S on all desktops, H help, F keep above, B keep below, L shade, N the app's menu, _ a space). The same goes for the others.
Layout fromKde(std::string_view left, std::string_view right);
struct Kde {
    std::string left, right;
    bool operator==(const Kde &) const = default;
};
Kde toKde(const Layout &l, const Kde &was);
inline Kde kdeStock() { return {"MS", "HIAX"}; }

}  // namespace stillwater::winbuttons
