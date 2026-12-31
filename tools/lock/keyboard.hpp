// The lock's own keyboard on the screen: for a password the keys of the desktop's (shell_ui/prompts/osk_keys.*), along the
// screen's short edge (an upright screen: the bottom or the top; a wide one: the right side or the left, turned); for a PIN a number pad there,
// upright. It comes when the field is touched (main.cpp). Drawn here and in this process only: what is typed on it is told to no
// other program, neither the interface nor stillwater-lock-view.
//
// No key looks pressed: whoever films the screen or gets at a picture of it learns nothing. With the setting for people who need to
// see or hear it (input.conf `osk_secret`) keys do, and the screen reader names them. With the reader on a finger looks for a key and
// types it once it lifts.
#pragma once

#include "art.hpp"
#include "shell_ui/prompts/osk_keys.hpp"

#include <functional>
#include <map>
#include <string>

namespace lock {

class Keyboard {
public:
    struct Hooks {
        std::function<void(uint32_t code, bool down)> key;  // evdev, the letters'
        std::function<void(char c)> digit;                  // the pad's: digits are Shift's on some layouts
        std::function<void()> password;                     // the pad's way to the password
        std::function<void()> hide;
        std::function<void(const std::string &)> say;
    };
    struct Look {
        bool pad = false, left = false, top = false;
        bool shows = false;   // pressed keys look it, and the reader names them
        bool speaks = false;  // the screen reader is on
        int w = 0, h = 0;     // the whole screen, logical px
        bool operator==(const Look &) const = default;
    };
    struct Area { int x, y, w, h; };
    enum Phase { Down, Moved, Up, Cancel };

    explicit Keyboard(Hooks hooks) : hooks_(std::move(hooks)) {}
    ~Keyboard() { themed(); }
    Keyboard(const Keyboard &) = delete;
    Keyboard &operator=(const Keyboard &) = delete;

    void set(const Look &l);
    void faces(std::string_view text) { keys_.faces(text); }
    void themed();  // other colours or another font: its texts are made again
    Area area() const;                                    // where it is
    static Area left(const Look &l);                      // what it leaves of the screen
    void finger(int id, Phase phase, float x, float y);
    bool has(int id) const { return fingers_.count(id); }
    void off();  // it goes: nothing stays pressed
    void draw(cairo_t *cr);
    std::string describe() const;  // where each key is: tests

private:
    enum class Edge { Bottom, Top, Right, Left };
    static bool level(Edge e) { return e == Edge::Bottom || e == Edge::Top; }
    static Edge edge(const Look &l);
    static int depth(const Look &l);
    int count() const;
    void box(int i, float &x, float &y, float &w, float &h) const;  // upright, in its own px
    int at(float x, float y, bool nearest) const;
    void press(int id, int i);
    void lift(int id, int i, bool cancelled);
    std::string name(int i) const;
    void label(cairo_t *cr, const std::string &text, float cx, float cy, float px, int weight, Rgb c, float a, float widest);

    Hooks hooks_;
    Look look_;
    stillwater::ui::osk::Keys keys_;
    std::map<int, int> fingers_;  // the key each is on, -1: off them
    struct Text { cairo_surface_t *img; int w, h; };
    std::map<std::string, Text> texts_;
};

}  // namespace lock
