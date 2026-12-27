// ime-test: tests WASM IME plugins via im_bridge + libstillwater_wasm.so,
// active-source / external-IME config switching, and custom UTF-8 lexicon +
// keyboard adjacency configuration in dict.c / corrector.c.
//
//   ime-test     (exit status = number of failed checks)
#define _POSIX_C_SOURCE 200809L
#include "../corrector.h"
#include "../dict.h"
#include "../decide.h"
#include "../fixes.h"
#include "../im_bridge.h"
#include "../rules.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_failed = 0;

#define CHECK(cond, fmt, ...)                                                   \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL [%s:%d]: " fmt "\n", __func__, __LINE__,      \
                    ##__VA_ARGS__);                                             \
            g_failed++;                                                         \
        }                                                                       \
    } while (0)

static void mkdirs(const char *path) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static bool writeTextFile(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs(content, f);
    fclose(f);
    return true;
}

static int runShell(const char *cmd) {
    return system(cmd);
}

static void testWasmImeAndModeSwitch(const char *root) {
    char cfgDir[512], dataDir[512], cacheDir[512], pkgDst[768], defDir[512];
    snprintf(cfgDir, sizeof(cfgDir), "%s/cfg/stillwater", root);
    snprintf(dataDir, sizeof(dataDir), "%s/data/stillwater/plugins", root);
    snprintf(cacheDir, sizeof(cacheDir), "%s/cache", root);
    snprintf(pkgDst, sizeof(pkgDst), "%s/org.example.lang.ime-starter", dataDir);
    snprintf(defDir, sizeof(defDir), "%s/default-data", root);
    mkdirs(cfgDir);
    mkdirs(dataDir);
    mkdirs(cacheDir);
    mkdirs(defDir);

    char cpCmd[2048];
    snprintf(cpCmd, sizeof(cpCmd), "cp -r '%s' '%s'", IME_STARTER_OUT_DIR, pkgDst);
    CHECK(runShell(cpCmd) == 0, "copy starter IME package (%s -> %s)", IME_STARTER_OUT_DIR, pkgDst);

    char cfgHome[512], dataHome[512];
    snprintf(cfgHome, sizeof(cfgHome), "%s/cfg", root);
    snprintf(dataHome, sizeof(dataHome), "%s/data", root);
    setenv("HOME", root, 1);
    setenv("XDG_CONFIG_HOME", cfgHome, 1);
    setenv("XDG_DATA_HOME", dataHome, 1);
    setenv("XDG_CACHE_HOME", cacheDir, 1);

    char pluginsJson[768], langJson[768];
    snprintf(pluginsJson, sizeof(pluginsJson), "%s/plugins.json", cfgDir);
    snprintf(langJson, sizeof(langJson), "%s/languages.json", cfgDir);

    CHECK(writeTextFile(pluginsJson,
                        "{\"enabled\":{\"org.example.lang.ime-starter\":{\"permissions\":[]}}}\n"),
          "write plugins.json");
    CHECK(writeTextFile(langJson,
                        "{\"uiLanguage\":\"default\",\"imeMode\":\"stillwater\","
                        "\"activeInput\":\"org.example.lang.ime-starter/starter-romaji\"}\n"),
          "write languages.json");

    imBridgeInit();

    CHECK(!imBridgeExternalMode(), "expected stillwater IME mode initially");

    ImBridgeSource src;
    imBridgeActiveSource(&src);
    CHECK(strcmp(src.id, "org.example.lang.ime-starter/starter-romaji") == 0,
          "active source id got '%s'", src.id);
    CHECK(strcmp(src.locale, "ja_JP") == 0, "active locale got '%s'", src.locale);
    CHECK(src.hasWasm, "expected hasWasm=true on starter-romaji");

    imBridgeFocus(true, 0, 0);

    ImBridgeOutcome out;
    CHECK(imBridgeKey('k', 0, true, "k", &out), "expected 'k' press handled");
    CHECK(out.handled && out.hasPreedit && strcmp(out.preedit, "k") == 0,
          "expected preedit 'k', got has=%d '%s'", out.hasPreedit, out.preedit);

    CHECK(imBridgeKey('k', 0, false, "k", &out) && !out.handled,
          "expected 'k' release ignored by IME (handled=%d)", out.handled);

    CHECK(imBridgeKey('a', 0, true, "a", &out), "expected 'a' press handled");
    CHECK(out.handled && out.hasPreedit && strcmp(out.preedit, "か") == 0,
          "expected preedit 'か', got '%s'", out.preedit);
    CHECK(out.candidateCount == 3, "expected 3 candidates for 'ka', got %d", out.candidateCount);
    if (out.candidateCount >= 3) {
        CHECK(strcmp(out.candidates[0].text, "か") == 0, "cand[0] '%s'", out.candidates[0].text);
        CHECK(strcmp(out.candidates[1].text, "カ") == 0, "cand[1] '%s'", out.candidates[1].text);
        CHECK(strcmp(out.candidates[2].text, "課") == 0, "cand[2] '%s'", out.candidates[2].text);
    }

    CHECK(imBridgePick(1, &out), "expected pick(1) handled");
    CHECK(out.hasCommit && strcmp(out.commit, "カ") == 0,
          "expected commit 'カ', got has=%d '%s'", out.hasCommit, out.commit);

    // Verify reset drops pending romaji buffer ('k' + reset + 'a' -> 'あ', not 'か')
    // Another package installed or updated mid-word leaves the composition alone; the source's
    // own file updated in place (same id, same folder) loads it anew.
    char pluginsDir[1200], wasmFile[1400];
    snprintf(pluginsDir, sizeof(pluginsDir), "%.900s", pkgDst);
    if (strrchr(pluginsDir, '/')) *strrchr(pluginsDir, '/') = '\0';
    snprintf(wasmFile, sizeof(wasmFile), "%.1200s/ime.wasm", pkgDst);
    CHECK(imBridgeKey('k', 0, true, "k", &out), "expected 'k' before another package's change");
    struct timespec later[2] = {{.tv_sec = time(NULL) + 5}, {.tv_sec = time(NULL) + 5}};
    CHECK(utimensat(AT_FDCWD, pluginsDir, later, 0) == 0, "touch %s", pluginsDir);
    CHECK(!imBridgePollChanged(), "another package's change is not this source's");
    CHECK(imBridgeKey('a', 0, true, "a", &out) && strcmp(out.preedit, "か") == 0,
          "composition lost to another package's change: '%s'", out.preedit);
    CHECK(utimensat(AT_FDCWD, wasmFile, later, 0) == 0, "touch %s", wasmFile);
    CHECK(imBridgePollChanged(), "expected the source's own update noticed");
    CHECK(imBridgeWasmLive(), "expected the updated input method running");

    CHECK(imBridgeKey('k', 0, true, "k", &out), "expected 'k' before reset handled");
    imBridgeReset();
    CHECK(imBridgeKey('a', 0, true, "a", &out), "expected 'a' after reset handled");
    CHECK(out.hasPreedit && strcmp(out.preedit, "あ") == 0,
          "expected preedit 'あ' after reset, got '%s'", out.preedit);
    imBridgeReset();

    // Switch to external IME mode (Fcitx5/IBus handoff) and verify poll picks it up.
    struct timespec ts[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
    CHECK(writeTextFile(langJson,
                        "{\"uiLanguage\":\"default\",\"imeMode\":\"external\","
                        "\"activeInput\":\"org.example.lang.ime-starter/starter-romaji\"}\n"),
          "write external mode languages.json");
    // Bump mtime explicitly by +2s so nanosecond stamps never tie.
    struct stat st;
    if (stat(langJson, &st) == 0) {
        ts[0].tv_sec = st.st_mtim.tv_sec + 2;
        ts[0].tv_nsec = st.st_mtim.tv_nsec;
        ts[1] = ts[0];
        utimensat(-1, langJson, ts, 0);
    }
    CHECK(imBridgePollChanged(), "expected imBridgePollChanged() == true after mode update");
    CHECK(imBridgeExternalMode(), "expected imBridgeExternalMode() == true in external mode");

    imBridgeFree();
}

static void testCustomUtf8DictAndKeyboard(const char *root) {
    char dictDir[512], freqPath[768], extraDicPath[768], kbPath[768];
    snprintf(dictDir, sizeof(dictDir), "%s/utf8dict", root);
    snprintf(freqPath, sizeof(freqPath), "%s/fr.freq", dictDir);
    snprintf(extraDicPath, sizeof(extraDicPath), "%s/extra.dic", dictDir);
    snprintf(kbPath, sizeof(kbPath), "%s/keyboard.json", dictDir);
    mkdirs(dictDir);

    CHECK(writeTextFile(freqPath,
                        "bonjour 950000\n"
                        "café 800000\n"
                        "déjà 700000\n"
                        "élève 650000\n"),
          "write fr.freq");
    CHECK(writeTextFile(extraDicPath, "1\ncrème\n"), "write extra.dic");
    CHECK(writeTextFile(kbPath,
                        "{\n"
                        "  \"rows\": [\"azertyuiop\", \"qsdfghjklm\", \"wxcvbn\"],\n"
                        "  \"offsets\": [0.0, 0.25, 0.75],\n"
                        "  \"soundAlike\": [\"fv\", \"bp\"]\n"
                        "}\n"),
          "write keyboard.json");

    const char *extraDics[2] = {extraDicPath, NULL};
    DictConfig cfg = {0};
    cfg.freqPath = freqPath;
    cfg.extraDics = extraDics;
    rulesLoad(NULL);

    CHECK(dictInitWithConfig(&cfg), "dictInitWithConfig failed");
    CHECK(dictIsWord("café"), "expected UTF-8 word 'café' valid");
    CHECK(dictIsWord("déjà"), "expected UTF-8 word 'déjà' valid");
    CHECK(dictIsWord("crème"), "expected extra.dic UTF-8 word 'crème' valid");
    CHECK(!dictIsWord("bonjiur"), "expected typo 'bonjiur' invalid");

    correctorSetKeyboard(kbPath);
    char fixed[128] = {0};
    CHECK(correctTypedWord("bonjiur", false, fixed, sizeof(fixed)),
          "expected 'bonjiur' to autocorrect");
    CHECK(strcmp(fixed, "bonjour") == 0, "expected 'bonjour', got '%s'", fixed);

    correctorSetKeyboard(NULL);
    dictFree();
}

static void testEnglishKeyboardOnlyFallback(const char *root) {
    char cfgDir[512], dataDir[512];
    char enPkg[768], enAc[800], frPkg[768], frAc[800];
    snprintf(cfgDir, sizeof(cfgDir), "%s/cfg/stillwater", root);
    snprintf(dataDir, sizeof(dataDir), "%s/data/stillwater/plugins", root);
    snprintf(enPkg, sizeof(enPkg), "%s/org.example.lang.en-kb", dataDir);
    snprintf(enAc, sizeof(enAc), "%s/ac", enPkg);
    snprintf(frPkg, sizeof(frPkg), "%s/org.example.lang.fr-kb", dataDir);
    snprintf(frAc, sizeof(frAc), "%s/ac", frPkg);
    mkdirs(cfgDir);
    mkdirs(enAc);
    mkdirs(frAc);

    char path[1024];
    snprintf(path, sizeof(path), "%s/keyboard.json", enAc);
    CHECK(writeTextFile(path, "{\"rows\":[\"qwertyuiop\",\"asdfghjkl\",\"zxcvbnm\"]}\n"), "write en keyboard");
    snprintf(path, sizeof(path), "%s/manifest.json", enPkg);
    CHECK(writeTextFile(path,
                        "{\"id\":\"org.example.lang.en-kb\",\"name\":\"English\",\"version\":\"1.0.0\","
                        "\"sdk\":\"1\",\"contributes\":{\"languages\":[{\"locale\":\"en_US\","
                        "\"nativeName\":\"English\",\"direction\":\"ltr\",\"inputs\":[{\"id\":\"us-qwerty\","
                        "\"title\":\"English (US)\",\"badge\":\"EN\",\"xkb\":{\"layout\":\"us\"},"
                        "\"ime\":{\"kind\":\"none\"},\"autocorrect\":{\"keyboard\":\"ac/keyboard.json\"}}]}]}}\n"),
          "write en manifest");

    snprintf(path, sizeof(path), "%s/keyboard.json", frAc);
    CHECK(writeTextFile(path, "{\"rows\":[\"azertyuiop\",\"qsdfghjklm\",\"wxcvbn\"]}\n"), "write fr keyboard");
    snprintf(path, sizeof(path), "%s/manifest.json", frPkg);
    CHECK(writeTextFile(path,
                        "{\"id\":\"org.example.lang.fr-kb\",\"name\":\"French\",\"version\":\"1.0.0\","
                        "\"sdk\":\"1\",\"contributes\":{\"languages\":[{\"locale\":\"fr_FR\","
                        "\"nativeName\":\"Français\",\"direction\":\"ltr\",\"inputs\":[{\"id\":\"fr-azerty\","
                        "\"title\":\"French\",\"badge\":\"FR\",\"xkb\":{\"layout\":\"fr\"},"
                        "\"ime\":{\"kind\":\"none\"},\"autocorrect\":{\"keyboard\":\"ac/keyboard.json\"}}]}]}}\n"),
          "write fr manifest");

    char pluginsJson[768], langJson[768];
    snprintf(pluginsJson, sizeof(pluginsJson), "%s/plugins.json", cfgDir);
    snprintf(langJson, sizeof(langJson), "%s/languages.json", cfgDir);
    CHECK(writeTextFile(pluginsJson,
                        "{\"enabled\":{\"org.example.lang.en-kb\":{\"permissions\":[]},"
                        "\"org.example.lang.fr-kb\":{\"permissions\":[]}}}\n"),
          "write fallback plugins.json");
    CHECK(writeTextFile(langJson,
                        "{\"uiLanguage\":\"default\",\"imeMode\":\"stillwater\","
                        "\"activeInput\":\"org.example.lang.en-kb/us-qwerty\"}\n"),
          "write en languages.json");

    imBridgeInit();
    ImBridgeSource src;
    imBridgeActiveSource(&src);
    CHECK(strcmp(src.id, "org.example.lang.en-kb/us-qwerty") == 0, "en active id '%s'", src.id);
    CHECK(strstr(src.freqPath, "en_US.freq") != NULL, "expected fallback en_US.freq, got '%s'", src.freqPath);
    CHECK(strstr(src.fixesPath, "fixes.txt") != NULL, "expected fallback fixes.txt, got '%s'", src.fixesPath);
    CHECK(strstr(src.keyboardPath, "keyboard.json") != NULL, "expected keyboard.json, got '%s'", src.keyboardPath);
    CHECK(strstr(src.rulesPath, "rules.json") != NULL, "expected fallback rules.json, got '%s'", src.rulesPath);

    CHECK(writeTextFile(langJson,
                        "{\"uiLanguage\":\"default\",\"imeMode\":\"stillwater\","
                        "\"activeInput\":\"org.example.lang.fr-kb/fr-azerty\"}\n"),
          "write fr languages.json");
    struct stat st;
    if (stat(langJson, &st) == 0) {
        struct timespec ts[2] = {{st.st_mtim.tv_sec + 2, st.st_mtim.tv_nsec},
                                 {st.st_mtim.tv_sec + 2, st.st_mtim.tv_nsec}};
        utimensat(-1, langJson, ts, 0);
    }
    CHECK(imBridgePollChanged(), "expected poll changed to fr-azerty");
    imBridgeActiveSource(&src);
    CHECK(strcmp(src.id, "org.example.lang.fr-kb/fr-azerty") == 0, "fr active id '%s'", src.id);
    CHECK(src.freqPath[0] == '\0', "expected no English freq fallback for fr_FR, got '%s'", src.freqPath);
    CHECK(src.rulesPath[0] == '\0', "expected no English rules for fr_FR, got '%s'", src.rulesPath);
    CHECK(src.fixesPath[0] == '\0', "expected no English fixes fallback for fr_FR, got '%s'", src.fixesPath);
    CHECK(strstr(src.keyboardPath, "keyboard.json") != NULL, "expected fr keyboard.json, got '%s'", src.keyboardPath);

    imBridgeFree();
}

// `want`: the text in front of the cursor after `text` was typed; NULL: left as it is.
static void corrects(const char *text, const char *want) {
    char got[512];
    CompletedWord w;
    Decision d = {0};
    snprintf(got, sizeof(got), "%s", text);
    if (findCompletedWord(text, strlen(text), &w)) {
        decideWord(text, &w, 0, TI3_CONTENT_PURPOSE_NORMAL, &d);
        if (d.replace) snprintf(got + w.start, sizeof(got) - w.start, "%s", d.replacement);
    }
    CHECK(strcmp(got, want ? want : text) == 0, "[%s] -> [%s], not [%s]", text, got, want ? want : text);
}
static Verdict asked(const char *before, const char *word) {
    Verdict v;
    const CheckRequest req = {.before = before, .word = word, .after = " ", .sentenceStart = !*before};
    imBridgeCheck(&req, &v);
    return v;
}
static double msSince(struct timespec t) {
    struct timespec n;
    clock_gettime(CLOCK_MONOTONIC, &n);
    return (double)(n.tv_sec - t.tv_sec) * 1e3 + (double)(n.tv_nsec - t.tv_nsec) / 1e6;
}

// A pack's own corrector (sdk/examples/corrector-starter, built with its
// faults): German's compounds, what it is told, and what becomes of one that
// misbehaves.
static void testCorrector(const char *root) {
    char dir[768], cmd[2400], path[1024], dataDir[900];
    snprintf(dir, sizeof(dir), "%s/data/stillwater/plugins/org.example.lang.corrector-starter", root);
    snprintf(cmd, sizeof(cmd), "cp -r '%s' '%s'", CORRECTOR_STARTER_OUT_DIR, dir);
    CHECK(runShell(cmd) == 0, "copy the corrector package (%s)", CORRECTOR_STARTER_OUT_DIR);
    snprintf(path, sizeof(path), "%s/cfg/stillwater/plugins.json", root);
    CHECK(writeTextFile(path, "{\"enabled\":{\"org.example.lang.corrector-starter\":{\"permissions\":[]}}}\n"), "write plugins.json");
    snprintf(path, sizeof(path), "%s/cfg/stillwater/languages.json", root);
    CHECK(writeTextFile(path, "{\"imeMode\":\"stillwater\",\"activeInput\":\"org.example.lang.corrector-starter/de-qwertz\"}\n"),
          "write languages.json");
    imBridgeInit();
    ImBridgeSource src;
    imBridgeActiveSource(&src);
    CHECK(src.hasCorrector && strstr(src.freqPath, "de.freq"), "corrector %d, freq '%s'", src.hasCorrector, src.freqPath);
    rulesLoad(src.rulesPath);
    snprintf(path, sizeof(path), "%s/personal.dic", root);
    CHECK(writeTextFile(path, "Haustur\n"), "write personal.dic");
    const char *lists[] = {NULL, NULL};
    DictConfig cfg = {.freqPath = src.freqPath, .wordLists = lists};
    CHECK(dictInitWithConfig(&cfg), "load de.freq");
    correctorSetKeyboard(src.keyboardPath);
    corrects("Die Haustür ", "Die Haustür ");  // the host's own engine: it can't know
    corrects("Die Haustur ", NULL);
    CHECK(imBridgeCorrector(true), "the corrector didn't start");
    decideSetCheck(imBridgeCheck);

    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    corrects("Die Haustür ", NULL);
    corrects("Die Haustur ", "Die Haustür ");
    corrects("Der Arbeitspltaz ", "Der Arbeitsplatz ");
    corrects("wir sind ncht ", "wir sind nicht ");
    corrects("Die Srtaße ", "Die Straße ");
    corrects("Ich glaube, das ", "Ich glaube, dass ");
    corrects("Ich sehe, das ", NULL);
    corrects("Ich glaube, z.B. das ", NULL);
    fprintf(stderr, "corrector: 8 words in %.1f ms\n", msSince(t));

    // What it is told: the sentence, not what came before it, and only if it asks.
    Decision d;
    CompletedWord w;
    const char *text = "Geheim. Wir tells ";
    CHECK(findCompletedWord(text, strlen(text), &w), "no word in '%s'", text);
    decideWord(text, &w, 0, 0, &d);
    CHECK(d.offerCount == 1 && strcmp(d.offers[0], "Wir | |false") == 0, "it was told '%s'", d.offers[0]);
    // What it says: only plain text, only what differs, any number for a confidence.
    Verdict v = asked("Wir ", "junks");
    CHECK(!v.known && v.count == 1 && strcmp(v.suggestions[0].text, "rest") == 0 && v.suggestions[0].confidence == 0.0,
          "junk got through: %d, '%s' %f", v.count, v.suggestions[0].text, v.suggestions[0].confidence);
    // A word of the person's own isn't asked about.
    lists[0] = path;
    CHECK(dictInitWithConfig(&cfg), "reload with a personal word");
    corrects("Die Haustur ", NULL);
    lists[0] = NULL;
    CHECK(dictInitWithConfig(&cfg), "reload");

    // Failing leaves the word alone, and it goes on after.
    v = asked("Wir ", "traps");
    CHECK(v.known && imBridgeCorrectorLive(), "one trap");
    clock_gettime(CLOCK_MONOTONIC, &t);
    v = asked("Wir ", "hangs");
    CHECK(v.known && imBridgeCorrectorLive() && msSince(t) < 1000, "a hang: %.0f ms", msSince(t));
    corrects("Die Haustur ", "Die Haustür ");
    // Three in a row: off, until its package changes.
    for (int i = 0; i < 3; ++i) asked("Wir ", "traps");
    CHECK(!imBridgeCorrectorLive() && !imBridgeCorrector(true), "expected it off after three failures");
    v = asked("Wir ", "ncht");
    CHECK(v.known, "expected no answer once off");
    decideSetCheck(NULL);
    corrects("wir sind ncht ", "wir sind nicht ");  // ours
    snprintf(path, sizeof(path), "%.900s/corrector.wasm", dir);
    struct timespec later[2] = {{.tv_sec = time(NULL) + 9}, {.tv_sec = time(NULL) + 9}};
    CHECK(utimensat(AT_FDCWD, path, later, 0) == 0 && imBridgePollChanged() && imBridgeCorrector(true), "expected it on again after an update");

    snprintf(dataDir, sizeof(dataDir), "%s/data/stillwater/plugin-data/org.example.lang.corrector-starter", root);
    CHECK(access(dataDir, F_OK) != 0, "a corrector got a storage folder: %s", dataDir);
    imBridgeFree();
    dictFree();
    rulesLoad(NULL);
}

// The English pack (packages/lang-en-us/build.sh): all its own, inside WASM, and the same answers as the built-in's; the
// lists a person installed count there too; the built-in takes over when it can't go on.
#define SAMPLE 400
static void testEnglishPack(const char *root) {
    char dir[768], cmd[2400], path[1100], user[700];
    snprintf(dir, sizeof(dir), "%s/data/stillwater/plugins/dev.stillwater.lang.en-us", root);
    snprintf(cmd, sizeof(cmd), "cp -r '%s' '%s'", PACKS_DIR "/dev.stillwater.lang.en-us", dir);
    CHECK(runShell(cmd) == 0, "copy the English pack (%s)", PACKS_DIR);
    snprintf(path, sizeof(path), "%s/cfg/stillwater/plugins.json", root);
    CHECK(writeTextFile(path, "{\"enabled\":{\"dev.stillwater.lang.en-us\":{\"permissions\":[]}}}\n"), "write plugins.json");
    snprintf(path, sizeof(path), "%s/cfg/stillwater/languages.json", root);
    CHECK(writeTextFile(path, "{\"activeInput\":\"default\"}\n"), "write languages.json");
    snprintf(user, sizeof(user), "%s/lists/dicts", root);
    mkdirs(user);
    snprintf(path, sizeof(path), "%s/some.dic", user);
    CHECK(writeTextFile(path, "1\nzyxomatosis\n"), "write some.dic");
    snprintf(user, sizeof(user), "%s/lists", root);

    // The built-in: words with two letters swapped, and what it says of them.
    ImBridgeSource src;
    imBridgeInit();
    imBridgeActiveSource(&src);
    CHECK(src.isDefault && !src.hasCorrector && strstr(src.freqPath, "en_US.freq"), "the built-in's words: '%s'", src.freqPath);
    rulesLoad(src.rulesPath);
    DictConfig own = {.freqPath = src.freqPath, .dictionaries = rulesDictionaries(src.locale), .userDir = user};
    CHECK(dictInitWithConfig(&own), "load the built-in's words");
    fixesInit(src.fixesPath);
    correctorSetKeyboard(src.keyboardPath);
    decideSetCheck(NULL);
    static char typed[SAMPLE][64];
    static Verdict ours[SAMPLE];
    int n = 0;
    for (size_t i = 0; i < dictSize() && n < SAMPLE; i += dictSize() / SAMPLE) {
        snprintf(typed[n], sizeof(typed[n]), "%s", dictWord((int)i));
        const size_t len = strlen(typed[n]), at = len / 2;
        if (len < 4 || strlen(typed[n]) > 24) continue;
        const char c = typed[n][at];
        typed[n][at] = typed[n][at - 1], typed[n][at - 1] = c;
        const CheckRequest req = {.before = "", .word = typed[n], .after = " ", .sentenceStart = n % 2};
        correctorCheck(&req, &ours[n++]);
    }
    corrects("a zyxomatosiss ", "a zyxomatosis ");
    imBridgeFree();

    // The pack: nothing of its words is here, only the system's dictionary and the person's lists.
    snprintf(path, sizeof(path), "%s/cfg/stillwater/languages.json", root);
    CHECK(writeTextFile(path, "{\"activeInput\":\"dev.stillwater.lang.en-us/us-qwerty\"}\n"), "write languages.json");
    imBridgeInit();
    imBridgeActiveSource(&src);
    CHECK(src.hasCorrector && !src.freqPath[0] && !src.fixesPath[0], "corrector %d, freq '%s'", src.hasCorrector, src.freqPath);
    fixesFree();
    rulesLoad(src.rulesPath);
    DictConfig lists = {.dictionaries = rulesDictionaries(src.locale), .userDir = user, .wordListsOnly = true};
    CHECK(dictInitWithConfig(&lists) && dictSize() < 10, "only the person's words: %zu", dictSize());
    correctorSetKeyboard(src.keyboardPath);
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    CHECK(imBridgeCorrector(true), "the English pack didn't start");
    fprintf(stderr, "English pack: started in %.0f ms\n", msSince(t));
    decideSetCheck(imBridgeCheck);
    int differ = 0;
    double worst = 0, all = 0;
    for (int i = 0; i < n; ++i) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        const Verdict v = asked(i % 2 ? "" : "so ", typed[i]);
        const double ms = msSince(t);
        all += ms;
        if (ms > worst) worst = ms;
        bool same = v.known == ours[i].known && (v.known || v.count == ours[i].count);
        for (int k = 0; same && !v.known && k < v.count; ++k)
            same = strcmp(v.suggestions[k].text, ours[i].suggestions[k].text) == 0 &&
                   fabs(v.suggestions[k].confidence - ours[i].suggestions[k].confidence) < 0.01;
        if (!same && ++differ <= 5) fprintf(stderr, "  %s: %s/%d, not %s/%d\n", typed[i], v.count ? v.suggestions[0].text : "-", v.known, ours[i].count ? ours[i].suggestions[0].text : "-", ours[i].known);
    }
    fprintf(stderr, "English pack: %d words, %.1f ms each, %.1f at most\n", n, all / n, worst);
    CHECK(n > 300 && differ == 0, "%d of %d differ from the built-in's", differ, n);
    corrects("I saw teh ", "I saw the ");
    corrects("a zyxomatosis ", NULL);
    corrects("a zyxomatosiss ", "a zyxomatosis ");

    // It can't start any more: English goes on with the built-in's.
    snprintf(path, sizeof(path), "%s/corrector.wasm", dir);
    CHECK(writeTextFile(path, "no longer a program"), "break the pack");
    CHECK(imBridgePollChanged() && !imBridgeCorrector(true) && !imBridgeCorrectorLive(), "a broken pack started");
    imBridgeActiveSource(&src);
    CHECK(!src.hasCorrector && strstr(src.freqPath, "en_US.freq") && strstr(src.fixesPath, "fixes.txt"), "instead: '%s'", src.freqPath);
    decideSetCheck(NULL);
    imBridgeFree();
    dictFree();
}

