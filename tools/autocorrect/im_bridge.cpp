#include "im_bridge.h"

extern "C" {
#include "dict.h"
#include "utf8.h"
}

#include "plugins/downloads.hpp"
#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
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

// What a source corrects with, as full paths; "" for what it doesn't have.
struct Files {
    std::string freq, aff, dic, fixes, keyboard, rules, corrector;
    std::vector<std::string> extraDicts;
};

Files filesOf(const std::string &dir, const plugins::LanguageAutocorrectDecl &ac) {
    auto at = [&](const std::string &rel) { return plugins::resolvePackageAsset(dir, rel); };
    Files f{at(ac.freq), at(ac.aff), at(ac.dic), at(ac.fixes), at(ac.keyboard), at(ac.rules), at(ac.corrector), {}};
    for (const auto &rel : ac.extraDicts)
        if (std::string p = at(rel); !p.empty()) f.extraDicts.push_back(std::move(p));
    return f;
}

// Whether it came with the system, so that only root could have written it.
bool ofTheSystem(const std::string &dir) {
    const auto roots = plugins::systemRoots();
    return std::any_of(roots.begin(), roots.end(), [&](const std::string &r) { return dir.rfind(r + "/", 0) == 0; });
}

// The default source goes by the system's own English data. So does a pack for English in what it leaves out (a keyboard
// layout alone is one), and one whose corrector was given up (`corrector` false).
Files filesOf(const plugins::ResolvedInputSource &a, bool corrector = true) {
    std::string dir;
    plugins::LanguageAutocorrectDecl ac;
    if (a.isDefault) return plugins::defaultAutocorrect(dir, ac) ? filesOf(dir, ac) : Files{};
    Files f = filesOf(a.pkgDir, a.autocorrect);
    if (!corrector) f.corrector.clear();
    // libhunspell reads these in this process, which sees what is typed: never a stranger's. Theirs go into a corrector
    // (sdk/rust/stillwater-corrector reads them in there).
    if (!(f.dic.empty() && f.aff.empty() && f.extraDicts.empty()) && !ofTheSystem(a.pkgDir)) {
        std::fprintf(stderr, "[autocorrect] %s: its hunspell dictionaries aren't read, as it didn't come with the system\n", a.id.c_str());
        f.dic.clear(), f.aff.clear(), f.extraDicts.clear();
    }
    const bool english = a.locale.empty() || a.locale == "en" || a.locale.rfind("en_", 0) == 0 || a.locale.rfind("en-", 0) == 0;
    if (!english || a.imeKind == "wasm" || !plugins::defaultAutocorrect(dir, ac)) return f;
    const Files d = filesOf(dir, ac);
    if (f.rules.empty()) f.rules = d.rules;
    if (f.keyboard.empty()) f.keyboard = d.keyboard;
    if (f.freq.empty() && f.dic.empty() && f.corrector.empty()) {
        f.freq = d.freq;
        if (f.fixes.empty()) f.fixes = d.fixes;
    }
    return f;
}

// The active source and every file it's made of: a package updated in place
// keeps its id and its folder.
std::string sourceStamp(const plugins::LanguageConfig &cfg, const plugins::ResolvedInputSource &a, const Files &f) {
    std::string s = cfg.imeMode + "/" + a.id + "/" + a.locale + "/" + a.imeKind;
    auto file = [&](const std::string &path) {
        struct stat st{};
        s += "|" + path;
        if (!path.empty() && ::stat(path.c_str(), &st) == 0)
            s += ":" + std::to_string(mtimeNs(path)) + ":" + std::to_string(st.st_size) + ":" + std::to_string(st.st_ino);
    };
    file(a.imeWasmPath);
    for (const std::string *p : {&f.freq, &f.aff, &f.dic, &f.fixes, &f.keyboard, &f.rules, &f.corrector}) file(*p);
    for (const auto &p : f.extraDicts) file(p);
    return s + plugins::downloadsStamp(a.pkgId);  // fetched or removed in Settings
}

struct SwrApi {
    void *dl = nullptr;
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
    decltype(&swr_out_bytes) out_bytes = nullptr;
    decltype(&swr_corrector_check) corrector_check = nullptr;  // null: a runtime from before it
    bool tried = false;
    bool ok = false;

