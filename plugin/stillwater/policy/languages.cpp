// Language packs & input sources (docs/plugins.md, libs/plugins/plugins/lang_config.hpp):
//
// Manages the user's active input source (default + enabled .swlang / plugin packages),
// switches the compositor's XKB keymap at run time via host.setKeymap(), and coordinates
// myshell-autocorrect vs. external IMEs (Fcitx5 / IBus) over the single zwp_input_method_v2
// seat slot.

#include "interface.hpp"

#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "services/palette_native.hpp"
#include "util/i18n.hpp"
#include "util/json.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <sstream>

namespace stillwater::iface {

namespace plugins = stillwater::plugins;
namespace fs = std::filesystem;

namespace {

int64_t mtimeNs(const std::string &path) {
    struct stat st{};
    if (path.empty() || ::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

std::string buildLangStamp() {
    std::string s = std::to_string(mtimeNs(plugins::LanguageConfig::path())) + "/" +
                    std::to_string(mtimeNs(plugins::enabledPath()));
    for (const auto &r : plugins::packageRoots()) s += "/" + std::to_string(mtimeNs(r));
    for (const auto &f : plugins::image::folders()) s += "/" + std::to_string(mtimeNs(f));
    return s;
}

std::string inputSourceJson(const plugins::ResolvedInputSource &s, bool active) {
    using JV = stillwater::json::Value;
    auto str = [](const std::string &v) {
        JV x;
        x.kind = JV::String;
        x.s = v;
        return x;
    };
    JV o;
    o.kind = JV::Object;
    o.o.emplace_back("id", str(s.id));
    o.o.emplace_back("title", str(s.title));
    o.o.emplace_back("locale", str(s.locale));
    o.o.emplace_back("nativeName", str(s.nativeName));
    o.o.emplace_back("badge", str(s.badge));
    o.o.emplace_back("direction", str(s.direction));
    o.o.emplace_back("imeKind", str(s.imeKind));
    o.o.emplace_back("layout", str(s.xkb.layout));
    o.o.emplace_back("variant", str(s.xkb.variant));
    JV act;
    act.kind = JV::Bool;
    act.b = active;
    o.o.emplace_back("active", act);
    return stillwater::json::dump(o);
}

}  // namespace

void Interface::langInit() {
    langStamp_ = buildLangStamp();
    langCfg_.load();
    plugins::EnabledList on;
    on.load();
    const auto pkgs = plugins::discover();
    langSources_ = plugins::collectInputSources(pkgs, on);
    langUis_ = plugins::collectUiLanguages(pkgs, on);
    const auto active = plugins::resolveInputSource(langCfg_.activeInput, langSources_);
    langActiveId_ = active.id;
    langImeMode_ = langCfg_.imeMode;
    langUiId_ = plugins::syncGlobalUiLanguage(langCfg_, pkgs, on).id;
    langApplyKeymap(active);
}

void Interface::langApplyKeymap(const plugins::ResolvedInputSource &src) {
    if (src.isDefault) return host.setKeymap("", "", "", "");
    if (!src.xkb.keymap.empty()) {
        const std::string path = plugins::resolvePackageAsset(src.pkgDir, src.xkb.keymap);
        std::string text;
        if (path.empty() || !plugins::readFile(path, text, 512 * 1024)) {
            host.info("lang: unreadable xkb.keymap for " + src.id);
            return;
        }
        return host.setKeymap("", "", "", text);
    }
    if (src.xkb.any()) return host.setKeymap(src.xkb.layout, src.xkb.variant, src.xkb.options, "");
    return host.setKeymap("", "", "", "");
}

bool Interface::langShouldRunAutocorrect() const {
    // Autocorrect off or on is the daemon's own to heed (input.conf): it also closes brackets and
    // runs packages' input methods.
    return langImeMode_ != "external";
}

void Interface::langSyncAutocorrectProcess(bool wantRun) {
    if (shellPresent()) return;  // shell's InputManager supervises when shell=on
    const std::string uid = std::to_string(::getuid());
    const std::string pattern = "'(^|/)myshell-autocorrect$'";
    host.info(std::string("ime: ") + (wantRun ? "starting" : "stopping") + " myshell-autocorrect");
    // Started again if it crashes (it ends with 0 when stopped or not needed), as stillwater-autostart does.
    if (wantRun)
        host.spawn("pgrep -f -u " + uid + " " + pattern + " >/dev/null && exit; n=0; while :; do s=$(date +%s); myshell-autocorrect && break; "
                   "[ $(($(date +%s) - s)) -gt 60 ] && n=0; n=$((n + 1)); [ $n -ge 5 ] && break; sleep $n; done");
    else host.spawn("exec pkill -f -u " + uid + " " + pattern);
}

void Interface::langWatch() {
    const std::string stamp = buildLangStamp();
    if (stamp == langStamp_) return;
    langStamp_ = stamp;

    const bool wasRun = langShouldRunAutocorrect();
    langCfg_.load();
    plugins::EnabledList on;
    on.load();
    const auto pkgs = plugins::discover();
    langSources_ = plugins::collectInputSources(pkgs, on);
    langUis_ = plugins::collectUiLanguages(pkgs, on);
    const auto active = plugins::resolveInputSource(langCfg_.activeInput, langSources_);
    const auto activeUi = plugins::syncGlobalUiLanguage(langCfg_, pkgs, on);
    bool refreshPalette = false;

    if (active.id != langActiveId_) {
        langActiveId_ = active.id;
        langApplyKeymap(active);
        refreshPalette = true;
    }
    if (activeUi.id != langUiId_) {
        langUiId_ = activeUi.id;
        if (ext_) ext_->notifySettingChanged("locale", i18n::activeLocale());
        refreshPalette = true;
    }
    if (langCfg_.imeMode != langImeMode_) {
        langImeMode_ = langCfg_.imeMode;
        const bool wantRun = langShouldRunAutocorrect();
        if (wantRun != wasRun) langSyncAutocorrectProcess(wantRun);
        refreshPalette = true;
    }
    if (refreshPalette) {
        paletteNativeRefresh("plugin.languages");
        skiaBarSync();
    }
}

bool Interface::langUse(std::string_view id, bool showOsd) {
    plugins::EnabledList on;
    on.load();
    langSources_ = plugins::collectInputSources(plugins::discover(), on);
    const auto target = plugins::resolveInputSource(id, langSources_);
    if (target.id != id && id != "default") return false;

    langCfg_.load();
    langCfg_.activeInput = target.id;
    if (std::find(langCfg_.inputSources.begin(), langCfg_.inputSources.end(), target.id) == langCfg_.inputSources.end()) {
        if (langCfg_.inputSources.empty()) langCfg_.inputSources.push_back("default");
        if (target.id != "default") langCfg_.inputSources.push_back(target.id);
    }
    langCfg_.save();
    langActiveId_ = target.id;
    langStamp_ = buildLangStamp();
    langApplyKeymap(target);
    if (showOsd) host.info("lang: switched input source to " + target.id + " (" + target.title + ")");
    broadcast("EVENT:INPUT_SOURCE " + target.id);
    paletteNativeRefresh("plugin.languages");
    skiaBarSync();
    return true;
}

bool Interface::langUseUi(std::string_view id) {
    plugins::EnabledList on;
    on.load();
    const auto pkgs = plugins::discover();
    langUis_ = plugins::collectUiLanguages(pkgs, on);
    const auto target = plugins::resolveUiLanguage(id, langUis_);
    if (target.id != id && id != "default" && target.pkgId != id && target.locale != id) return false;

    const std::string prevLocale = i18n::activeLocale();
    langCfg_.load();
    langCfg_.uiLanguage = target.isDefault ? std::string("default") : target.id;
    langCfg_.save();
    langUiId_ = plugins::syncGlobalUiLanguage(langCfg_, pkgs, on).id;
    langStamp_ = buildLangStamp();
    broadcast("EVENT:UI_LANGUAGE " + langUiId_);
    const std::string curLocale = i18n::activeLocale();
    if (ext_ && curLocale != prevLocale) ext_->notifySettingChanged("locale", curLocale);
    paletteNativeRefresh("plugin.languages");
    skiaBarSync();
    return true;
}

std::string Interface::langNext() {
    langCfg_.load();
    plugins::EnabledList on;
    on.load();
    langSources_ = plugins::collectInputSources(plugins::discover(), on);
    const std::string next = plugins::nextInputSourceId(langCfg_, langSources_);
    langUse(next, true);
    return next;
}

bool Interface::langSetImeMode(std::string_view mode) {
    if (mode != "stillwater" && mode != "external") return false;
    const bool wasRun = langShouldRunAutocorrect();
    langCfg_.load();
    langCfg_.imeMode = std::string(mode);
    langCfg_.save();
    langImeMode_ = langCfg_.imeMode;
    langStamp_ = buildLangStamp();
    const bool wantRun = langShouldRunAutocorrect();
    if (wantRun != wasRun) langSyncAutocorrectProcess(wantRun);
    broadcast("EVENT:IME_MODE " + langImeMode_);
    skiaBarSync();
    return true;
}

std::string Interface::langMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb;
    in >> verb;
    if (verb.empty() || verb == "status") {
        const auto active = plugins::resolveInputSource(langActiveId_, langSources_);
        return "active=" + active.id + " (" + active.title + ") ime=" + langImeMode_ +
               " ui=" + langCfg_.uiLanguage + " sources=" + std::to_string(langSources_.size());
    }
    if (verb == "list") {
        plugins::EnabledList on;
        on.load();
        langSources_ = plugins::collectInputSources(plugins::discover(), on);
        std::ostringstream o;
        for (const auto &s : langSources_) {
            o << (s.id == langActiveId_ ? "* " : "  ") << s.id << "\t" << s.title << "\t" << s.locale
              << "\txkb=" << (s.xkb.layout.empty() ? "-" : s.xkb.layout)
              << "\time=" << s.imeKind << "\n";
        }
        return o.str();
    }
    if (verb == "use") {
        std::string id;
        in >> id;
        if (id.empty()) return "usage: lang use <id>";
        return langUse(id, false) ? ("active=" + langActiveId_) : ("unknown or disabled input source: " + id);
    }
    if (verb == "ui") {
        std::string id;
        in >> id;
        if (id.empty()) return "ui=" + langUiId_ + " locale=" + i18n::activeLocale() + " dir=" + i18n::activeDirection();
        return langUseUi(id) ? ("ui=" + langUiId_ + " locale=" + i18n::activeLocale()) : ("unknown or disabled UI language: " + id);
    }
    if (verb == "next") return "active=" + langNext();
    if (verb == "ime") {
        std::string mode;
        in >> mode;
        if (mode.empty()) return langImeMode_;
        return langSetImeMode(mode) ? ("ime=" + langImeMode_) : "usage: lang ime [stillwater|external]";
    }
    return "usage: lang [status|list|use <id>|next|ime <stillwater|external>]";
}

bool Interface::langCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd == "GET_LANGUAGES") {
        plugins::EnabledList on;
        on.load();
        langSources_ = plugins::collectInputSources(plugins::discover(), on);
        std::string out = "{\"uiLanguage\":" + stillwater::json::quote(langCfg_.uiLanguage) +
                          ",\"imeMode\":" + stillwater::json::quote(langImeMode_) +
                          ",\"activeInput\":" + stillwater::json::quote(langActiveId_) +
                          ",\"sources\":[";
        for (size_t i = 0; i < langSources_.size(); ++i) {
            if (i > 0) out += ',';
            out += inputSourceJson(langSources_[i], langSources_[i].id == langActiveId_);
        }
        out += "]}";
        reply(conn, "EVENT:LANGUAGES " + out);
        return true;
    }
    if (cmd == "SET_INPUT_SOURCE") {
        std::string id;
        args >> id;
        if (id.empty() || !langUse(id, false)) reply(conn, "ERR unknown input source");
        else reply(conn, "EVENT:INPUT_SOURCE " + langActiveId_);
        return true;
    }
    if (cmd == "NEXT_INPUT_SOURCE") {
        reply(conn, "EVENT:INPUT_SOURCE " + langNext());
        return true;
    }
    if (cmd == "SET_IME_MODE") {
        std::string mode;
        args >> mode;
        if (!langSetImeMode(mode)) reply(conn, "ERR usage: SET_IME_MODE stillwater|external");
        else reply(conn, "EVENT:IME_MODE " + langImeMode_);
        return true;
    }
    if (cmd == "SET_UI_LANGUAGE") {
        std::string id;
        args >> id;
        if (id.empty() || !langUseUi(id)) reply(conn, "ERR unknown ui language");
        else reply(conn, "EVENT:UI_LANGUAGE " + langUiId_);
        return true;
    }
    return false;
}