// Another language's full pack: `pairs` is what is typed and what it becomes (NULL: left alone), NULL at the end.
static void testPack(const char *root, const char *id, const char *input, const char *const (*pairs)[2]) {
    char dir[768], cmd[2400], path[1100], text[400];
    snprintf(dir, sizeof(dir), "%s/data/stillwater/plugins/%s", root, id);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && cp -r '%s/%s' '%s'", dir, PACKS_DIR, id, dir);
    CHECK(runShell(cmd) == 0, "copy %s", id);
    snprintf(path, sizeof(path), "%s/cfg/stillwater/plugins.json", root);
    snprintf(text, sizeof(text), "{\"enabled\":{\"%s\":{\"permissions\":[]}}}\n", id);
    CHECK(writeTextFile(path, text), "write plugins.json");
    snprintf(path, sizeof(path), "%s/cfg/stillwater/languages.json", root);
    snprintf(text, sizeof(text), "{\"activeInput\":\"%s/%s\"}\n", id, input);
    CHECK(writeTextFile(path, text), "write languages.json");
    ImBridgeSource src;
    imBridgeInit();
    imBridgeActiveSource(&src);
    CHECK(src.hasCorrector && !src.isDefault, "%s: no corrector", id);
    rulesLoad(src.rulesPath);
    fixesFree();
    DictConfig lists = {.dictionaries = rulesDictionaries(src.locale), .wordListsOnly = true};
    CHECK(dictInitWithConfig(&lists), "%s: no lists", id);
    correctorSetKeyboard(src.keyboardPath);
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    CHECK(imBridgeCorrector(true), "%s didn't start", id);
    const double started = msSince(t);
    CHECK(started < 2000, "%s took %.0f ms to start, of 3000", id, started);
    decideSetCheck(imBridgeCheck);
    double worst = 0;
    int n = 0;
    for (; pairs[n][0]; ++n) {
        clock_gettime(CLOCK_MONOTONIC, &t);
        corrects(pairs[n][0], pairs[n][1]);
        const double ms = msSince(t);
        if (ms > worst) worst = ms;
    }
    fprintf(stderr, "%s: started in %.0f ms, %d words, %.1f ms at most\n", id, started, n, worst);
    CHECK(imBridgeCorrectorLive() && worst < 100, "%s: too slow, or off", id);
    decideSetCheck(NULL);
    // Nothing changed, so nothing is loaded again; a download that comes or goes is a change.
    CHECK(!imBridgePollChanged(), "%s: changed by itself", id);
    snprintf(cmd, sizeof(cmd), "d='%s/data/stillwater/plugin-downloads/%s/other'; mkdir -p \"$d\"; echo x >\"$d/.source\"", root, id);
    CHECK(runShell(cmd) == 0 && imBridgePollChanged() && !imBridgePollChanged(), "%s: a download came unseen", id);
    imBridgeFree();
    dictFree();
}
static const char *const kFrench[][2] = {
    {"je suis tres ", "je suis très "}, {"dans l'homem ", "dans l'homme "}, {"et jai ", "et j'ai "}, {"cest ", "c'est "},
    {"voir lhomme ", "voir l'homme "}, {"un coeur ", "un cœur "}, {"il etait ", "il était "}, {"mon probleme ", "mon problème "},
    {"et longtmeps ", "et longtemps "}, {"il connait ", NULL}, {"il connaît ", NULL}, {"aujourd'hui ", NULL}, {"le haricot ", NULL},
    {"avec Youba ", NULL}, {"un parapluei ", "un parapluie "}, {"on développpe ", NULL}, {"une intergouvernementalisation ", NULL}, {0}};
