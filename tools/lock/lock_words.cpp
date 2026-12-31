#include "lock_words.hpp"

namespace lockwords {

namespace {
// The marks are for the eye.
std::string plain(std::string s) {
    static const struct { const char *mark, *said; } marks[] = {{" \xc2\xb7 ", ". "}, {" \xe2\x80\x94 ", ". "}, {"\xe2\x80\xa6", ""}};
    for (const auto &m : marks)
        for (size_t at = 0; (at = s.find(m.mark, at)) != std::string::npos;) s.replace(at, std::string(m.mark).size(), m.said);
    return s;
}
void add(std::string &to, const std::string &s) {
    if (!s.empty()) to += (to.empty() ? "" : ". ") + s;
}
std::string field(const Scene &s) {
    if (s.past) return "The password was right. Enter opens the desktop, Escape locks again";
    if (!s.asks) return "Press Enter";
    if (!s.pin) return "Password";
    return s.pinLength > 0 ? "PIN, " + std::to_string(s.pinLength) + " digits" : "PIN";
}
}  // namespace

Say Words::look(const Scene &s) {
    const Scene was = was_;
    was_ = s;
    if (!s.on) return fingerTold_ = false, Say{};
    if (!was.on || s.asked != was.asked) {
        std::string all = plain(s.title);
        add(all, s.time + (s.date.empty() ? "" : ", " + s.date));
        add(all, plain(s.message));
        add(all, field(s));
        if (!s.past) add(all, plain(s.hint));
        fingerTold_ = !s.finger.empty();
        return {all};
    }
    if (!s.menu.empty()) {
        if (s.menu != was.menu) return {s.menu + ". " + (s.row.empty() ? "Down for the first entry, Escape closes it" : s.row)};
        if (s.armed != was.armed && !s.armed.empty()) return {s.armed};
        if (s.row != was.row) return {s.row};
    }
    if (!s.message.empty() && (s.message != was.message || s.tries != was.tries)) return {plain(s.message)};
    if (s.title != was.title) {
        std::string t = plain(s.title);
        add(t, field(s));
        return {t};
    }
    if (field(s) != field(was)) return {field(s)};
    if (s.caps != was.caps) return {s.caps ? "Caps Lock is on" : "Caps Lock is off"};
    if (s.shown != was.shown && !s.empty) return {s.shown ? "What you typed is shown on the screen" : "Hidden again"};
    if (s.empty && !was.empty && s.message.empty()) return {"Empty"};
    if (s.menu.empty() && !was.menu.empty()) return {"Closed. " + field(s)};
    if (!s.finger.empty() && !fingerTold_) return fingerTold_ = true, Say{plain(s.finger), true};
    return {};
}

}  // namespace lockwords
