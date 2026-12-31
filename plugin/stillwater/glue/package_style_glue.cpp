// A package's style (its manifest's contributes.styles; docs/styles.md, docs/plugins.md "Styles"): asking the person, and keeping up
// with the package after a yes.
//
//   STYLE_ASK <id>      ext-<package>_<style>, by the installer or Settings: a card here, whoever asks. No process puts a style on by
//                       this: the click on the card does.
//     -> EVENT:STYLE_CHOSEN <id> | EVENT:STYLE_NOT_CHOSEN <id> <why>
//
// Choosing a bar that names a style (barStyles[].style) asks the same, once the bar is there. On a yes the file, checked, is copied to
// where the kit looks for it (style::packageFile), so nothing that draws ever reads a package. An update of the package is an update
// of the copy; the package turned off or gone, the built-in style is back, and the windows' buttons where they were.
#include "interface.hpp"
#include "plugins/image.hpp"
#include "plugins/package.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "ui/style.hpp"
#include "util/json.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <filesystem>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {
namespace st = ui::style;
constexpr uint64_t kSettleMs = 600;   // a click meant for what was under the card
constexpr uint64_t kGoneMs = 5000;    // a package away for less is being replaced
constexpr int kAskPriority = 60;

std::string clip(std::string s, size_t n) {
    std::replace_if(s.begin(), s.end(), [](unsigned char c) { return c < 32; }, ' ');
    if (s.size() <= n) return s;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;  // whole letters
    return s.substr(0, n) + "\u2026";
}

// With a menu whose glass goes by a setting of the package (menu.glass.setting): without the glass while that is off.
std::string bySetting(std::string text, const std::string &setting, const plugins::Manifest &m) {
    if (setting.empty()) return text;
    plugins::SettingsStore store(m, plugins::settingsPath(m.id));
    store.load();
    const auto v = store.get(setting);
    if (!v || v->kind != plugins::Value::Boolean || v->b) return text;
    json::Value all = json::parse(text);
    for (auto &[k, menu] : all.o)
        if (k == "menu") std::erase_if(menu.o, [](const auto &kv) { return kv.first == "glass"; });
    return json::dump(all);
}

// The style of that id among the packages that are on: its text, checked. Null and `why` else.
std::shared_ptr<const ui::Style> find(const std::string &id, std::string &package, std::string &text, std::string &why) {
    plugins::EnabledList on;
    on.load();
    why = "no package that is on has it";
    for (const auto &p : plugins::discover()) {
        if (!p.error.empty() || !on.enabled(p.manifest.id)) continue;
        for (const auto &d : p.manifest.styles) {
            if (st::packageId(p.manifest.id, d.id) != id) continue;
            package = p.manifest.name.empty() ? p.manifest.id : p.manifest.name;
            text = plugins::styleText(p.dir, d, why);
            const auto style = text.empty() ? nullptr : st::parse(text, &why);
            if (style) text = bySetting(std::move(text), style->menu.setting, p.manifest);
            return style;
        }
    }
    return nullptr;
}

std::string inForce() { return qs::textValue(qs::shellConfPath(), "Style", "name"); }

// "close, minimize and maximize on the left"
std::string inWords(const winbuttons::Layout &l) {
    const auto side = [](const std::vector<winbuttons::Button> &b, const char *where) {
        std::string s;
        for (size_t i = 0; i < b.size(); ++i)
            s += std::string(i == 0 ? "" : i + 1 == b.size() ? " and " : ", ") +
                 (b[i] == winbuttons::Button::Close ? "close" : b[i] == winbuttons::Button::Minimize ? "minimize" : "maximize");
        return s.empty() ? s : s + where;
    };
    const std::string a = side(l.left, " on the left"), b = side(l.right, " on the right");
    return a + (a.empty() || b.empty() ? "" : ", ") + b;
}
}  // namespace

