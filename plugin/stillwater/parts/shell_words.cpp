#include "shell_words.hpp"

#include "services/palette_controller.hpp"
#include "shell_ui/prompts/card_words.hpp"
#include "util/utf8.hpp"

namespace stillwater::iface {

namespace {
void add(std::string &to, const std::string &s, const char *between = ", ") {
    if (!s.empty()) to += (to.empty() ? "" : between) + s;
}
std::string of(int i, size_t n) { return std::to_string(i + 1) + " of " + std::to_string(n); }

// "Edit › Find · Ctrl+F": the marks are for the eye.
std::string plain(std::string s) {
    for (const std::string mark : {" › ", " · "})
        for (size_t at = 0; (at = s.find(mark, at)) != std::string::npos;) s.replace(at, mark.size(), ", ");
    return s;
}
}  // namespace

std::string PaletteWords::look(const svc::PaletteController &c, const svc::PaletteModel &m) {
    const bool first = !open_;
    open_ = true;
    std::string level, at, what;
    for (const std::string &p : m.treePath()) add(level, p);
    const size_t rows = m.rows().size();
    const bool typed = c.text() != text_, went = level != level_;
    text_ = c.text();

    if (c.calcMode()) {
        const svc::CalcResult &r = c.calcResult();
        const auto &forms = r.forms;
        if (r.ok) what = c.formIndex() > 0 && size_t(c.formIndex()) < forms.size() ? forms[size_t(c.formIndex())].label + ", " + forms[size_t(c.formIndex())].text : "equals " + r.text;
        else if (!r.incomplete && !c.calcExpression().empty()) what = r.error;
        at = "calc " + what;
    } else if (c.contextRow() >= 0) {
        const auto &items = c.contextItems();
        const int i = c.contextIndex();
        at = "menu " + std::to_string(c.contextRow()) + ' ' + std::to_string(i);
        if (at_.rfind("menu", 0) != 0) {
            what = "Menu of " + m.rows()[size_t(c.contextRow())].e->text;
            for (const svc::PaletteEntry &e : items)
                if (!svc::PaletteController::actionable(e)) add(what, e.text);  // what it only tells
        }
        if (i >= 0 && size_t(i) < items.size()) add(what, items[size_t(i)].text + ", " + of(i, items.size()), ". ");
    } else if (const svc::PaletteRow *r = m.row(c.current())) {
        at = r->providerId() + '\n' + r->e->id + '\n' + r->e->text + '\n' + r->e->desc;
        what = r->e->text;
        add(what, plain(r->e->desc));
        if (*r->group == "Open windows" || *r->group == "Running Apps") add(what, "window");
        else if (*r->group == "AppLauncher") add(what, "app");
        if (r->hasChildren()) add(what, "opens a list");
        if (r->e->action.rfind("setval:", 0) == 0 && r->e->desc.empty()) add(what, *r->group);
        add(what, of(c.current(), rows));
    } else {
        at = "none";
        what = c.text().empty() ? "" : "Nothing found";
    }

    const bool same = at == at_, count = rows != rows_;
    at_ = at, level_ = level, rows_ = rows;
    if (first) {
        std::string s = "Command palette";
        add(s, level.empty() ? "" : "in " + level);
        return s + (what.empty() ? ". Type an app, a window or a command" : ". " + what);
    }
    if (went) {
        std::string s = level.empty() ? "Command palette" : level;
        add(s, what.empty() ? c.placeholder() : what, ". ");
        return s;
    }
    // The same one on top of another list is told again if the person's typing did it, not when a slow list came in.
    return !same || (typed && count) ? what : std::string();
}

namespace {
// What of it may change under the person's hand.
std::string stateOf(const ui::kit::Access &a) {
    using namespace ui::kit;
    std::string s;
    if (a.role == Role::Slider && a.range.any()) {
        const float v = a.range.value;
        s = std::to_string(int(v + (v < 0 ? -0.5f : 0.5f))) + " percent";
    }
    if (a.states & kAccCheckable) add(s, a.states & kAccChecked ? (a.role == Role::Toggle ? "on" : "selected") : a.role == Role::Toggle ? "off" : "");
    if (a.states & kAccSelected) add(s, "selected");
    if (a.states & kAccDisabled) add(s, "not available");
    return s;
}
// "POWER MODE" as a word, not letters.
std::string calm(std::string s) {
    size_t from = 0;
    while (from < s.size()) {
        size_t to = s.find(", ", from);
        if (to == std::string::npos) to = s.size();
        bool capitals = to - from > 2;
        for (size_t i = from; i < to; ++i) capitals = capitals && !(s[i] >= 'a' && s[i] <= 'z');
        for (size_t i = from + 1; capitals && i < to; ++i)
            if (s[i] >= 'A' && s[i] <= 'Z') s[i] = char(s[i] + 32);
        from = to + 2;
    }
    return s;
}
}  // namespace

std::string controlWords(const ui::kit::Access &a) {
    using ui::kit::Role;
    std::string s = a.name;
    add(s, plain(a.description));
    if (a.role == Role::Tab) add(s, "tab");
    else if (a.role == Role::Button && a.description.empty()) add(s, "button");
    add(s, stateOf(a));
    return s;
}

std::string PopoutWords::look(const std::string &title, const std::string &intro, const ui::kit::AccessNode &n) {
    const std::string words = controlWords(n.is), state = stateOf(n.is);
    std::string s;
    if (title != title_) {
        s = title;
        add(s, calm(intro), ". ");
        add(s, words, ". ");
    } else if (n.key != key_) {
        s = words;
    } else if (words != words_) {
        s = state != state_ && !state.empty() ? state : words;
    }
    title_ = title, key_ = n.key, words_ = words, state_ = state;
    return s;
}

std::string CardTeller::look(uint64_t card, const ui::CardWords &w) {
    std::string s;
    const auto end = [&](const std::string &part) { ui::addSentence(s, part); };
    const bool first = card != card_ || w.what != what_;
    if (first) end(w.what);
    if (first || (!w.note.empty() && (w.note != note_ || w.again != again_))) end(w.note);
    // (While an answer is checked there is no field: the same one back again isn't told.)
    if (first || (!w.at.empty() && w.at != at_)) end(w.at);
    if (card != card_ || (first && !w.once.empty())) end(w.once);
    card_ = card, what_ = w.what, note_ = w.note, again_ = w.again;
    if (first || !w.at.empty()) at_ = w.at;
    return s;
}

std::string switcherWords(const std::string &title, const std::string &app, const std::string &where, int index, int count) {
    std::string s = title;
    const auto has = utf8::fold(title).find(utf8::fold(app));
    if (title.empty() || has == std::u32string::npos) add(s, app);
    add(s, where);
    add(s, std::to_string(index + 1) + " of " + std::to_string(count));
    return s;
}

}  // namespace stillwater::iface