// Without its dictionary, which the person downloads (its manifest): by its word list.
static const char *const kGermanAlone[][2] = {
    {"ich weiss, daß ", "ich weiss, dass "}, {"die Strasse ", "die Straße "}, {"das ist fuer ", "das ist für "}, {"das haus ", "das Haus "},
    {"die Haustürschlüssel ", NULL}, {"der Gartenzaunpfosten ", NULL}, {"das ist garnicht ", "das ist gar nicht "},
    {"es ist nciht ", "es ist nicht "}, {"wie geht's ", NULL}, {"der Rythmus ", "der Rhythmus "}, {"mit Herrn Kowalczyk ", NULL}, {0}};
static const char *const kGerman[][2] = {
    {"ich weiss, daß ", "ich weiss, dass "}, {"die Strasse ", "die Straße "}, {"das ist fuer ", "das ist für "}, {"das haus ", "das Haus "},
    {"die Haustürschlüssel ", NULL}, {"die Haustürschlüsel ", "die Haustürschlüssel "}, {"das ist garnicht ", "das ist gar nicht "},
    {"es ist nciht ", "es ist nicht "}, {"wie geht's ", NULL}, {"der Rythmus ", "der Rhythmus "}, {"mit Herrn Kowalczyk ", NULL},
    {"eine Donaudampfschifffahrt ", NULL}, {"er ist herumgesprungen ", NULL}, {"die Geschwindigkeitsbegrenzugn ", "die Geschwindigkeitsbegrenzung "}, {0}};