    bool ensure() {
        if (tried) return ok;
        tried = true;
        auto open = [](const char *p) -> void * {
            return p && *p ? ::dlopen(p, RTLD_NOW | RTLD_LOCAL) : nullptr;
        };
#ifdef MYSHELL_DEV_OVERRIDES
        if (::getuid() == ::geteuid()) dl = open(std::getenv("STILLWATER_WASM_LIB"));
#endif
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
        ok = loadSym(plugin_load, "swr_plugin_load") &&
             loadSym(plugin_free, "swr_plugin_free") && loadSym(plugin_init, "swr_plugin_init") &&
             loadSym(last_error, "swr_plugin_last_error") && loadSym(buf_free, "swr_buf_free") &&
             loadSym(out_value, "swr_out_value") && loadSym(ime_focus, "swr_ime_focus") &&
             loadSym(ime_reset, "swr_ime_reset") && loadSym(ime_key, "swr_ime_key") &&
             loadSym(ime_surrounding, "swr_ime_surrounding") && loadSym(ime_pick, "swr_ime_pick") &&
             loadSym(out_bytes, "swr_out_bytes");
        loadSym(corrector_check, "swr_corrector_check");
        // What the compile service made ahead (docs/plugins.md "Compiled plugins"): compiling a pack here costs time and memory.
        decltype(&swr_set_compiled_dir) compiledDir = nullptr;
        constexpr std::string_view kCompiled = "/var/cache/stillwater-wasm";
        if (loadSym(compiledDir, "swr_set_compiled_dir")) compiledDir({kCompiled.data(), kCompiled.size()});
        return ok;
    }
};

struct BridgeState {
    std::string stamp, source;  // buildStamp(), sourceStamp() of what is loaded
    plugins::LanguageConfig cfg;
    plugins::ResolvedInputSource active;
    Files files;  // the active source's
    std::unique_ptr<plugins::SettingsStore> settings;
    plugins::Manifest activeManifest;
    SwrApi swr;
    swr_plugin *plugin = nullptr;
    bool wasmBroken = false;
    swr_plugin *corrector = nullptr;
    int failed = 0;             // the corrector, in a row
    bool correctorOff = false;  // it failed too often, or never started: until the source changes
};

constexpr int kMaxFailures = 3;
constexpr uint32_t kCheckMs = 100, kSlowCheckMs = 20;
constexpr uint32_t kStartMs = 3000;  // to read its words in

BridgeState &g() {
    static BridgeState s;
    return s;
}

