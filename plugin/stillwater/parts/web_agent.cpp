#include "parts/web_agent.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <utility>

namespace stillwater::iface::webagent {

namespace {

constexpr int kMaxRows = 600;

std::string lower(std::string_view s) {
    std::string out(s);
    for (char &c : out) c = char(std::tolower((unsigned char)c));
    return out;
}

// `s` in words: "Buy now!" -> " buy now ".
std::string spaced(std::string_view s) {
    std::string out = " ";
    for (const char c : lower(s)) {
        const bool letter = std::isalnum((unsigned char)c) || (unsigned char)c >= 0x80;
        if (letter) out += c;
        else if (out.back() != ' ') out += ' ';
    }
    if (out.back() != ' ') out += ' ';
    return out;
}

bool says(const std::string &spacedWords, std::initializer_list<const char *> any) {
    return std::any_of(any.begin(), any.end(), [&](const char *w) { return spacedWords.find(" " + std::string(w) + " ") != std::string::npos; });
}

bool secret(std::string_view s) {
    return says(spaced(s), {"password", "passcode", "passphrase", "card number", "security code", "cvv", "cvc", "iban", "one time code"});
}

struct KeyName {
    const char *name;
    uint32_t sym, mods;
};
// All it may press: nothing that opens a menu of the browser's, pastes, or reaches a file.
constexpr KeyName kKeys[] = {
    {"enter", 0xff0d, 0},     {"escape", 0xff1b, 0}, {"tab", 0xff09, 0},        {"backspace", 0xff08, 0}, {"space", 0x20, 0},
    {"page_down", 0xff56, 0}, {"page_up", 0xff55, 0}, {"up", 0xff52, 0},        {"down", 0xff54, 0},      {"left", 0xff51, 0},
    {"right", 0xff53, 0},     {"home", 0xff50, 0},   {"end", 0xff57, 0},
    {"back", 0xff51, 1u << 2},         // Alt+Left (MS_MOD_ALT)
    {"select_all", 0x61, 1u << 1},     // Ctrl+A (MS_MOD_CTRL): to type over what a field has
    {"close_tab", kCloseTab, 1u << 1},
};

}  // namespace

std::string plainLine(std::string_view s, size_t most) {
    std::string out;
    for (size_t i = 0; i < s.size() && out.size() < most;) {
        const unsigned char c = (unsigned char)s[i];
        const size_t n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 0;
        if (!n || i + n > s.size()) {
            ++i;
            continue;
        }
        uint32_t cp = n == 1 ? c : c & (0xffu >> (n + 1));
        bool ok = true;
        for (size_t k = 1; k < n; ++k) {
            const unsigned char t = (unsigned char)s[i + k];
            ok = ok && (t & 0xc0) == 0x80;
            cp = cp << 6 | (t & 0x3f);
        }
        if (!ok) {
            ++i;
            continue;
        }
        // Control characters, and those that turn the direction or show nothing.
        const bool blank = cp < 0x20 || (cp >= 0x7f && cp < 0xa0) || cp == 0x2028 || cp == 0x2029;
        const bool hidden = (cp >= 0x200b && cp <= 0x200f) || (cp >= 0x202a && cp <= 0x202e) || (cp >= 0x2060 && cp <= 0x206f) || cp == 0xfeff || cp == 0xad ||
                            (cp >= 0xe0000 && cp <= 0xe0fff);
        if (blank) out += ' ';
        else if (!hidden && out.size() + n <= most) out.append(s.substr(i, n));
        i += n;
    }
    return out;
}

bool Page::take(std::string_view text, int rows, int dy, int w, int h, Change &out) {
    if (rows < 0 || rows > kMaxRows || std::abs(dy) > h) return false;
    std::vector<Item> now;
    std::vector<int> ids;
    std::vector<bool> kept(rows_.size(), false);
    out = {};
    out.scrolled = dy;
    std::istringstream in{std::string(text)};
    int next = next_;
    for (std::string line; std::getline(in, line);) {
        std::istringstream l(line);
        int was = -1;
        std::string kind;
        Item it;
        if (!(l >> was >> kind >> it.at.x >> it.at.y >> it.at.w >> it.at.h >> it.confidence)) return false;
        std::getline(l >> std::ws, it.words);
        it.words = plainLine(it.words, 400);
        const Box &b = it.at;
        if (b.x < 0 || b.y < 0 || b.w <= 0 || b.h <= 0 || b.x > w || b.y > h || b.w > w - b.x || b.h > h - b.y) return false;
        if (was < -1 || was >= int(rows_.size()) || int(ids.size()) >= rows) return false;
        if (kind == "changed") {
            out.parts.push_back(b);
            ids.push_back(0);
            continue;
        }
        if (kind != "line" && kind != "button" && kind != "field" && kind != "icon") return false;
        it.kind = kind == "line" ? Item::Line : kind == "button" ? Item::Button : kind == "field" ? Item::Field : Item::Icon;
        if (it.kind == Item::Icon) it.shape = std::exchange(it.words, {});
        const Item *old = was >= 0 && !kept[size_t(was)] ? find(rows_[size_t(was)]) : nullptr;
        // The same words (or a field, whatever is in it now) keep their name; anything else gets one of its own.
        if (old && old->kind == Item::Icon && it.kind == Item::Icon) {
            it = Item{old->id, Item::Icon, it.at, it.confidence, old->words, old->pointed, it.shape};
            kept[size_t(was)] = true;
        } else if (old && old->kind != Item::Icon && it.kind != Item::Icon && (old->words == it.words || (old->kind == Item::Field && it.kind == Item::Field))) {
            it.id = old->id;
            kept[size_t(was)] = true;
            if (old->words != it.words) out.fresh.push_back(it.id);
        } else {
            it.id = next++;
            out.fresh.push_back(it.id);
        }
        ids.push_back(it.id);
        now.push_back(std::move(it));
    }
    if (int(ids.size()) != rows) return false;
    for (size_t i = 0; i < rows_.size(); ++i)
        if (const Item *old = rows_[i] && !kept[i] ? find(rows_[i]) : nullptr) out.gone.push_back(*old);
    items_ = std::move(now);
    rows_ = std::move(ids);
    text_ = text;
    next_ = next;
    return true;
}

const Item *Page::find(int id) const {
    const auto it = std::find_if(items_.begin(), items_.end(), [&](const Item &i) { return i.id == id; });
    return id > 0 && it != items_.end() ? &*it : nullptr;
}

const Item *Page::at(int x, int y) const {
    const Item *best = nullptr;  // the smallest there: a line in a field before the field
    for (const Item &i : items_)
        if (i.at.holds(x, y) && (!best || long(i.at.w) * i.at.h < long(best->at.w) * best->at.h)) best = &i;
    return best;
}

bool Page::secrets() const {
    return std::any_of(items_.begin(), items_.end(), [](const Item &i) {
        return i.words.size() < 60 && secret(i.words);
    });
}

// Names stay used up: an old one never means something new.
void Page::clear() {
    items_.clear();
    rows_.clear();
    text_.clear();
}

void Page::shift(int dx, int dy, int w, int h) {
    std::istringstream in(std::exchange(text_, {}));
    const std::vector<int> rows = std::exchange(rows_, {});
    std::vector<Item> items;
    size_t n = 0;
    for (std::string line; std::getline(in, line) && n < rows.size(); ++n) {
        std::istringstream l(line);
        std::string was, kind, rest;
        Box b;
        l >> was >> kind >> b.x >> b.y >> b.w >> b.h;
        std::getline(l, rest);
        b.x += dx, b.y += dy;
        if (b.x < 0 || b.y < 0 || b.w > w - b.x || b.h > h - b.y) continue;
        if (const Item *i = find(rows[n])) items.push_back(*i), items.back().at = b;
        rows_.push_back(rows[n]);
        text_ += was + " " + kind + " " + std::to_string(b.x) + " " + std::to_string(b.y) + " " + std::to_string(b.w) + " " + std::to_string(b.h) + rest + "\n";
    }
    items_ = std::move(items);
}

void Page::pointed(int id, const std::vector<int> &fresh, double scale) {
    const auto it = std::find_if(items_.begin(), items_.end(), [&](const Item &i) { return i.id == id && i.kind == Item::Icon; });
    if (it == items_.end()) return;
    it->pointed = true;
    std::string name;
    int parts = 0;
    for (const int f : fresh) {
        const Item *i = find(f);
        if (!i || i->words.empty()) continue;
        const Box &b = i->at;
        const int dx = std::max({b.x - it->at.cx(), it->at.cx() - (b.x + b.w), 0}), dy = std::max({b.y - it->at.cy(), it->at.cy() - (b.y + b.h), 0});
        if (dx > 60 * scale || dy > 70 * scale) continue;
        name += (name.empty() ? "" : " ") + i->words;
        ++parts;
    }
    // More than that is no tooltip: a menu that opens by itself, a card.
    if (parts && parts <= 3 && name.size() <= 80) it->words = plainLine(name, 80);
}

std::optional<Act> parse(std::string_view text, std::string &why) {
    const auto no = [&](const char *w) { return why = w, std::nullopt; };
    if (text.size() > 4096) return no("too long");
    const json::Value v = json::parse(text);
    if (!v.isObject()) return no("not a JSON object");
    Act a;
    const std::string what = v.str("act");
    if (const json::Value *id = v.get("id")) {
        const std::string &s = id->s;
        const bool window = what == "switch" || what == "close";
        if (id->kind != json::Value::String || s.size() < 2 || s.size() > 8 || s[0] != (window ? 'w' : 't') || s.find_first_not_of("0123456789", 1) != std::string::npos)
            return no(window ? "a window's id is like \"w2\": the act windows lists them" : "an id is like \"t12\"");
        (window ? a.win : a.id) = std::atoi(s.c_str() + 1);
    }
    if (const json::Value *at = v.get("at")) {
        if (!at->isArray() || (at->a.size() != 2 && at->a.size() != 4)) return no("at is [x, y] or [x, y, w, h]");
        int n[4] = {};
        for (size_t i = 0; i < at->a.size(); ++i) {
            const json::Value &e = at->a[i];
            if (e.kind != json::Value::Number || !std::isfinite(e.n) || e.n < 0 || e.n > 32768) return no("at isn't a place in the window");
            n[i] = int(e.n);
        }
        a.box = Box{n[0], n[1], n[2], n[3]};
    }
    if (const json::Value *see = v.get("see")) a.see = see->b;
    const bool target = a.id || a.box;
    if (what == "look") {
        a.what = Act::Look;
    } else if (what == "read" || what == "picture") {
        a.what = what == "read" ? Act::Read : Act::Picture;
        if (a.box && (a.box->w < 4 || a.box->h < 4)) return no("a part has a width and a height");
        if (a.what == Act::Read && !target) return no("read needs an id or a part");
    } else if (what == "hover" || what == "click") {
        a.what = what == "hover" ? Act::Hover : Act::Click;
        if (!target) return no("it needs an id or a place");
    } else if (what == "type") {
        a.what = Act::Type;
        a.text = v.str("text");
        if (a.text.empty() || a.text.size() > kMaxType) return no("text is 1 to 200 bytes");
        if (plainLine(a.text, a.text.size()) != a.text) return no("text is one line of plain characters");
    } else if (what == "key") {
        a.what = Act::Key;
        const std::string name = lower(v.str("key"));
        const auto *k = std::find_if(std::begin(kKeys), std::end(kKeys), [&](const KeyName &n) { return name == n.name; });
        if (k == std::end(kKeys)) return no("no such key here");
        a.key = k->sym, a.mods = k->mods;
    } else if (what == "scroll") {
        a.what = Act::Scroll;
        a.pages = v.num("pages", 0.7);
        if (!std::isfinite(a.pages) || a.pages == 0 || std::abs(a.pages) > 1) return no("pages is -0.7 to 0.7, not 0");
        a.pages = std::clamp(a.pages, -0.7, 0.7);  // what was at the edge stays in view, also under a bar that covers some of the page
    } else if (what == "wait") {
        a.what = Act::Wait;
        a.ms = int(std::clamp(v.num("ms", 1000), 100.0, 5000.0));
    } else if (what == "windows") {
        a.what = Act::Windows;
    } else if (what == "switch" || what == "close") {
        a.what = what == "switch" ? Act::Switch : Act::Close;
        if (!a.win) return no("it needs a window's id, like \"w2\": the act windows lists them");
    } else if (what == "launch") {
        a.what = Act::Launch;
        a.text = plainLine(v.str("text"), 80), a.url = v.str("url");
        if (a.text.empty()) return no("text is the app's name");
        if (!a.url.empty() && (a.url.size() > 160 || !startUrl(a.url))) return no("url is a plain https address, 160 bytes at most");
    } else {
        return no("no such act");
    }
    return a;
}

void Hands::did(const Act &a, const Item *on) {
    switch (a.what) {
    case Act::Click:
        *this = {};
        clicked = true;
        search = on && says(spaced(on->words), {"search", "find", "filter", "search for"}) && std::count(on->words.begin(), on->words.end(), ' ') < 4;
        break;
    case Act::Type: typed += a.text; break;
    case Act::Key:
        if (a.key == 0xff09) tab = true, search = false;
        if (a.mods == 1u << 2) *this = {};  // back: another page
        break;
    default: break;
    }
}

bool closes(const Item &on, const Box &window, double scale) {
    const int side = std::min(on.at.cx() - window.x, window.x + window.w - on.at.cx());
    return on.kind == Item::Icon && on.shape == "cross" && on.at.cy() - window.y < 48 * scale && side < 64 * scale;
}

std::optional<Say> parseSay(const std::string &request, std::string &why) {
    const json::Value v = request.size() <= 8192 ? json::parse(request) : json::Value{};
    Say s;
    const std::string kind = v.str("kind");
    if (kind != "ask" && kind != "hand" && kind != "done") return why = "ask, hand or done", std::nullopt;
    s.kind = kind == "ask" ? Say::Ask : kind == "hand" ? Say::Hand : Say::Done;
    if (const json::Value *ok = v.get("ok")) s.ok = ok->b;
    s.text = plainLine(v.str("text"), s.kind == Say::Done ? 1000 : 500);
    if (s.text.find_first_not_of(' ') == std::string::npos) return why = "it has no words", std::nullopt;
    if (const json::Value *l = v.get("choices"); s.kind == Say::Ask && l && l->isArray())
        for (const json::Value &c : l->a)
            if (const std::string t = plainLine(c.s, 80); t.find_first_not_of(' ') != std::string::npos && s.choices.size() < 4 && std::find(s.choices.begin(), s.choices.end(), t) == s.choices.end()) s.choices.push_back(t);
    const std::string all = " " + spaced(s.text);
    if (s.kind == Say::Ask && (secret(s.text) || says(all, {"pin", "pin code", "verification code", "sign in code", "login code", "2fa code", "6 digit code"})))
        return why = "never ask for a password, a code or a card: hand_over, so that the person types it into the window themselves", std::nullopt;
    return s;
}

std::string risky(const Act &a, const Page &page, const Item *on, const Hands *own) {
    if (a.what == Act::Type && page.secrets()) return "type into a page that asks for a password or a card";
    if (a.what == Act::Key && (a.key == 0xff0d || a.key == 0x20) && page.secrets()) return "press Enter on a page that asks for a password or a card";
    // Enter sends messages. In a search field it searches.
    if (own && a.what == Act::Key && a.key == 0xff0d && !own->search) return own->typed.empty() ? "press Enter" : "press Enter after typing \"" + plainLine(own->typed, 80) + "\"";
    if (own && a.what == Act::Key && a.key == 0x20 && own->tab) return "press what Tab went to";
    if (own && a.what == Act::Click && !on) return "press something it can't read";
    if (own && a.what == Act::Click && on->kind == Item::Icon && on->words.empty() && on->shape != "three lines" && on->shape != "three dots") return kNameless;
    if (a.what != Act::Click || !on || on->kind == Item::Field) return {};
    // A button's few words; a headline that has one of them is just a link.
    const std::string s = spaced(on->words);
    const auto blanks = std::count(s.begin(), s.end(), ' ');
    if (blanks > 6) return {};
    if (says(s, {"buy", "pay", "purchase", "checkout", "check out", "order now", "place order", "place your order", "subscribe", "donate", "book now", "reserve",
                 "send", "submit", "publish", "post", "delete", "remove", "confirm", "transfer", "sign in", "log in", "login", "sign up", "register",
                 "create account", "accept", "accept all", "agree", "i agree", "allow", "allow all", "unsubscribe"}) ||
        (own && blanks <= 4 &&
         says(s, {"like", "dislike", "comment", "reply", "reply all", "forward", "share", "invite", "follow", "unfollow", "join", "leave", "save", "upload", "attach", "download", "install",
                  "uninstall", "edit", "rename", "move", "archive", "trash", "discard", "clear", "reset", "block", "report", "apply", "enroll", "start trial", "try it free", "add to cart",
                  "add", "call", "sign out", "log out", "logout", "switch account", "turn on", "turn off", "enable", "disable", "approve", "decline", "withdraw", "deposit", "cancel"})))
        return "press \"" + plainLine(on->words, 60) + "\"";
    return {};
}

std::string sameTitle(std::string_view t) {
    if (t.size() > 3 && t[0] == '(')
        if (const size_t end = t.find(") "); end != std::string_view::npos && end > 1 && end < 8 && t.substr(1, end - 1).find_first_not_of("0123456789+") == std::string_view::npos) t.remove_prefix(end + 2);
    return std::string(t);
}

bool privateTitle(std::string_view title) {
    const std::string t = lower(title);
    for (const char *w : {"(incognito)", "[inprivate]", "(inprivate)", "(private)", "(guest)", " - inprivate"})
        if (t.find(w) != std::string::npos) return true;
    for (const char *end : {" private browsing", "(private browsing)"})  // Firefox's
        if (t.ends_with(end)) return true;
    return false;
}

void Tabs::seen(const std::string &title) {
    if (had.size() < 400) had.insert(sameTitle(title));
}

void Tabs::clicked(const std::string &was, const std::string &now) {
    if (sameTitle(was) == sameTitle(now)) return;
    stuck = false;
    before.push_back(sameTitle(was));
    if (before.size() > 40) before.erase(before.begin());
}

void Tabs::back(const std::string &was, const std::string &now, bool moved) {
    const std::string at = sameTitle(now);
    stuck = !moved && sameTitle(was) == at;
    if (stuck) return;
    if (const auto it = std::find(before.rbegin(), before.rend(), at); it != before.rend()) before.erase(it.base() - 1, before.end());
}

bool Tabs::closed(const std::string &now) {
    const std::string at = sameTitle(now);
    stuck = false;
    if (const auto it = std::find(before.rbegin(), before.rend(), at); it != before.rend()) before.erase(it.base() - 1, before.end());
    else if (!before.empty()) before.pop_back();
    return had.count(at) != 0;
}

std::string doing(const Act &a, const Item *on) {
    const std::string what = on && !on->words.empty() ? " \"" + plainLine(on->words, 60) + "\"" : std::string();
    switch (a.what) {
    case Act::Look:
    case Act::Read: return "Reading";
    case Act::Picture: return "Looking at a picture of it";
    case Act::Hover: return "Pointing at" + (what.empty() ? " something" : what);
    case Act::Click: return "Clicking" + (!what.empty() ? what : on && on->kind == Item::Icon ? " an icon" : " in it");
    case Act::Type: return "Typing \"" + plainLine(a.text, 60) + "\"";
    case Act::Key:
        for (const KeyName &k : kKeys)
            if (k.sym == a.key && k.mods == a.mods) {
                if (std::string_view(k.name) == "back") return "Going back";
                if (std::string_view(k.name) == "close_tab") return "Closing the tab it opened";
                std::string n = k.name;
                std::replace(n.begin(), n.end(), '_', ' ');
                return "Pressing " + n;
            }
        return "Pressing a key";
    case Act::Scroll: return a.pages < 0 ? "Scrolling up" : "Scrolling down";
    case Act::Wait: return "Waiting for the page";
    case Act::Windows: return "Looking which windows are open";
    case Act::Switch: return "Going to another window";
    case Act::Launch: return "Opening " + a.text;
    case Act::Close: return "Closing a window";
    }
    return {};
}

Fit fitOf(std::string_view desktopId, std::string_view name, std::string_view categories, std::string_view type, bool terminal) {
    std::string id = lower(desktopId);
    if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
    if (id.empty() || terminal || type == "plugin") return Fit::No;
    for (const char *b : {"google-chrome", "google-chrome-stable", "google-chrome-beta", "com.google.chrome", "chromium", "chromium-browser", "org.chromium.chromium", "brave-browser",
                          "com.brave.browser", "microsoft-edge", "com.microsoft.edge"})
        if (id == b) return Fit::Browser;
    const std::string cats = lower(categories);
    for (const char *c : {";terminalemulator;", ";ide;", ";filemanager;", ";filetools;", ";settings;", ";desktopsettings;", ";hardwaresettings;", ";packagemanager;", ";security;",
                          ";webbrowser;", ";remoteaccess;", ";system;"})
        if (cats.find(c) != std::string::npos) return Fit::No;
    const std::string all = id + " " + lower(name);
    for (const char *w : {"stillwater", "myshell", "terminal", "console", "keepass", "bitwarden", "1password", "lastpass", "dashlane", "enpass", "seahorse", "password", "proton-pass", "proton pass",
                          "authenticator", "wallet", "keyring", "firefox", "librewolf", "epiphany", "vivaldi", "opera", "tor browser"})
        if (all.find(w) != std::string::npos) return Fit::No;
    return Fit::App;
}

int appNamed(const std::vector<Named> &apps, std::string_view text, std::string &why) {
    const std::string want = lower(plainLine(text, 80));
    std::vector<int> close, loose;
    for (size_t i = 0; i < apps.size() && !want.empty(); ++i) {
        const std::string name = lower(apps[i].name);
        if (name.empty()) continue;
        if (name == want) return int(i);
        // "GNOME Calculator" for Calculator, "text" for Text Editor: whole words of it.
        const std::string in = " " + name + " ", of = " " + want + " ";
        if (of.find(in) != std::string::npos || in.find(of) != std::string::npos) close.push_back(int(i));
        else if ((" " + lower(apps[i].also) + " ").find(of) != std::string::npos) loose.push_back(int(i));
    }
    if (close.size() == 1) return close[0];
    if (close.empty() && loose.size() == 1) return loose[0];
    close.insert(close.end(), loose.begin(), loose.end());
    why = close.empty() ? "there is no app of that name that you could be given" : "which one: ";
    for (size_t i = 0; i < close.size() && i < 8; ++i) why += (i ? ", " : "") + plainLine(apps[size_t(close[i])].name, 60);
    return -1;
}

bool googleChrome(std::string_view desktopId) {
    const std::string id = lower(desktopId);
    return id.rfind("google-chrome", 0) == 0 || id.rfind("com.google.chrome", 0) == 0;
}

namespace {
std::string hostOf(std::string_view url) {
    const size_t from = url.find("://");
    if (from == std::string_view::npos) return {};
    std::string h = lower(url.substr(from + 3, url.substr(from + 3).find_first_of("/?#")));
    return h.substr(0, h.find(':'));
}
}  // namespace

bool windowOf(std::string_view appId, std::string_view url) {
    const std::string id = lower(appId), host = hostOf(url);
    const size_t dash = id.find('-');
    return !host.empty() && dash != std::string::npos && dash > 0 && id.compare(dash + 1, host.size() + 1, host + "_") == 0;
}

bool publicUrl(std::string_view url) {
    if (!startUrl(url) || lower(url.substr(0, 8)) != "https://") return false;
    const std::string h = hostOf(url);
    const size_t dot = h.rfind('.');
    // A name with an ending that isn't a number: no address by digits, and none that only a home or office network knows.
    if (dot == std::string::npos || dot + 1 == h.size() || !std::isalpha((unsigned char)h[dot + 1])) return false;
    const std::string end = h.substr(dot + 1);
    for (const char *e : {"local", "localhost", "lan", "home", "internal", "intranet", "corp", "arpa", "test", "invalid", "onion"})
        if (end == e) return false;
    return true;
}

bool startUrl(std::string_view url) {
    const std::string l = lower(url.substr(0, 8));
    const size_t from = l.rfind("https://", 0) == 0 ? 8 : l.rfind("http://", 0) == 0 ? 7 : 0;
    if (!from || url.size() > 500) return false;
    if (std::any_of(url.begin(), url.end(), [](char c) { return (unsigned char)c <= 0x20 || (unsigned char)c >= 0x7f || std::string_view("\"'\\`<>{}|^$").find(c) != std::string_view::npos; }))
        return false;
    const std::string_view host = url.substr(from, url.substr(from).find_first_of("/?#"));
    return !host.empty() && host[0] != '.' && host[0] != '-' && std::all_of(host.begin(), host.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '.' || c == '-' || c == ':'; });
}