// hunspell reads a pack's dictionary in this process only if it came with the system.
static void testStrangersDictionary(const char *root) {
    char dir[900], sys[768], path[1100];
    ImBridgeSource src;
    snprintf(sys, sizeof(sys), "%s/system-plugins", root);
    setenv("STILLWATER_SYSTEM_PLUGINS", sys, 1);
    for (int ofSystem = 0; ofSystem < 2; ++ofSystem) {
        const char *id = ofSystem ? "org.example.lang.dic-system" : "org.example.lang.dic";
        snprintf(dir, sizeof(dir), "%s/%s", ofSystem ? sys : root, ofSystem ? id : "data/stillwater/plugins/org.example.lang.dic");
        mkdirs(dir);
        const char *names[] = {"a.aff", "a.dic", "b.dic"};
        for (int i = 0; i < 3; ++i) {
            snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
            CHECK(writeTextFile(path, i ? "1\nmot\n" : "SET UTF-8\n"), "write %s", names[i]);
        }
        char text[900];
        snprintf(text, sizeof(text),
                 "{\"id\":\"%s\",\"name\":\"D\",\"version\":\"1.0.0\",\"sdk\":\"1\",\"contributes\":{\"languages\":[{\"locale\":\"fr_FR\","
                 "\"nativeName\":\"F\",\"inputs\":[{\"id\":\"i\",\"title\":\"F\",\"xkb\":{\"layout\":\"fr\"},"
                 "\"autocorrect\":{\"aff\":\"a.aff\",\"dic\":\"a.dic\",\"extraDicts\":[\"b.dic\"]}}]}]}}\n", id);
        snprintf(path, sizeof(path), "%s/manifest.json", dir);
        CHECK(writeTextFile(path, text), "write manifest");
        snprintf(path, sizeof(path), "%s/cfg/stillwater/plugins.json", root);
        snprintf(text, sizeof(text), "{\"enabled\":{\"%s\":{\"permissions\":[]}}}\n", id);
        CHECK(writeTextFile(path, text), "write plugins.json");
        snprintf(path, sizeof(path), "%s/cfg/stillwater/languages.json", root);
        snprintf(text, sizeof(text), "{\"activeInput\":\"%s/i\"}\n", id);
        CHECK(writeTextFile(path, text), "write languages.json");
        imBridgeInit();
        imBridgeActiveSource(&src);
        CHECK(!src.isDefault, "%s isn't there", id);
        CHECK((src.dicPath[0] != 0) == ofSystem && (src.affPath[0] != 0) == ofSystem && src.extraDicCount == ofSystem,
              "%s: dic '%s', %d extra", id, src.dicPath, src.extraDicCount);
        imBridgeFree();
    }
    unsetenv("STILLWATER_SYSTEM_PLUGINS");
}

