// style::choose (ui/style.hpp): [Style] name in TelemetryService.conf, and the windows' buttons with a style that has a place for them.
// Beside the name: buttonsSet, what that style wrote, and buttonsBefore, what was there. While the two agree the person has not
// touched them, and the next style puts them back; once they have, theirs stay.
#include "ui/style.hpp"
#include "util/qsettings_ini.hpp"

namespace stillwater::ui::style {

bool choose(const std::string &id) {
    const std::string conf = qs::shellConfPath();
    const auto read = [&](const char *section, const char *key) { return qs::textValue(conf, section, key); };
    const auto put = [&](const char *section, const char *key, const std::string &v) { return qs::setRaw(conf, section, key, "\"" + v + "\""); };
    const std::string name = id.empty() ? kBuiltin : id;
    const std::shared_ptr<const Style> style = load(name);
    if (!style && name != kBuiltin) return false;
    const std::string now = winbuttons::text(winbuttons::parse(read("WindowButtons", "layout"))), set = read("Style", "buttonsSet");
    const std::string theirs = !set.empty() && now == set ? winbuttons::text(winbuttons::parse(read("Style", "buttonsBefore"))) : now;
    const std::string wanted = style && style->windowButtons ? winbuttons::text(*style->windowButtons) : std::string();
    // What to go back to is written first: cut short here, nothing is lost.
    if (!wanted.empty() && !(put("Style", "buttonsBefore", theirs) && put("Style", "buttonsSet", wanted))) return false;
    if (const std::string to = wanted.empty() ? theirs : wanted; to != now && !put("WindowButtons", "layout", to)) return false;
    if (wanted.empty() && !set.empty()) put("Style", "buttonsBefore", ""), put("Style", "buttonsSet", "");
    return qs::setRaw(conf, "Style", "name", name);
}

}  // namespace stillwater::ui::style