svc::NativeRows Interface::paletteLanguageRows() {
    svc::NativeRows r;
    for (const auto &s : langSources_) {
        const bool cur = s.id == langActiveId_;
        std::string detail = s.locale;
        if (!s.badge.empty()) detail += " [" + s.badge + "]";
        if (cur) detail += " · " + i18n::tr("common.active", "Active");
        r.items.push_back({"lang:in:" + s.id,
                           i18n::tr("palette.lang.useInput", "Input source") + ": " + s.title,
                           detail,
                           "symbol:keyboard",
                           "in:" + s.id});
    }
    for (const auto &u : langUis_) {
        const bool cur = u.id == langUiId_;
        std::string detail = u.locale + (u.direction == "rtl" ? " · RTL" : " · LTR");
        if (cur) detail += " · " + i18n::tr("common.active", "Active");
        r.items.push_back({"lang:ui:" + u.id,
                           i18n::tr("palette.lang.useUi", "Display language") + ": " + u.nativeName,
                           detail,
                           "symbol:translate",
                           "ui:" + u.id});
    }
    r.items.push_back({"lang:settings",
                       i18n::tr("palette.lang.openSettings", "Language & Region settings"),
                       i18n::tr("settings.page.language", "Language & Region"),
                       "symbol:settings",
                       "open:language"});
    return r;
}

void Interface::paletteLanguageActivate(const std::string &action) {
    if (action.rfind("in:", 0) == 0) langUse(action.substr(3), true);
    else if (action.rfind("ui:", 0) == 0) langUseUi(action.substr(3));
    else if (action == "open:language") host.processSpawn("stillwater-settings --page language", "settings");
}

}  // namespace stillwater::iface