int main(void) {
    char root[] = "/tmp/sw-ime-test-XXXXXX";
    if (!mkdtemp(root)) {
        fprintf(stderr, "mkdtemp failed: %s\n", strerror(errno));
        return 1;
    }

    testWasmImeAndModeSwitch(root);
    testCustomUtf8DictAndKeyboard(root);
    testEnglishKeyboardOnlyFallback(root);
    testCorrector(root);
    testEnglishPack(root);
    testPack(root, "dev.stillwater.lang.fr-fr", "fr-azerty", kFrench);
    testPack(root, "dev.stillwater.lang.de-de", "de-qwertz", kGermanAlone);
    char cmd[1200];
    const char *const download = "/data/stillwater/plugin-downloads/dev.stillwater.lang.de-de";
    if (access(DOWNLOADS_DIR "/dev.stillwater.lang.de-de/dictionary/words.dic", R_OK) == 0) {
        snprintf(cmd, sizeof(cmd), "cp -r '%s/dev.stillwater.lang.de-de/dictionary' '%s%s/' && echo x >'%s%s/dictionary/.source'", DOWNLOADS_DIR, root, download, root, download);
        CHECK(runShell(cmd) == 0, "put the German dictionary in place");
        testPack(root, "dev.stillwater.lang.de-de", "de-qwertz", kGerman);
    } else {
        CHECK(false, "no German dictionary: packages/fetch-downloads.sh packages/lang-de-de");
    }
    // One that can't be read is as none.
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s%s/dictionary' && head -c 5000 /dev/urandom | tee '%s%s/dictionary/words.aff' >'%s%s/dictionary/words.dic'", root, download, root, download, root, download);
    CHECK(runShell(cmd) == 0, "break the German dictionary");
    testPack(root, "dev.stillwater.lang.de-de", "de-qwertz", kGermanAlone);
    testStrangersDictionary(root);

    char rmCmd[256];
    snprintf(rmCmd, sizeof(rmCmd), "rm -rf '%s'", root);
    if (system(rmCmd) != 0) {}

    if (g_failed == 0) {
        printf("ime-test: all checks passed\n");
    } else {
        fprintf(stderr, "ime-test: %d check(s) failed\n", g_failed);
    }
    return g_failed ? 1 : 0;
}
