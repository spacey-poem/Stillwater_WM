#include "plugins/lang_config.hpp"

#include "util/account.hpp"
#include "util/i18n.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace stillwater::plugins {

namespace fs = std::filesystem;
using JV = json::Value;

std::string LanguageConfig::path() {
    const std::string cfg = account::configHome();
    return cfg.empty() ? std::string() : cfg + "/stillwater/languages.json";
}

bool LanguageConfig::load() {
    *this = LanguageConfig{};
    std::string text;
    const std::string p = path();
    if (p.empty() || !readFile(p, text)) return false;
    const JV root = json::parse(text);
    if (!root.isObject()) return false;
    if (const std::string ui = root.str("uiLanguage"); !ui.empty() && ui.size() <= 160) uiLanguage = ui;
    if (const std::string mode = root.str("imeMode"); mode == "stillwater" || mode == "external") imeMode = mode;
    if (const std::string act = root.str("activeInput"); !act.empty() && act.size() <= 200) activeInput = act;
    if (const JV *arr = root.get("inputSources"); arr && arr->kind == JV::Array) {
        for (const JV &e : arr->a) {
            if (e.kind == JV::String && !e.s.empty() && e.s.size() <= 200 &&
                std::find(inputSources.begin(), inputSources.end(), e.s) == inputSources.end()) {
                inputSources.push_back(e.s);
            }
        }
    }
    return true;
}

bool LanguageConfig::save() const {
    auto str = [](const std::string &s) {
        JV v;
        v.kind = JV::String;
        v.s = s;
        return v;
    };
    JV root;
    root.kind = JV::Object;
    root.o.emplace_back("uiLanguage", str(uiLanguage.empty() ? "default" : uiLanguage));
    root.o.emplace_back("imeMode", str(imeMode == "external" ? "external" : "stillwater"));
    root.o.emplace_back("activeInput", str(activeInput.empty() ? "default" : activeInput));
    JV arr;
    arr.kind = JV::Array;
    if (inputSources.empty()) {
        arr.a.push_back(str("default"));
    } else {
        for (const std::string &id : inputSources) arr.a.push_back(str(id));
    }
    root.o.emplace_back("inputSources", std::move(arr));
    return writeFileAtomic(path(), json::dump(root) + "\n");
}

ResolvedInputSource defaultInputSource() {
    ResolvedInputSource s;
    s.id = "default";
    s.locale = "en_US";
    s.nativeName = "English (US)";
    s.direction = "ltr";
    s.title = "Built-in (English US)";
    s.badge = "EN";
    s.imeKind = "none";
    s.isDefault = true;
    return s;
}

bool defaultAutocorrect(std::string &dir, LanguageAutocorrectDecl &ac) {
    std::error_code ec;
    const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    for (const fs::path &d : {exe.parent_path().parent_path() / "share/myshell-autocorrect", fs::path(STILLWATER_AUTOCORRECT_DATA)}) {
        if (!d.is_absolute() || !fs::is_regular_file(d / "en_US.freq", ec)) continue;
        dir = d.string();
        ac = {};
        ac.freq = "en_US.freq";
        ac.fixes = "fixes.txt";
        ac.keyboard = "keyboard.json";
        ac.rules = "rules.json";
        return true;
    }
    return false;
}

std::string resolvePackageAsset(const std::string &pkgDir, const std::string &rel) {
    if (pkgDir.empty() || rel.empty() || rel.front() == '/') return {};
    if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) return {};
    std::error_code ec;
    const fs::path base = fs::weakly_canonical(pkgDir, ec);
    if (ec || base.empty()) return {};
    const fs::path target = fs::weakly_canonical(base / rel, ec);
    if (ec) return {};
    auto bi = base.begin(), ti = target.begin();
    for (; bi != base.end() && ti != target.end(); ++bi, ++ti) {
        if (*bi != *ti) return {};
    }
    if (bi != base.end()) return {};
    return target.string();
}

std::vector<ResolvedInputSource> collectInputSources(const std::vector<Package> &pkgs, const EnabledList &on) {
    std::vector<ResolvedInputSource> out;
    out.push_back(defaultInputSource());
    for (const Package &p : pkgs) {
        if (!p.error.empty() || !on.enabled(p.manifest.id)) continue;
        for (const LanguageDecl &ld : p.manifest.languages) {
            for (const LanguageInputDecl &in : ld.inputs) {
                ResolvedInputSource s;
                s.id = p.manifest.id + "/" + in.id;
                s.pkgId = p.manifest.id;
                s.pkgDir = p.dir;
                s.locale = ld.locale;
                s.nativeName = ld.nativeName;
                s.direction = ld.direction;
                s.title = in.title.empty() ? ld.nativeName : in.title;
                if (!in.badge.empty()) {
                    s.badge = in.badge;
                } else {
                    std::string b = ld.locale.substr(0, 2);
                    for (char &c : b) c = char(std::toupper(static_cast<unsigned char>(c)));
                    s.badge = b;
                }
                s.xkb = in.xkb;
                s.imeKind = in.imeKind;
                if (in.imeKind == "wasm") {
                    const std::string &part = in.imePart.empty() ? p.manifest.imePart : in.imePart;
                    s.imeWasmPath = resolvePackageAsset(p.dir, part);
                }
                s.autocorrect = in.autocorrect;
                out.push_back(std::move(s));
            }
        }
    }
    return out;
}

