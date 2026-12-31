// The rules of the web agent (glue/web_agent_glue.cpp has the session): what a page shows as things with a name each,
// what the program may ask for, and what the person is asked first. No core, no drawing: tested by web_agent_test.
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::iface::webagent {

struct Box {
    int x = 0, y = 0, w = 0, h = 0;
    int cx() const { return x + w / 2; }
    int cy() const { return y + h / 2; }
    bool holds(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

// One line of text, button, empty field or icon as the look job (crates/capture/src/look.rs) saw it. `at`: the picture's px.
struct Item {
    enum Kind { Line, Button, Field, Icon };
    int id = 0;  // "t12": never another thing's in one session
    Kind kind = Line;
    Box at;
    int confidence = 0;
    std::string words;     // an icon's: what its tooltip said, once it was pointed at
    bool pointed = false;  // it was
    std::string shape;     // what it looks like: "three lines", "cross"...
};

struct Change {
    int scrolled = 0;  // how far the page moved up, picture px
    std::vector<int> fresh;
    std::vector<Item> gone;
    std::vector<Box> parts;  // places that look different
    bool any() const { return scrolled || !fresh.empty() || !gone.empty() || !parts.empty(); }
};

// What the program was told last.
class Page {
public:
    // The job's answer: `text` its rows, `rows` and `dy` from its line. False: it makes no sense, nothing is changed.
    bool take(std::string_view text, int rows, int dy, int w, int h, Change &out);
    const Item *find(int id) const;
    const Item *at(int x, int y) const;
    const std::vector<Item> &items() const { return items_; }
    // The rows as they came, for the next job.
    const std::string &text() const { return text_; }
    // It asks for a password or a card's number.
    bool secrets() const;
    void clear();
    // The picture begins elsewhere now (a menu that reaches out of the window opened or closed) and is w x h: everything `dx`, `dy` on.
    void shift(int dx, int dy, int w, int h);
    // `id`, an icon, was pointed at, and `fresh` came up: the few words close by are its name.
    void pointed(int id, const std::vector<int> &fresh, double scale);

private:
    std::vector<Item> items_;
    std::vector<int> rows_;  // per row of text_: its item's id (0: none)
    std::string text_;
    int next_ = 1;
};

struct Act {
    enum What { Look, Read, Picture, Hover, Click, Type, Key, Scroll, Wait, Windows, Switch, Launch, Close };
    What what = Look;
    int id = 0;              // of an item, 0: none
    std::optional<Box> box;  // logical px of the window; a point has no size
    std::string text;        // Type; Launch: the app's name
    std::string url;         // Launch, a browser: where it begins
    int win = 0;             // Switch, Close: of the list of windows
    uint32_t key = 0, mods = 0;
    double pages = 0;  // Scroll: of the window's height, down
    int ms = 0;        // Wait
    bool moves() const { return what >= Windows; }  // about which window, not about what is in this one
    bool see = false;  // the answer comes with a picture of the window, if it may have one
};
// `json`: {"act":"click","id":"t4"} and so on (docs/web-agent.md). Nothing: `why` says.
std::optional<Act> parse(std::string_view json, std::string &why);

// In an app of the person's own, signed in as them: what its hands did last, for what Enter would do now.
struct Hands {
    bool clicked = false;  // something was clicked before it types
    bool search = false;   // that was a search field
    bool tab = false;      // the focus went on by Tab: nobody knows to what
    std::string typed;
    void did(const Act &a, const Item *on);
};

// A window title without the count that comes and goes: "(3) Inbox".
std::string sameTitle(std::string_view title);
// Tabs in a browser window of the person's, which nobody tells it about: a link it clicked may have opened one. It shows by the title: the page
// became another one, and going back does nothing, as a tab of its own has nowhere to go back to. Only such a tab may it close.
struct Tabs {
    std::vector<std::string> before;  // the page's title each time a click of its led to another
    std::set<std::string> had;        // all it was shown
    bool stuck = false;               // it went back, and nothing happened
    void seen(const std::string &title);
    void clicked(const std::string &was, const std::string &now);
    void back(const std::string &was, const std::string &now, bool moved);
    bool own() const { return stuck && !before.empty(); }  // the tab in front opened from its click
    // A page that came by itself: a title it never had, and nothing it did leads there. A link the person followed in another app opens here too.
    bool strange(const std::string &now) const { return !had.empty() && !had.count(sameTitle(now)); }
    bool closed(const std::string &now);                   // it closed it: whether what is in front now is a page it had
};
// A window for what the person wants kept nowhere: Incognito, InPrivate, a guest's.
bool privateTitle(std::string_view title);  // (Chrome's Incognito windows say nothing of it)

// The person is asked first: "" or what it is about. Not a guard against a page that lies about its buttons, which nothing on
// a screen could be, but against a helper that goes on too far.
// `own`: in an app that is signed in as the person, where more is worth asking about.
// Whether `on` is the button that closes the window (`w` x `h`, the picture's px): a cross in one of its upper corners.
bool closes(const Item &on, const Box &window, double scale);

inline constexpr const char *kNameless = "press an icon without a name";
inline constexpr uint32_t kCloseTab = 0x77;  // Key with MS_MOD_CTRL: Tabs says when
std::string risky(const Act &a, const Page &page, const Item *on, const Hands *own = nullptr);

// What it does now, for the person: "Clicking \"Videos\"". Said by us, from the act; never the model's words.
std::string doing(const Act &a, const Item *on);

// Which apps it may be given: a browser of Chrome's family (started at an address, in a window without an address bar), any other
// app, or no: terminals, file managers, settings, password managers, other browsers, and what is Stillwater's own.
enum class Fit { No, Browser, App };
Fit fitOf(std::string_view desktopId, std::string_view name, std::string_view categories, std::string_view type, bool terminal);
// The app a model means by `text`, by its name or part of it: its place in `apps` (a name and what else it goes by, each). -1: `why` says, with the names close to it.
struct Named {
    std::string name, also;
};
int appNamed(const std::vector<Named> &apps, std::string_view text, std::string &why);
// The app id of the window a Chrome opens for `--app=url`: "chrome-www.youtube.com__watch-Default".
bool windowOf(std::string_view appId, std::string_view url);
bool googleChrome(std::string_view desktopId);  // that one, not another of its family

// An address on the internet, encrypted: where a signed-in browser may be started. Not this machine, not the network it is in.
bool publicUrl(std::string_view url);

// A page address the browser may start on: http(s), a plain host name, nothing a shell or a card could be fooled with.
bool startUrl(std::string_view url);

// One line of plain text for a card: no control or direction characters, `most` bytes at most.
std::string plainLine(std::string_view s, size_t most);

// The key of the character at `i` of UTF-8 text, and on to the next.
uint32_t nextKeysym(const std::string &s, size_t &i);

// The items as somebody reads them aloud: top to bottom, a paragraph a line (docs/speech.md).
std::string aloud(const std::vector<Item> &items);

// What it says to the person: a question, something only they can do in the window, or what came of the task.
struct Say {
    enum Kind { Ask, Hand, Done } kind = Ask;
    bool ok = true;  // Done: it got there
    std::string text;
    std::vector<std::string> choices;
};
// `request` as one of them, or why not. Never a question for a secret: those the person types into the window themselves.
std::optional<Say> parseSay(const std::string &request, std::string &why);

inline constexpr int kMaxAsked = 8;
inline constexpr int kMaxActs = 400;  // the model has 40 turns; one of them may be a dozen scrolls
inline constexpr uint64_t kMaxMs = 15 * 60 * 1000;
inline constexpr size_t kMaxType = 200;

}  // namespace stillwater::iface::webagent
