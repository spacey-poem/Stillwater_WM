// ime-test: tests WASM IME plugins via im_bridge + libstillwater_wasm.so,
// active-source / external-IME config switching, and custom UTF-8 lexicon +
// keyboard adjacency configuration in dict.c / corrector.c.
//
//   ime-test     (exit status = number of failed checks)
#define _POSIX_C_SOURCE 200809L
#include "../corrector.h"
#include "../dict.h"
#include "../im_bridge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

    imBridgeInit(defDir);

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
    cfg.utf8Mode = true;

    CHECK(dictInitWithConfig(&cfg), "dictInitWithConfig utf8Mode failed");
    CHECK(dictIsUtf8Mode(), "expected dictIsUtf8Mode() == true");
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
    CHECK(!dictIsUtf8Mode(), "expected dictIsUtf8Mode() == false after dictFree");
}

static void testEnglishKeyboardOnlyFallback(const char *root) {
    char cfgDir[512], dataDir[512], defDir[512];
    char enPkg[768], enAc[800], frPkg[768], frAc[800];
    snprintf(cfgDir, sizeof(cfgDir), "%s/cfg/stillwater", root);
    snprintf(dataDir, sizeof(dataDir), "%s/data/stillwater/plugins", root);
    snprintf(defDir, sizeof(defDir), "%s/fb_default", root);
    snprintf(enPkg, sizeof(enPkg), "%s/dev.stillwater.lang.en-us", dataDir);
    snprintf(enAc, sizeof(enAc), "%s/ac", enPkg);
    snprintf(frPkg, sizeof(frPkg), "%s/org.example.lang.fr-kb", dataDir);
    snprintf(frAc, sizeof(frAc), "%s/ac", frPkg);
    mkdirs(cfgDir);
    mkdirs(enAc);
    mkdirs(frAc);
    mkdirs(defDir);

    char path[1024];
    snprintf(path, sizeof(path), "%s/en_US.freq", defDir);
    CHECK(writeTextFile(path, "hello 1000\n"), "write default en_US.freq");
    snprintf(path, sizeof(path), "%s/fixes.txt", defDir);
    CHECK(writeTextFile(path, "teh the\n"), "write default fixes.txt");

    snprintf(path, sizeof(path), "%s/keyboard.json", enAc);
    CHECK(writeTextFile(path, "{\"rows\":[\"qwertyuiop\",\"asdfghjkl\",\"zxcvbnm\"]}\n"), "write en keyboard");
    snprintf(path, sizeof(path), "%s/manifest.json", enPkg);
    CHECK(writeTextFile(path,
                        "{\"id\":\"dev.stillwater.lang.en-us\",\"name\":\"English\",\"version\":\"1.0.0\","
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
                        "{\"enabled\":{\"dev.stillwater.lang.en-us\":{\"permissions\":[]},"
                        "\"org.example.lang.fr-kb\":{\"permissions\":[]}}}\n"),
          "write fallback plugins.json");
    CHECK(writeTextFile(langJson,
                        "{\"uiLanguage\":\"default\",\"imeMode\":\"stillwater\","
                        "\"activeInput\":\"dev.stillwater.lang.en-us/us-qwerty\"}\n"),
          "write en languages.json");

    imBridgeInit(defDir);
    ImBridgeSource src;
    imBridgeActiveSource(&src);
    CHECK(strcmp(src.id, "dev.stillwater.lang.en-us/us-qwerty") == 0, "en active id '%s'", src.id);
    CHECK(strstr(src.freqPath, "en_US.freq") != NULL, "expected fallback en_US.freq, got '%s'", src.freqPath);
    CHECK(strstr(src.fixesPath, "fixes.txt") != NULL, "expected fallback fixes.txt, got '%s'", src.fixesPath);
    CHECK(strstr(src.keyboardPath, "keyboard.json") != NULL, "expected keyboard.json, got '%s'", src.keyboardPath);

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
    CHECK(src.fixesPath[0] == '\0', "expected no English fixes fallback for fr_FR, got '%s'", src.fixesPath);
    CHECK(strstr(src.keyboardPath, "keyboard.json") != NULL, "expected fr keyboard.json, got '%s'", src.keyboardPath);

    imBridgeFree();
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
