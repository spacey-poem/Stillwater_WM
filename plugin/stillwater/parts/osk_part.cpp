#include "parts/osk_part.hpp"

#ifdef MYSHELL_HAVE_SKIA

namespace stillwater::iface {

namespace {
constexpr uint32_t kLeavesMs = 250;  // from one field to the next it stays
}

void OskPart::set(bool open) {
    if (leaves_) host_.timerCancel(leaves_), leaves_ = 0;
    for_ = For::None;
    if (open == open_) return;
    open_ = open;
    if (ui_) open ? ui_->open() : ui_->close();
    needs_.changed();
}

void OskPart::emojiToggle() {
    if (leaves_) host_.timerCancel(leaves_), leaves_ = 0;
    if (open_ && ui_ && ui_->emojiMode()) {
        if (ui_->mode() == ui::OnScreenKeyboard::Mode::EmojiOnly) set(false);
        else ui_->exitEmoji();
        return;
    }
    if (!open_) {
        for_ = For::None;
        open_ = true;
        if (ui_) ui_->openEmoji(true);
        else pendingEmojiOnly_ = true;
        needs_.changed();
        return;
    }
    // Already open: flip into emoji mode preserving docked/floating layout.
    if (ui_) ui_->openEmoji(false, false);
}

void OskPart::field(For what, bool pressed) {
    if (pressed && what != For::None && host_.canInset()) {
        if (!open_) set(true), for_ = what;
        else if (for_ != For::None) for_ = what;
    }
    // Standalone emoji picker never auto-dismisses when focus shifts.
    if (open_ && ui_ && ui_->mode() == ui::OnScreenKeyboard::Mode::EmojiOnly) {
        if (leaves_) host_.timerCancel(leaves_), leaves_ = 0;
        return;
    }
    // The shell's field gone, the app's under it wasn't what it came for.
    const bool there = what != For::None && (for_ == For::App || what == For::Shell);
    if (!open_ || for_ == For::None || there) {
        if (leaves_) host_.timerCancel(leaves_), leaves_ = 0;
    } else if (!leaves_) {
        leaves_ = host_.timerStart(kLeavesMs, false);
    }
}

bool OskPart::timer(ms_handle t) {
    if (t && t == leaves_) return leaves_ = 0, set(false), true;
    return (menu_ && menu_->timer(t)) || (ui_ && ui_->timer(t));
}

void OskPart::setMood(const ui::OnScreenKeyboard::Mood &m) {
    mood_ = m;
    if (ui_) ui_->setMood(m);
}

std::string OskPart::describe() const {
    std::string s = ui_ ? ui_->describe() : open_ ? "to open" : "closed";
    if (open_ && for_ != For::None) s.insert(std::min(s.find('\n'), s.size()), for_ == For::App ? " for-app" : " for-shell");
    return s;
}

void OskPart::sync(ui::Gpu &gpu, const ui::OskConfig &cfg, const ms_rect &place) {
    if (cfg.screenWidth <= 0 || !host_.canInset()) return;
    if (!open_ && !ui_) {
        if (first_) host_.screenInset(0, 0, 0, 0);
        first_ = false;
        return;
    }
    if (!ui_) {
        ui_ = std::make_unique<ui::OnScreenKeyboard>(host_, gpu, ui::OnScreenKeyboard::Hooks{
            [this](uint32_t code, bool down) { host_.remoteInput(MS_REMOTE_OWN_KEY, code, down); },
            [this](const std::string &text) { return needs_.commitText ? needs_.commitText(text) : false; },
            [this] { set(false); },
            [this](const ms_rect &r) { needs_.placed(r); },
            [this](const std::string &s) { needs_.say(s); },
        });
        ui_->setMood(mood_);
        said_ = false;
    }
    if (!said_) ui_->faces(faces_), said_ = true;
    ui_->setPlace(place);
    ui_->update(cfg);
    if (open_ && !ui_->isOpen()) {
        if (first_) host_.remoteInput(MS_REMOTE_RELEASE_ALL);  // (an interface that ended with a finger on a key)
        if (for_ == For::None && pendingEmojiOnly_) ui_->openEmoji(true, !first_), pendingEmojiOnly_ = false;
        else ui_->open(!first_);
    }
    first_ = false;
}

void OskPart::menu(const ui::hero::Launch &from) {
    if (menu_ && host_.canInset()) menu_->toggle(from);
}

void OskPart::menuSync(ui::Gpu &gpu, const ui::ShortcutMenuConfig &cfg) {
    if (!menu_) {
        menu_ = std::make_unique<ui::ShortcutMenu>(host_, gpu);
        menu_->setHandler(needs_.picked);
    }
    menu_->update(cfg);
}

void OskPart::stop() {
    menu_.reset();
    ui_.reset();
    if (leaves_) host_.timerCancel(leaves_), leaves_ = 0;
    first_ = true;
}

bool OskPart::finger(ms_handle node, uint32_t id, uint32_t phase, double x, double y) {
    if (!ui_ || !ui_->owns(node)) return false;
    ui_->finger(id, phase, x, y);
    return true;
}

bool OskPart::pointer(double x, double y) { return ui_ && ui_->pointer(x, y); }

bool OskPart::button(double x, double y, uint32_t button, bool pressed) {
    if (!ui_ || (pressed && !ui_->owns(host_.pointerNode()))) return false;
    return ui_->button(x, y, button, pressed);
}

bool OskPart::scroll(double x, double y, double dy) { return ui_ && ui_->scroll(x, y, dy); }

bool OskPart::key(uint32_t sym, uint32_t mods) { return ui_ && ui_->key(sym, mods); }

bool OskPart::paint(ms_handle node, const ms_canvas_target &t) {
    if (menu_ && node && node == menu_->canvas()) return menu_->paint(t), true;
    if (!ui_ || !ui_->owns(node)) return false;
    ui_->paint(t);
    return true;
}

}  // namespace stillwater::iface

#endif
