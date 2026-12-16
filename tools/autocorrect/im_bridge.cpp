#include "im_bridge.h"

#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#ifndef MYSHELL_WASM_LIB
#define MYSHELL_WASM_LIB "libstillwater_wasm.so"
#endif

namespace plugins = stillwater::plugins;

namespace {

template <size_t N>
void copyStr(char (&dst)[N], const std::string &src) {
    if (src.empty()) {
        dst[0] = '\0';
        return;
    }
    const size_t n = std::min(src.size(), N - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

int64_t mtimeNs(const std::string &path) {
    struct stat st{};
    if (path.empty() || ::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

std::string buildStamp() {
    std::string s = std::to_string(mtimeNs(plugins::LanguageConfig::path())) + "/" +
                    std::to_string(mtimeNs(plugins::enabledPath()));
    for (const auto &r : plugins::packageRoots()) s += "/" + std::to_string(mtimeNs(r));
    for (const auto &f : plugins::image::folders()) s += "/" + std::to_string(mtimeNs(f));
    return s;
}

struct SwrApi {
    void *dl = nullptr;
    decltype(&swr_set_cache_dir) set_cache_dir = nullptr;
    decltype(&swr_plugin_load) plugin_load = nullptr;
    decltype(&swr_plugin_free) plugin_free = nullptr;
    decltype(&swr_plugin_init) plugin_init = nullptr;
    decltype(&swr_plugin_last_error) last_error = nullptr;
    decltype(&swr_buf_free) buf_free = nullptr;
    decltype(&swr_out_value) out_value = nullptr;
    decltype(&swr_ime_focus) ime_focus = nullptr;
    decltype(&swr_ime_reset) ime_reset = nullptr;
    decltype(&swr_ime_key) ime_key = nullptr;
    decltype(&swr_ime_surrounding) ime_surrounding = nullptr;
    decltype(&swr_ime_pick) ime_pick = nullptr;
    bool tried = false;
    bool ok = false;

    bool ensure() {
        if (tried) return ok;
        tried = true;
        auto open = [](const char *p) -> void * {
            return p && *p ? ::dlopen(p, RTLD_NOW | RTLD_LOCAL) : nullptr;
        };
        if (::getuid() == ::geteuid()) dl = open(std::getenv("STILLWATER_WASM_LIB"));
        if (!dl) dl = open(MYSHELL_WASM_LIB);
        if (!dl) dl = open("libstillwater_wasm.so");
        if (!dl) {
            std::fprintf(stderr, "[autocorrect] WASM runtime not loaded (%s); WASM IME disabled\n", ::dlerror());
            return false;
        }
        auto loadSym = [&](auto &fn, const char *name) {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(::dlsym(dl, name));
            return fn != nullptr;
        };
        ok = loadSym(set_cache_dir, "swr_set_cache_dir") && loadSym(plugin_load, "swr_plugin_load") &&
             loadSym(plugin_free, "swr_plugin_free") && loadSym(plugin_init, "swr_plugin_init") &&
             loadSym(last_error, "swr_plugin_last_error") && loadSym(buf_free, "swr_buf_free") &&
             loadSym(out_value, "swr_out_value") && loadSym(ime_focus, "swr_ime_focus") &&
             loadSym(ime_reset, "swr_ime_reset") && loadSym(ime_key, "swr_ime_key") &&
             loadSym(ime_surrounding, "swr_ime_surrounding") && loadSym(ime_pick, "swr_ime_pick");
        if (ok) {
            const std::string cache = plugins::cacheDir();
            if (!cache.empty()) set_cache_dir({cache.data(), cache.size()});
        }
        return ok;
    }
};

struct BridgeState {
    std::string defaultDataDir;
    std::string stamp;
    plugins::LanguageConfig cfg;
    plugins::ResolvedInputSource active;
    std::unique_ptr<plugins::SettingsStore> settings;
    plugins::Manifest activeManifest;
    SwrApi swr;
    swr_plugin *plugin = nullptr;
    bool wasmBroken = false;
};

BridgeState &g() {
    static BridgeState s;
    return s;
}

void cbLog(void *, uint32_t level, swr_str msg) {
    const char *tag = level >= 3 ? "err" : level == 2 ? "warn" : "info";
    std::fprintf(stderr, "[ime-wasm:%s] %.*s\n", tag, int(msg.len), msg.ptr ? msg.ptr : "");
}

int32_t cbSettingsGet(void *ctx, swr_str key, swr_out *out) {
    auto *st = static_cast<BridgeState *>(ctx);
    if (!st->settings) return 0;
    const auto v = st->settings->get(std::string_view(key.ptr ? key.ptr : "", key.len));
    if (!v) return 0;
    swr_value sv{};
    switch (v->kind) {
    case plugins::Value::Boolean: sv.kind = SWR_VALUE_BOOLEAN, sv.boolean = v->b ? 1 : 0; break;
    case plugins::Value::Integer: sv.kind = SWR_VALUE_INTEGER, sv.integer = v->i; break;
    case plugins::Value::Number: sv.kind = SWR_VALUE_NUMBER, sv.number = v->n; break;
    case plugins::Value::Text: sv.kind = SWR_VALUE_TEXT, sv.text = {v->s.data(), v->s.size()}; break;
    case plugins::Value::Choice: sv.kind = SWR_VALUE_CHOICE, sv.text = {v->s.data(), v->s.size()}; break;
    }
    st->swr.out_value(out, &sv);
    return 1;
}

void unloadWasm() {
    auto &s = g();
    if (s.plugin && s.swr.plugin_free) s.swr.plugin_free(s.plugin);
    s.plugin = nullptr;
    s.settings.reset();
    s.wasmBroken = false;
}

void loadWasmIfNeeded() {
    auto &s = g();
    unloadWasm();
    if (s.active.imeKind != "wasm" || s.active.imeWasmPath.empty()) return;
    if (!s.swr.ensure()) {
        s.wasmBroken = true;
        return;
    }
    for (const auto &p : plugins::discover()) {
        if (p.manifest.id == s.active.pkgId) {
            s.activeManifest = p.manifest;
            if (!p.manifest.settings.empty()) {
                s.settings = std::make_unique<plugins::SettingsStore>(s.activeManifest, plugins::settingsPath(p.manifest.id));
                s.settings->load();
            }
            break;
        }
    }
    swr_host host{};
    host.struct_size = sizeof(host);
    host.log = cbLog;
    host.settings_get = cbSettingsGet;

    const std::string dataDir = plugins::dataDir(s.active.pkgId);
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.id = {s.active.pkgId.data(), s.active.pkgId.size()};
    cfg.world = SWR_WORLD_IME;
    cfg.wasm_path = {s.active.imeWasmPath.data(), s.active.imeWasmPath.size()};
    cfg.data_dir = {dataDir.data(), dataDir.size()};
    cfg.assets_dir = {s.active.pkgDir.data(), s.active.pkgDir.size()};
    cfg.deadline_ms = 250;
    cfg.slow_ms = 12;

    swr_buf err{};
    s.plugin = s.swr.plugin_load(&cfg, &host, &s, &err);
    if (!s.plugin) {
        std::fprintf(stderr, "[autocorrect] failed to load IME %s: %.*s\n", s.active.id.c_str(), int(err.len),
                     err.ptr ? err.ptr : "");
        s.swr.buf_free(&err);
        s.wasmBroken = true;
        return;
    }
    s.swr.buf_free(&err);
    const swr_status st = s.swr.plugin_init(s.plugin, nullptr, &err);
    if (st != SWR_OK) {
        std::fprintf(stderr, "[autocorrect] IME init failed for %s: %.*s\n", s.active.id.c_str(), int(err.len),
                     err.ptr ? err.ptr : "");
        s.swr.buf_free(&err);
        s.swr.plugin_free(s.plugin);
        s.plugin = nullptr;
        s.wasmBroken = true;
        return;
    }
    s.swr.buf_free(&err);
    std::fprintf(stderr, "[autocorrect] loaded WASM IME: %s (%s)\n", s.active.id.c_str(), s.active.imeWasmPath.c_str());
}

void reloadState() {
    auto &s = g();
    s.stamp = buildStamp();
    s.cfg.load();
    plugins::EnabledList on;
    on.load();
    const auto all = plugins::collectInputSources(plugins::discover(), on);
    s.active = plugins::resolveInputSource(s.cfg.activeInput, all);
    loadWasmIfNeeded();
}

void fillOutcome(void *ud, const swr_ime_outcome *in) {
    auto *out = static_cast<ImBridgeOutcome *>(ud);
    std::memset(out, 0, sizeof(*out));
    if (!in) return;
    out->handled = in->handled != 0;
    out->hasCommit = in->has_commit != 0;
    if (in->has_commit && in->commit.ptr) {
        const size_t n = std::min(in->commit.len, sizeof(out->commit) - 1);
        std::memcpy(out->commit, in->commit.ptr, n);
        out->commit[n] = '\0';
    }
    out->deleteBefore = in->delete_before;
    out->deleteAfter = in->delete_after;
    out->hasPreedit = in->has_preedit != 0;
    if (in->has_preedit && in->preedit_text.ptr) {
        const size_t n = std::min(in->preedit_text.len, sizeof(out->preedit) - 1);
        std::memcpy(out->preedit, in->preedit_text.ptr, n);
        out->preedit[n] = '\0';
    }
    out->preeditCursorBegin = in->preedit_cursor_begin;
    out->preeditCursorEnd = in->preedit_cursor_end;
    out->selected = in->selected;
    const int nc = int(std::min<size_t>(in->n_candidates, IM_BRIDGE_MAX_CANDIDATES));
    out->candidateCount = nc;
    for (int i = 0; i < nc; ++i) {
        if (in->candidates[i].text.ptr) {
            const size_t n = std::min(in->candidates[i].text.len, sizeof(out->candidates[i].text) - 1);
            std::memcpy(out->candidates[i].text, in->candidates[i].text.ptr, n);
            out->candidates[i].text[n] = '\0';
        }
        if (in->candidates[i].annotation.ptr) {
            const size_t n = std::min(in->candidates[i].annotation.len, sizeof(out->candidates[i].annotation) - 1);
            std::memcpy(out->candidates[i].annotation, in->candidates[i].annotation.ptr, n);
            out->candidates[i].annotation[n] = '\0';
        }
    }
}

}  // namespace

extern "C" {

void imBridgeInit(const char *defaultDataDir) {
    g().defaultDataDir = defaultDataDir ? defaultDataDir : "";
    reloadState();
}

void imBridgeFree(void) {
    unloadWasm();
}

bool imBridgePollChanged(void) {
    auto &s = g();
    const std::string next = buildStamp();
    if (next == s.stamp) return false;
    const std::string prevId = s.active.id;
    const std::string prevMode = s.cfg.imeMode;
    const std::string prevWasm = s.active.imeWasmPath;
    reloadState();
    return prevId != s.active.id || prevMode != s.cfg.imeMode || prevWasm != s.active.imeWasmPath;
}

bool imBridgeExternalMode(void) {
    return g().cfg.imeMode == "external";
}

void imBridgeActiveSource(ImBridgeSource *out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    const auto &s = g();
    const auto &a = s.active;
    copyStr(out->id, a.id);
    copyStr(out->locale, a.locale.empty() ? "en_US" : a.locale);
    out->isDefault = a.isDefault;
    out->hasCustomAutocorrect = a.autocorrect.any();
    out->hasWasm = s.plugin != nullptr && !s.wasmBroken;

    const std::string defFreq = s.defaultDataDir.empty() ? "" : s.defaultDataDir + "/en_US.freq";
    const std::string defFixes = s.defaultDataDir.empty() ? "" : s.defaultDataDir + "/fixes.txt";
    const bool isEnglish = a.isDefault || a.locale.empty() || a.locale == "en" ||
                           a.locale.rfind("en_", 0) == 0 || a.locale.rfind("en-", 0) == 0;

    if (a.isDefault) {
        copyStr(out->freqPath, defFreq);
        copyStr(out->fixesPath, defFixes);
    } else {
        const std::string freq = plugins::resolvePackageAsset(a.pkgDir, a.autocorrect.freq);
        const std::string aff = plugins::resolvePackageAsset(a.pkgDir, a.autocorrect.aff);
        const std::string dic = plugins::resolvePackageAsset(a.pkgDir, a.autocorrect.dic);
        const std::string fixes = plugins::resolvePackageAsset(a.pkgDir, a.autocorrect.fixes);
        const std::string kbd = plugins::resolvePackageAsset(a.pkgDir, a.autocorrect.keyboard);
        const bool fallbackEnglish = isEnglish && freq.empty() && dic.empty() && a.imeKind != "wasm";
        copyStr(out->freqPath, fallbackEnglish ? defFreq : freq);
        copyStr(out->affPath, aff);
        copyStr(out->dicPath, dic);
        copyStr(out->fixesPath, (fallbackEnglish && fixes.empty()) ? defFixes : fixes);
        copyStr(out->keyboardPath, kbd);
        for (const auto &rel : a.autocorrect.extraDicts) {
            if (out->extraDicCount >= IM_BRIDGE_MAX_EXTRA_DICS) break;
            const std::string p = plugins::resolvePackageAsset(a.pkgDir, rel);
            if (!p.empty()) copyStr(out->extraDics[out->extraDicCount++], p);
        }
    }
}

void imBridgeFocus(bool active, uint32_t hint, uint32_t purpose) {
    auto &s = g();
    if (!s.plugin) return;
    if (s.swr.ime_focus(s.plugin, active ? 1 : 0, hint, purpose) != SWR_OK) {
        unloadWasm();
        s.wasmBroken = true;
    }
}

void imBridgeReset(void) {
    auto &s = g();
    if (!s.plugin) return;
    if (s.swr.ime_reset(s.plugin) != SWR_OK) {
        unloadWasm();
        s.wasmBroken = true;
    }
}

bool imBridgeKey(uint32_t sym, uint32_t mods, bool pressed, const char *utf8, ImBridgeOutcome *out) {
    auto &s = g();
    if (!s.plugin || !out) return false;
    swr_key_event ev{};
    ev.sym = sym;
    ev.mods = mods;
    ev.pressed = pressed ? 1 : 0;
    if (utf8 && *utf8) ev.text = {utf8, std::strlen(utf8)};
    if (s.swr.ime_key(s.plugin, &ev, fillOutcome, out) != SWR_OK) {
        unloadWasm();
        s.wasmBroken = true;
        return false;
    }
    return true;
}

bool imBridgeSurrounding(const char *text, uint32_t cursor, ImBridgeOutcome *out) {
    auto &s = g();
    if (!s.plugin || !out) return false;
    swr_str st{text ? text : "", text ? std::strlen(text) : 0};
    int32_t has = 0;
    if (s.swr.ime_surrounding(s.plugin, st, cursor, &has, fillOutcome, out) != SWR_OK) {
        unloadWasm();
        s.wasmBroken = true;
        return false;
    }
    return has != 0;
}

bool imBridgePick(uint32_t index, ImBridgeOutcome *out) {
    auto &s = g();
    if (!s.plugin || !out) return false;
    if (s.swr.ime_pick(s.plugin, index, fillOutcome, out) != SWR_OK) {
        unloadWasm();
        s.wasmBroken = true;
        return false;
    }
    return true;
}

}  // extern "C"