uint32_t nextKeysym(const std::string &s, size_t &i) {
    const unsigned char c = (unsigned char)s[i];
    const int n = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    uint32_t cp = n == 1 ? c : c & (0xffu >> (n + 1));
    for (int k = 1; k < n && i + size_t(k) < s.size(); ++k) cp = cp << 6 | ((unsigned char)s[i + size_t(k)] & 0x3f);
    i += size_t(n);
    return cp < 0x100 ? cp : 0x01000000u | cp;
}

std::string aloud(const std::vector<Item> &items) {
    std::vector<const Item *> in;
    for (const Item &i : items)
        if (i.confidence >= 50 && i.words.find_first_not_of(" .,-_|'") != std::string::npos) in.push_back(&i);
    std::sort(in.begin(), in.end(), [](const Item *a, const Item *b) { return std::pair(a->at.y, a->at.x) < std::pair(b->at.y, b->at.x); });
    // Those beside each other are of one row, left to right.
    for (size_t i = 0; i < in.size();) {
        size_t j = i + 1;
        while (j < in.size() && in[j]->at.cy() < in[i]->at.y + in[i]->at.h) ++j;
        std::sort(in.begin() + long(i), in.begin() + long(j), [](const Item *a, const Item *b) { return a->at.x < b->at.x; });
        i = j;
    }
    std::string out;
    const Item *was = nullptr;
    for (const Item *i : in) {
        // Under it, close, at the same left edge and as tall: its sentence goes on.
        const bool on = was && was->kind == Item::Line && i->kind == Item::Line && i->at.y > was->at.cy() && i->at.y - (was->at.y + was->at.h) < was->at.h && std::abs(i->at.x - was->at.x) < was->at.h &&
                        std::abs(i->at.h - was->at.h) * 3 < was->at.h;
        if (was) out += on ? ' ' : '\n';
        out += i->words;
        was = i;
    }
    return out;
}

}  // namespace stillwater::iface::webagent