std::vector<ResolvedInputSource> collectInputSources() {
    EnabledList on;
    on.load();
    return collectInputSources(discover(), on);
}

ResolvedInputSource resolveInputSource(std::string_view id, const std::vector<ResolvedInputSource> &all) {
    for (const auto &s : all)
        if (s.id == id) return s;
    if (!all.empty()) return all.front();
    return defaultInputSource();
}

std::string nextInputSourceId(const LanguageConfig &cfg, const std::vector<ResolvedInputSource> &all) {
    std::vector<std::string> ring;
    for (const std::string &id : cfg.inputSources) {
        if (std::any_of(all.begin(), all.end(), [&](const ResolvedInputSource &s) { return s.id == id; }))
            ring.push_back(id);
    }
    if (ring.empty()) {
        for (const auto &s : all) ring.push_back(s.id);
    }
    if (ring.empty()) return "default";
    auto it = std::find(ring.begin(), ring.end(), cfg.activeInput);
    if (it == ring.end() || std::next(it) == ring.end()) return ring.front();
    return *std::next(it);
}

ResolvedUiLanguage defaultUiLanguage() {
    ResolvedUiLanguage u;
    u.id = "default";
    u.locale = "en_US";
    u.nativeName = "Built-in (English US)";
    u.direction = "ltr";
    u.isDefault = true;
    return u;
}

std::vector<ResolvedUiLanguage> collectUiLanguages(const std::vector<Package> &pkgs, const EnabledList &on) {
    std::vector<ResolvedUiLanguage> out;
    out.push_back(defaultUiLanguage());
    for (const Package &p : pkgs) {
        if (!p.error.empty() || !on.enabled(p.manifest.id)) continue;
        for (const LanguageDecl &ld : p.manifest.languages) {
            if (!ld.ui || ld.ui->catalog.empty()) continue;
            const std::string catPath = resolvePackageAsset(p.dir, ld.ui->catalog);
            if (catPath.empty()) continue;
            ResolvedUiLanguage u;
            u.id = p.manifest.id + "/" + ld.locale;
            u.pkgId = p.manifest.id;
            u.pkgDir = p.dir;
            u.locale = ld.locale;
            u.nativeName = ld.nativeName.empty() ? p.manifest.name : ld.nativeName;
            u.direction = ld.direction == "rtl" ? "rtl" : "ltr";
            u.catalogPath = catPath;
            for (const std::string &rel : ld.ui->fonts) {
                if (const std::string fp = resolvePackageAsset(p.dir, rel); !fp.empty()) u.fontPaths.push_back(fp);
            }
            i18n::Catalog probe;
            if (probe.loadFile(catPath)) {
                u.messageCount = probe.size();
                if (probe.isRtl()) u.direction = "rtl";
            }
            out.push_back(std::move(u));
        }
    }
    return out;
}

std::vector<ResolvedUiLanguage> collectUiLanguages() {
    EnabledList on;
    on.load();
    return collectUiLanguages(discover(), on);
}

ResolvedUiLanguage resolveUiLanguage(std::string_view id, const std::vector<ResolvedUiLanguage> &all) {
    if (id.empty() || id == "default") return defaultUiLanguage();
    for (const auto &u : all)
        if (u.id == id || u.pkgId == id || u.locale == id) return u;
    if (!all.empty()) return all.front();
    return defaultUiLanguage();
}

ResolvedUiLanguage syncGlobalUiLanguage(const LanguageConfig &cfg, const std::vector<Package> &pkgs, const EnabledList &on) {
    const auto all = collectUiLanguages(pkgs, on);
    const auto active = resolveUiLanguage(cfg.uiLanguage, all);
    if (active.isDefault || active.catalogPath.empty() || !i18n::globalCatalog().loadFile(active.catalogPath)) {
        i18n::globalCatalog().clear();
        return defaultUiLanguage();
    }
    i18n::globalCatalog().setFonts(active.fontPaths);
    return active;
}

ResolvedUiLanguage syncGlobalUiLanguage() {
    LanguageConfig cfg;
    cfg.load();
    EnabledList on;
    on.load();
    return syncGlobalUiLanguage(cfg, discover(), on);
}

}  // namespace stillwater::plugins
