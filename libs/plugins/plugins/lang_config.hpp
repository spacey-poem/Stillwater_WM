// Language & input-source configuration shared by the interface layer,
// Settings (Input > IME / Keyboard), and myshell-autocorrect (the IM host).
//
// Stored at <config home>/stillwater/languages.json:
//   {
//     "uiLanguage": "default",          // "default" (built-in English) or "<pkgId>:<locale>"
//     "imeMode": "stillwater",          // "stillwater" or "external" (Fcitx5 / IBus)
//     "activeInput": "default",         // "default" or "<pkgId>/<inputId>"
//     "inputSources": ["default", ...]  // ordered cycle list for quick switch
//   }
#pragma once

#include "plugins/package.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::plugins {

struct ResolvedInputSource {
    std::string id;       // "default" or "<pkgId>/<inputId>"
    std::string pkgId;    // "" for "default"
    std::string pkgDir;   // unpacked/installed package root; "" for "default"
    std::string locale;   // "en_US" for "default"
    std::string nativeName;
    std::string direction = "ltr";
    std::string title;    // display name
    std::string badge;    // short bar badge, e.g. "US", "FR", "あ"
    LanguageXkbDecl xkb;
    std::string imeKind = "none";  // "none", "wasm", "fcitx5", "ibus"
    std::string imeWasmPath;       // resolved absolute path if imeKind == "wasm"
    LanguageAutocorrectDecl autocorrect;  // relative paths inside pkgDir
    bool isDefault = false;
};

struct LanguageConfig {
    std::string uiLanguage = "default";
    std::string imeMode = "stillwater";  // "stillwater" or "external"
    std::string activeInput = "default";
    std::vector<std::string> inputSources;  // ordered source ids; empty -> ["default"]

    bool load();
    bool save() const;
    static std::string path();
};

struct ResolvedUiLanguage {
    std::string id;         // "default" or "<pkgId>/<locale>"
    std::string pkgId;      // "" for "default"
    std::string pkgDir;     // unpacked/installed package root
    std::string locale;     // "en_US" for "default"
    std::string nativeName; // display name
    std::string direction = "ltr";
    std::string catalogPath;
    std::vector<std::string> fontPaths;
    size_t messageCount = 0;
    bool isDefault = false;
};

// Built-in default input source ("default" -> English (US), current system XKB + prebuilt autocorrect).
ResolvedInputSource defaultInputSource();
// What the default source, the built-in, corrects with: English data that comes with the system and is no package's, so it
// is there whatever is installed. False when it isn't. `dir`: its folder, what the paths are relative to.
bool defaultAutocorrect(std::string &dir, LanguageAutocorrectDecl &ac);
// Built-in default UI language ("default" -> English (US) built-in strings).
ResolvedUiLanguage defaultUiLanguage();

// Every UI language pack contributed by enabled packages (always starting with "default").
std::vector<ResolvedUiLanguage> collectUiLanguages(const std::vector<Package> &pkgs, const EnabledList &on);
std::vector<ResolvedUiLanguage> collectUiLanguages();
ResolvedUiLanguage resolveUiLanguage(std::string_view id, const std::vector<ResolvedUiLanguage> &all);

// Applies the active UI language from `LanguageConfig` to `stillwater::i18n::globalCatalog()`.
ResolvedUiLanguage syncGlobalUiLanguage();
ResolvedUiLanguage syncGlobalUiLanguage(const LanguageConfig &cfg, const std::vector<Package> &pkgs, const EnabledList &on);

// Every input source contributed by enabled packages (always starting with "default").
std::vector<ResolvedInputSource> collectInputSources(const std::vector<Package> &pkgs, const EnabledList &on);
std::vector<ResolvedInputSource> collectInputSources();

// Resolves `id` (or falls back to defaultInputSource() if missing/disabled).
ResolvedInputSource resolveInputSource(std::string_view id, const std::vector<ResolvedInputSource> &all);

// Cycles to the next configured input source in `cfg.inputSources` (or all discovered sources if empty),
// returning the new active id.
std::string nextInputSourceId(const LanguageConfig &cfg, const std::vector<ResolvedInputSource> &all);

// Resolves a relative path inside `pkgDir` safely (empty if `rel` is empty or escapes `pkgDir`).
std::string resolvePackageAsset(const std::string &pkgDir, const std::string &rel);

}  // namespace stillwater::plugins
