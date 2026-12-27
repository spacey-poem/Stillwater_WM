// The Alt+Tab window switcher overlay, drawn by the plugin with Skia.
//
// Shows a centered glass card with a grid/row of running windows (each with
// its app icon and app name), highlighting the currently selected window and
// displaying its full title in a footer strip.
//
// Driven by policy/switcher.cpp:
//   show(items, index)   opens or updates the selection and window list
//   hide()               closes the overlay (fade out)
//   pointer(x, y)        hover highlight over tiles
//   button(btn, down)    clicking a tile invokes the select callback
#pragma once

#include "stillwater/plugin.hpp"
#include "shell_ui/base/app_icons.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct SwitcherItem {
    uint64_t id = 0;
    std::string appId;
    std::string appName;
    std::string icon;
    std::string title;
    uint32_t workspace = 0;

    bool operator==(const SwitcherItem &) const = default;
};

struct SwitcherConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;
    double scale = 1.0;
    float z = 2.0f;
    float windowRadius = 18.0f;
    bool operator==(const SwitcherConfig &) const = default;
};

class SwitcherUi {
public:
    using SelectFn = std::function<void(int index)>;

    SwitcherUi(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath);
    ~SwitcherUi();
    SwitcherUi(const SwitcherUi &) = delete;
    SwitcherUi &operator=(const SwitcherUi &) = delete;

    void setSelectHandler(SelectFn fn) { onSelect_ = std::move(fn); }

    void update(const SwitcherConfig &cfg);
    void setGlass(uint32_t material);

    void show(std::vector<SwitcherItem> items, int index);
    void hide();

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    void paint(const ms_canvas_target &t);

    bool owns(ms_handle node) const { return node && node == node_; }
    bool shown() const { return shown_; }
    ms_rect box() const;
    std::string describe() const;

private:
    void computeLayout();
    void ensureNode();
    void place(bool animate);

    const Host &host_;
    Gpu &gpu_;
    AppIcons icons_;
    SwitcherConfig cfg_;
    SelectFn onSelect_;

    ms_handle node_ = 0;
    bool shown_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;

    std::vector<SwitcherItem> items_;
    int index_ = 0;

    int cols_ = 1;
    int rows_ = 1;
    float w_ = 0, h_ = 0;
    int32_t texW_ = 0, texH_ = 0;
    bool pointerIn_ = false;

    kit::Ui ui_;
};

}  // namespace stillwater::ui
