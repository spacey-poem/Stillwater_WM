#include "pages.hpp"
#include "util/i18n.hpp"
#include <cstdlib>
#include <iostream>
#include <set>
using namespace settings;
void check(bool b, int line = __builtin_LINE()) { if (!b) { std::cerr << "Registry assertion failed: line " << line << "\n"; std::exit(1); } }
int main() {
    std::set<std::string> ids; int ported = 0;
    for (const auto &g : groups()) for (const auto &p : g.pages) {
        check(ids.insert(p.id).second); check(resolve(p.id).page == &p);
        check(!p.sections.empty()); ported += p.ported;
        for (const auto &s : p.sections) { check(resolve(p.id + "#" + s.id).section == s.id); check(bool(resolve(s.id))); }
    }
    check(ids.size() == 36); check(ported == 33);
    check(resolve("system_network").page->id == "system_network" && resolve("sn_plugins").section == "sn_plugins");
    check(resolve("sound").page->id == "sound"); check(resolve("sound").page->ported);
    check(resolve("display").page->ported);
    check(resolve("cursor").page->id == "cursor"); check(resolve("cursor").page->ported);
    check(resolve("cursor_theme").page->id == "cursor");
    check(resolve("dock").page->id == "desktop");  // the first section: the page's top
    check(resolve("tray").page->id == "desktop"); check(resolve("tray").section == "tray");  // the old System tray page
    check(resolve("desktop#dock/Row title").section == "dock");
    registerPluginPage("system", Page{"cooling", "Cooling", "air", "", true, {{"cooling", "Cooling", ""}, {"cooling/fan", "Fan steps", ""}}, 10});
    check(resolve("cooling#cooling/fan").section == "cooling/fan");
    check(resolve("cooling/fan").page->id == "cooling" && resolve("cooling/fan").section == "cooling/fan");
    clearPluginPages();
    check(groups()[0].id == "appearance" && groups()[1].id == "system" && groups()[1].pages.front().id == "display");
    check(groups().back().id == "experiments");
    for (const char *id : {"display", "battery", "sound", "notifications", "timers", "time", "language"}) {
        bool inSystem = false;
        for (const auto &p : groups()[1].pages) inSystem |= p.id == id;
        check(inSystem);
    }
    check(canonicalGroup("personalize") == "appearance" && canonicalGroup("desktop") == "appearance");
    for (const char *g : {"display", "power", "media"}) check(canonicalGroup(g) == "system");
    check(canonicalGroup("automation") == "automation");
    check(canonicalGroup("accounts") == "accounts");
    check(resolve("assign_workspaces").page->id == "assign_workspaces" && resolve("assign_workspaces").page->ported);
    check(resolve("signin").page->id == "signin" && resolve("signin_do").page->id == "signin");
    check(!filter("sddm").empty() && filter("sddm")[0]->id == "signin");
    check(resolve("agent").page->id == "agent" && resolve("agent_model").page->id == "agent");
    check(!filter("openai endpoint").empty() && filter("openai endpoint")[0]->id == "agent");
    check(resolve("speech").page->id == "speech" && resolve("dictation").page->id == "speech" && resolve("agent_speech").page->id == "speech");
    check(!filter("screen reader").empty() && filter("screen reader")[0]->id == "accessibility" && !filter("espeak").empty() && filter("espeak")[0]->id == "speech");
    check(resolve("app_menus").page->id == "app_menus" && resolve("app_menu_apps").page->id == "app_menus");
    // The Power plugin's page (position 0) lands after Display, before Battery.
    registerPluginPage("power", Page{"power", "Power", "bolt", "", true, {{"power", "Power mode", "power"}}, 0});
    check(groups()[1].pages[0].id == "display" && groups()[1].pages[1].id == "power");
    clearPluginPages();
    check(resolve("battery").section.empty()); check(!resolve("does-not-exist"));
    check(resolve("location").page->id == "location");
    check(resolve("language").page->id == "language"); check(resolve("language").page->ported);
    check(resolve("time").page->id == "time"); check(resolve("time").page->ported);
    check(resolve("timezone").page->id == "time");
    check(resolve("input").page->id == "ime");  // the old "Keyboard & input" page
    check(resolve("keys").page->id == "keys"); check(resolve("remap").page->id == "keys");
    check(resolve("appearance#unknown").section.empty());
    check(filter("   ").size() == 36); check(filter("no-such-setting").empty());
    const auto result = filter("  WIRELESS password  "); check(result.size() == 1 && result[0]->id == "wifi");
    const auto colors = filter("hex saturation"); check(colors.size() == 1 && colors[0]->id == "appearance");
    check(sectionFor(*colors[0], "hex saturation") == "color");
    const auto glass = filter("shelf translucent"); check(glass.size() == 1 && glass[0]->id == "windows");
    check(sectionFor(*glass[0], "shelf translucent") == "blur");
    check(sectionFor(*resolve("wifi").page, "bandwidth") == "data");
    check(sectionFor(*resolve("location").page, "gps") == "fine");
    check(sectionFor(*resolve("location").page, "openstreetmap") == "map_provider");
    stillwater::i18n::globalCatalog().loadJson(R"({
        "locale": "fr_FR",
        "direction": "ltr",
        "messages": {
            "settings.group.system": "Système",
            "settings.page.language": "Langue et région",
            "settings.section.language.preview": "Aperçu de régionalisation"
        }
    })");
    const auto frHits = filter("système langue");
    check(frHits.size() == 1 && frHits[0]->id == "language");
    check(sectionFor(*frHits[0], "régionalisation") == "preview");
    stillwater::i18n::globalCatalog().clear();
    std::cout << "25 pages, section aliases, all-word matching and ports verified\n";
}
