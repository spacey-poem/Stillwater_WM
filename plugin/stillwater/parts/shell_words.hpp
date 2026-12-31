// What the screen reader says of the interface's own surfaces, which are on no accessibility bus: the command palette and the window
// switcher (Alt+Tab). Words only; who says them and when is glue/speech_glue.cpp.
#pragma once

#include "ui/kit/access.hpp"

#include <cstdint>
#include <string>

namespace stillwater::svc {
class PaletteController;
class PaletteModel;
}  // namespace stillwater::svc

namespace stillwater::ui {
struct CardWords;
}

namespace stillwater::iface {

// The palette, one look after the other: only what is new of it is said.
class PaletteWords {
public:
    // "": nothing new. The first look since end() says that it opened.
    std::string look(const svc::PaletteController &c, const svc::PaletteModel &m);
    void end() { *this = {}; }

private:
    bool open_ = false;
    std::string at_, level_, calc_, text_;
    size_t rows_ = 0;
};

// A popout the keyboard is in: "Control. Sound, 45%, on". Said again only for another control, or what changed of this one.
class PopoutWords {
public:
    // `title` is its page's; `intro` what stands there before the first control.
    std::string look(const std::string &title, const std::string &intro, const ui::kit::AccessNode &n);
    void end() { *this = {}; }

private:
    std::string title_, key_, words_, state_;
};
// The card that has the keyboard: a password asked for, a question. Its error before its field, and a field once.
class CardTeller {
public:
    std::string look(uint64_t card, const ui::CardWords &w);
    void end() { *this = {}; }

private:
    uint64_t card_ = 0;
    std::string what_, at_, note_;
    uint32_t again_ = 0;
};

// "Do not disturb, on", "Volume, 45 percent".
std::string controlWords(const ui::kit::Access &a);

// "Inbox, Firefox, workspace 2, 1 of 4": `app` left out where the title says it.
std::string switcherWords(const std::string &title, const std::string &app, const std::string &where, int index, int count);

}  // namespace stillwater::iface