void cbLog(void *, uint32_t level, swr_str msg) {
    // Dropped by default: a WASM IME sees keystrokes and surrounding text.
#ifdef MYSHELL_DEV_OVERRIDES
    if (::getuid() == ::geteuid() && std::getenv("STILLWATER_IME_LOG")) {
        const char *tag = level >= 3 ? "err" : level == 2 ? "warn" : "info";
        std::fprintf(stderr, "[ime-wasm:%s] %.*s\n", tag, int(msg.len), msg.ptr ? msg.ptr : "");
    }
#else
    (void)level;
    (void)msg;
#endif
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

// lexicon.*: the dictionary this process has loaded (dict.c), and our own engine over it.
struct Reader {
    swr_bytes in;
    size_t at = 0;
    uint32_t u32() {
        uint32_t v = 0;
        if (at + 4 <= in.len) std::memcpy(&v, in.ptr + at, 4);
        at += 4;
        return v;
    }
    std::string text() {
        const uint32_t n = u32();
        std::string s;
        if (at <= in.len && n <= in.len - at) s.assign(reinterpret_cast<const char *>(in.ptr) + at, n);
        at += n;
        return s;
    }
};
void put(std::string &b, const void *p, size_t n) { b.append(static_cast<const char *>(p), n); }
void putText(std::string &b, const char *s) {
    const uint32_t n = uint32_t(std::strlen(s));
    put(b, &n, 4);
    b += s;
}
void putF32(std::string &b, double v) {
    const float f = float(v);
    put(b, &f, 4);
}

int32_t cbLexicon(void *ctx, uint32_t op, swr_bytes in, swr_out *out) {
    auto *st = static_cast<BridgeState *>(ctx);
    Reader r{in};
    std::string b;
    int32_t result = 0;
    const uint32_t first = op == SWR_LEXICON_NEAREST || op == SWR_LEXICON_STANDARD ? r.u32() : 0;
    const std::string word = r.text();
    if (word.empty() || word.size() >= SUGGESTION_MAX_WORD || word.find('\0') != std::string::npos) return op == SWR_LEXICON_STANDARD;
    switch (op) {
    case SWR_LEXICON_CONTAINS: return dictIsWord(word.c_str()) ? 1 : 0;
    case SWR_LEXICON_PROBABILITY: {
        char key[SUGGESTION_MAX_WORD];
        const int i = dictEncode(word.c_str(), key, sizeof key) ? dictFind(key) : -1;
        if (i < 0) return 0;
        putF32(b, dictLogProb(i));
        result = 1;
        break;
    }
    case SWR_LEXICON_NEAREST: {
        NearWord near[CORRECTOR_MAX_NEAREST];
        const int n = correctorNearest(word.c_str(), near, int(std::min<uint32_t>(first, CORRECTOR_MAX_NEAREST)));
        for (int i = 0; i < n; ++i) putText(b, near[i].word), putF32(b, near[i].logProb), putF32(b, near[i].cost), putF32(b, near[i].confidence);
        break;
    }
    case SWR_LEXICON_STANDARD: {
        const CheckRequest req{"", word.c_str(), "", first != 0};
        Verdict v;
        correctorCheck(&req, &v);
        if (v.known) return 1;
        for (int i = 0; i < std::min(v.count, MAX_SUGGESTIONS); ++i) putText(b, v.suggestions[i].text), putF32(b, v.suggestions[i].confidence);
        break;
    }
    default: return -1;
    }
    st->swr.out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
    return result;
}

// A part of the active package, loaded and started; null with a message.
swr_plugin *start(const char *what, uint32_t world, const std::string &wasm, uint32_t deadlineMs, uint32_t slowMs) {
    auto &s = g();
    if (!s.swr.ensure()) return nullptr;
    if (s.activeManifest.id != s.active.pkgId) {
        for (const auto &p : plugins::discover()) {
            if (p.manifest.id != s.active.pkgId) continue;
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
    if (world == SWR_WORLD_CORRECTOR) host.lexicon = cbLexicon;

    const std::string dataDir = plugins::dataDir(s.active.pkgId), downloadsDir = plugins::downloadsDir(s.active.pkgId);
    swr_plugin_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.id = {s.active.pkgId.data(), s.active.pkgId.size()};
    cfg.world = world;
    cfg.wasm_path = {wasm.data(), wasm.size()};
    cfg.data_dir = {dataDir.data(), dataDir.size()};
    cfg.assets_dir = {s.active.pkgDir.data(), s.active.pkgDir.size()};
    cfg.deadline_ms = deadlineMs;
    cfg.slow_ms = slowMs;
    cfg.downloads_dir = {downloadsDir.data(), downloadsDir.size()};

    swr_buf err{};
    swr_plugin *p = s.swr.plugin_load(&cfg, &host, &s, &err);
    const char *failed = p ? "init failed" : "failed to load";
    if (p && s.swr.plugin_init(p, nullptr, &err) == SWR_OK) {
        s.swr.buf_free(&err);
        std::fprintf(stderr, "[autocorrect] loaded %s: %s (%s)\n", what, s.active.id.c_str(), wasm.c_str());
        return p;
    }
    std::fprintf(stderr, "[autocorrect] %s %s: %s: %.*s\n", what, s.active.id.c_str(), failed, int(err.len), err.ptr ? reinterpret_cast<const char *>(err.ptr) : "");
    s.swr.buf_free(&err);
    if (p) s.swr.plugin_free(p);
    return nullptr;
}

void unloadCorrector() {
    auto &s = g();
    if (s.corrector) s.swr.plugin_free(s.corrector);
    s.corrector = nullptr;
}

void unloadWasm() {
    auto &s = g();
    if (s.plugin && s.swr.plugin_free) s.swr.plugin_free(s.plugin);
    s.plugin = nullptr;
    s.wasmBroken = false;
}

void loadWasmIfNeeded() {
    auto &s = g();
    unloadWasm();
    if (s.active.imeKind != "wasm" || s.active.imeWasmPath.empty()) return;
    s.plugin = start("WASM IME", SWR_WORLD_IME, s.active.imeWasmPath, 250, 12);
    s.wasmBroken = !s.plugin;
}

// What a pack may have put in the text: letters and marks of any script, spaces, punctuation; no
// controls, line breaks, or marks that turn the direction of what follows.
bool plainText(const swr_str &t) {
    if (!t.ptr || !t.len || t.len >= SUGGESTION_MAX_WORD) return false;
    const std::string s(t.ptr, t.len);
    if (s.front() == ' ' || s.back() == ' ') return false;
    for (size_t i = 0, n; i < s.size(); i += n) {
        const uint32_t c = utf8At(s.c_str() + i, &n);
        if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0xfffd || (c >= 0x200e && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x206f) || c == 0xfeff || (c >= 0xe000 && c <= 0xf8ff) || c >= 0xe0000)
            return false;
    }
    return true;
}

struct Answer {
    const char *word;
    Verdict *v;
};
void cbVerdict(void *ud, int32_t known, const swr_check_suggestion *in, size_t n) {
    const Answer &a = *static_cast<Answer *>(ud);
    Verdict &v = *a.v;
    v.known = known != 0;
    v.count = 0;
    for (size_t i = 0; !v.known && i < n && v.count < MAX_SUGGESTIONS; ++i) {
        if (!plainText(in[i].text)) continue;
        const std::string text(in[i].text.ptr, in[i].text.len);
        bool again = text == a.word;
        for (int k = 0; k < v.count; ++k) again |= text == v.suggestions[k].text;
        if (again) continue;
        auto &out = v.suggestions[v.count++];
        std::memcpy(out.text, text.c_str(), text.size() + 1);
        out.confidence = std::isfinite(in[i].confidence) ? std::clamp(double(in[i].confidence), 0.0, 1.0) : 0.0;
    }
}

// Whether the active source is another one now, or was updated.
bool reloadState() {
    auto &s = g();
    s.stamp = buildStamp();
    s.cfg.load();
    plugins::EnabledList on;
    on.load();
    const auto all = plugins::collectInputSources(plugins::discover(), on);
    s.active = plugins::resolveInputSource(s.cfg.activeInput, all);
    s.files = filesOf(s.active);
    std::string source = sourceStamp(s.cfg, s.active, s.files);
    if (source == s.source) return false;
    s.source = std::move(source);
    unloadCorrector();
    s.failed = 0;
    s.correctorOff = false;
    s.settings.reset();
    s.activeManifest = {};
    loadWasmIfNeeded();
    return true;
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

void imBridgeInit(void) {
    reloadState();
}

void imBridgeFree(void) {
    unloadCorrector();
    unloadWasm();
    g().source.clear();
}

bool imBridgePollChanged(void) {
    auto &s = g();
    if (buildStamp() == s.stamp && sourceStamp(s.cfg, s.active, s.files) == s.source) return false;
    return reloadState();
}

bool imBridgeWasmLive(void) {
    return g().plugin != nullptr && !g().wasmBroken;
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

    const Files f = s.correctorOff ? filesOf(a, false) : s.files;
    copyStr(out->freqPath, f.freq);
    copyStr(out->affPath, f.aff);
    copyStr(out->dicPath, f.dic);
    copyStr(out->fixesPath, f.fixes);
    copyStr(out->keyboardPath, f.keyboard);
    copyStr(out->rulesPath, f.rules);
    for (const auto &p : f.extraDicts)
        if (out->extraDicCount < IM_BRIDGE_MAX_EXTRA_DICS) copyStr(out->extraDics[out->extraDicCount++], p);
    out->hasCorrector = !f.corrector.empty();
}

bool imBridgeCorrector(bool on) {
    auto &s = g();
    if (!on || s.files.corrector.empty()) {
        unloadCorrector();
        return false;
    }
    if (s.corrector) return true;
    if (s.correctorOff) return false;
    if (s.swr.ensure() && !s.swr.corrector_check) std::fprintf(stderr, "[autocorrect] the plugin runtime is too old for a corrector\n");
    else s.corrector = start("corrector", SWR_WORLD_CORRECTOR, s.files.corrector, kStartMs, kSlowCheckMs);
    s.correctorOff = !s.corrector;
    return s.corrector != nullptr;
}

bool imBridgeCorrectorLive(void) { return !g().files.corrector.empty() && !g().correctorOff; }

void imBridgeCheck(const CheckRequest *req, Verdict *v) {
    auto &s = g();
    v->known = true;
    v->count = 0;
    if (!imBridgeCorrector(true)) return;  // started afresh after it failed
    auto str = [](const char *t) { return swr_str{t, std::strlen(t)}; };
    const swr_check_request r{str(s.active.autocorrect.context ? req->before : ""), str(req->word), str(req->after), req->sentenceStart};
    Answer a{req->word, v};
    if (s.swr.corrector_check(s.corrector, &r, kCheckMs, cbVerdict, &a) == SWR_OK) {
        s.failed = 0;
        return;
    }
    v->known = true;
    v->count = 0;
    // (Not the runtime's message: what a plugin panics with may hold what was typed.)
    std::fprintf(stderr, "[autocorrect] corrector %s failed or took over %u ms (%d of %d)\n", s.active.id.c_str(), kCheckMs, ++s.failed, kMaxFailures);
    unloadCorrector();
    if (s.failed < kMaxFailures) return;
    s.correctorOff = true;
    std::fprintf(stderr, "[autocorrect] corrector %s is off until its package changes\n", s.active.id.c_str());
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