void Interface::packageStyleAsk(ms_handle conn, const std::string &id) {
    const auto no = [&](const std::string &why) {
        host.info("style " + clip(id, 120) + ": not asked: " + why);
        if (conn) reply(conn, "EVENT:STYLE_NOT_CHOSEN " + clip(id, 120) + " " + why);
    };
    if (!st::isPackageId(id)) return no("no package's style");
    if (styleAsk_.card) return no("another is being asked about");  // never swapped under the pointer
    if (!overlay_ || host.sessionLocked() || (conn && !onScreen(conn))) return no("nobody can be asked now");
    StyleAsk a;
    std::string why;
    a.conn = conn, a.id = id;
    const auto style = find(id, a.package, a.text, why);
    if (!style) return no(why);
    ui::NoticeSpec spec;
    spec.icon = "palette";
    spec.title = "Use the \u201c" + clip(style->name, 60) + "\u201d style?";
    spec.body = "It comes with " + clip(a.package, 60) + " and changes how buttons, switches and lists look and move, in the shell and in every app.";
    if (style->windowButtons) spec.body += " Window buttons: " + inWords(*style->windowButtons) + ".";
    spec.body += " You can go back in Settings > Theme > Style.";
    spec.buttons = {{"no", "Keep mine"}, {"use", "Use it"}};
    castRetired_.clear();
    a.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &what) { packageStyleAnswer(what); });
    a.askedMs = host.timeMs();
    host.info("style " + id + ": asking");
    styleAsk_ = std::move(a);
    styleAsk_.card = overlay_->show(styleAsk_.content.get(), ui::Backdrop::Translucent, 0.6f, kAskPriority, true);
}

// May run inside the card's own callback: its content is retired, not freed.
void Interface::packageStyleAnswer(const std::string &action) {
    if (!styleAsk_.card || action == "hide" || (action == "use" && host.timeMs() - styleAsk_.askedMs < kSettleMs)) return;
    const StyleAsk a = std::exchange(styleAsk_, {});
    castRetired_.push_back(a.content);
    if (overlay_) overlay_->close(a.card);
    host.info("style " + a.id + ": " + action);
    bool done = false;
    if (action == "use" && !host.sessionLocked()) {
        // What was asked about, not what the package has by now.
        done = plugins::writeFileAtomic(st::packageFile(a.id), a.text) && st::choose(a.id);
        if (!done) host.warn("style " + a.id + ": can't be written");
        houseSoon(0);
    }
    if (a.conn && clients_.count(a.conn)) reply(a.conn, done ? "EVENT:STYLE_CHOSEN " + a.id : "EVENT:STYLE_NOT_CHOSEN " + a.id + (action == "use" ? " failed" : " declined"));
}

// A bar was chosen by the person: the style that goes with it, unless it is on.
void Interface::packageStyleForBar(const std::string &bar) {
    for (const auto &p : plugins::discover())
        for (const auto &b : p.manifest.barStyles) {
            std::string id = "ext-" + p.manifest.id;
            std::replace(id.begin(), id.end(), '.', '-');
            if (id + "-" + b.id != bar || b.style.empty()) continue;
            if (const std::string style = st::packageId(p.manifest.id, b.style); style != inForce()) packageStyleAsk(0, style);
            return;
        }
}

// The style in force is a package's: as the package has it now. Looked at again only when something about packages changed.
void Interface::packageStyleLook() {
    const std::string id = inForce();
    if (!st::isPackageId(id)) return void(styleGoneMs_ = styleSeen_ = 0);
    int64_t seen = 1;
    const auto add = [&](const std::string &path) {
        struct stat s{};
        if (::stat(path.c_str(), &s) == 0) seen = seen * 31 + s.st_mtim.tv_sec * 1000000000 + s.st_mtim.tv_nsec;
    };
    add(plugins::enabledPath());
    add(plugins::settingsPath(id.substr(4, id.find('_') - 4)));
    for (const std::string &d : plugins::image::folders()) add(d);
    for (const std::string &d : plugins::packageRoots()) add(d);
    if (seen == styleSeen_ && !styleGoneMs_) return;
    std::string name, text, why;
    if (find(id, name, text, why)) {
        styleSeen_ = seen, styleGoneMs_ = 0;
        std::string had;
        if (!plugins::readFile(st::packageFile(id), had, st::kMost) || had != text) plugins::writeFileAtomic(st::packageFile(id), text);
        return;
    }
    const uint64_t now = host.timeMs();
    if (!styleGoneMs_) styleGoneMs_ = now;
    plugins::EnabledList on;
    on.load();
    const std::string package = id.substr(4, id.find('_') - 4);
    if (on.enabled(package) && now - styleGoneMs_ < kGoneMs) return houseSoon(1000);  // (turned off: at once)
    host.info("style " + id + ": " + why + ": the built-in one again");
    st::choose("");
    std::error_code ec;
    std::filesystem::remove(st::packageFile(id), ec);
    styleGoneMs_ = 0;
}

}  // namespace stillwater::iface
