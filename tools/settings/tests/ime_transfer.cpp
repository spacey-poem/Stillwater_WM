#include "ime_store.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

static int g_fails = 0;
#define CHECK(expr)                                                                     \
    do {                                                                                \
        if (!(expr)) {                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);        \
            ++g_fails;                                                                  \
        }                                                                               \
    } while (0)

static std::string readAll(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static void writeAll(const fs::path &p, const std::string &s) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << s;
}

static mode_t modeOf(const fs::path &p) {
    struct stat st{};
    if (stat(p.c_str(), &st) != 0) return 0;
    return st.st_mode & 0777;
}

int main() {
    const fs::path root = fs::temp_directory_path() / ("sw_ime_transfer_test_" + std::to_string(getpid()));
    fs::remove_all(root);
    const fs::path enchant = root / "enchant";
    const fs::path data = root / "data";
    const fs::path cfg = root / "cfg";
    fs::create_directories(enchant);
    fs::create_directories(data / "MyShell/autocorrect");
    fs::create_directories(cfg);

    setenv("HOME", root.c_str(), 1);
    setenv("XDG_DATA_HOME", data.c_str(), 1);
    setenv("XDG_CONFIG_HOME", cfg.c_str(), 1);
    setenv("ENCHANT_CONFIG_DIR", enchant.c_str(), 1);
    setenv("MYSHELL_INPUT_CONF", (cfg / "input.conf").c_str(), 1);
    setenv("MYSHELL_AUTOCORRECT_DATA", (root / "no-data").c_str(), 1);

    {
        settings::ImeStore store;
        stillwater::plugins::ResolvedInputSource english;
        english.locale = "en_US";
        CHECK(!store.add("tooearly").empty());  // no language yet
        CHECK(store.setLanguage(english));
        CHECK(store.add("zorkword").empty());
        CHECK(store.add("alphaword").empty());
        CHECK(store.add("dropme").empty());
        store.remove("dropme");

        // Export added words: sorted, mode 0600, excludes removed word.
        const fs::path expWords = root / "out_words.txt";
        const auto ew = store.exportWords(expWords.string());
        CHECK(ew.ok && ew.count == 2);
        CHECK(readAll(expWords) == "alphaword\nzorkword\n");
        CHECK(modeOf(expWords) == 0600);

        // Export removed words: sorted, mode 0600.
        const fs::path expRem = root / "out_removed.txt";
        const auto er = store.exportRemoved(expRem.string());
        CHECK(er.ok && er.count == 1);
        CHECK(readAll(expRem) == "dropme\n");
        CHECK(modeOf(expRem) == 0600);

        // Import Chrome-style file: handles CRLF, comments, checksum_v1 footer,
        // skips removed words (case-insensitive), skips duplicates, rejects invalid entries.
        const fs::path imp = root / "chrome_custom_dict.txt";
        std::string payload;
        payload += "# comment\r\n";
        payload += "\r\n";
        payload += "chromeword\r\n";
        payload += "CHROMEWORD\r\n";          // duplicate in same batch
        payload += "alphaword\r\n";           // already known
        payload += "DropMe\r\n";              // previously removed tombstone
        payload += "two words\n";             // invalid: whitespace
        payload += std::string("bad\x01x\n"); // invalid: control char
        payload += std::string(65, 'a') + "\n"; // invalid: >64 bytes
        payload += std::string("bad\xffutf8\n"); // invalid: bad UTF-8
        payload += "na\xc3\xafveword\n";      // valid UTF-8
        payload += "checksum_v1 = 0123456789abcdef0123456789abcdef\n";
        writeAll(imp, payload);

        const auto rep = store.importWords(imp.string());
        CHECK(rep.ok);
        CHECK(rep.added == 2);
        CHECK(rep.duplicates == 2);
        CHECK(rep.skippedRemoved == 1);
        CHECK(rep.invalid == 4);
        CHECK(store.known("chromeword") == settings::ImeStore::Known::Personal);
        CHECK(store.known("na\xc3\xafveword") == settings::ImeStore::Known::Personal);
        CHECK(store.known("dropme") == settings::ImeStore::Known::No);

        // Refuse directories and symlinks.
        CHECK(!store.importWords(root.string()).ok);
        const fs::path link = root / "sym.txt";
        fs::create_symlink(imp, link);
        CHECK(!store.importWords(link.string()).ok);

        // RFC 1321 MD5 test vectors (used for Chrome's checksum_v1 footer).
        CHECK(settings::md5Hex("") == "d41d8cd98f00b204e9800998ecf8427e");
        CHECK(settings::md5Hex("abc") == "900150983cd24fb0d6963f7d28e17f72");
        CHECK(settings::md5Hex("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");

        // Chrome profile discovery, running lock guard, Push, and Pull.
        const fs::path chromeRoot = root / "chrome";
        const fs::path chromeDef = chromeRoot / "Default";
        fs::create_directories(chromeDef);
        setenv("MYSHELL_CHROME_DIR", chromeRoot.c_str(), 1);
        store.refreshChromeDicts();
        CHECK(store.chromeDicts().size() == 1);
        CHECK(!store.chromeDicts()[0].exists && !store.chromeDicts()[0].running);

        // Refuse push when Chrome SingletonLock points to a live PID on this host.
        char host[256] = {};
        gethostname(host, sizeof(host) - 1);
        const fs::path lockPath = chromeRoot / "SingletonLock";
        fs::create_symlink(std::string(host) + "-" + std::to_string(getpid()), lockPath);
        CHECK(!store.pushToChrome(0).ok);
        fs::remove(lockPath);

        // Seed Chrome with an existing word, push local words, verify checksum_v1 and no trailing newline.
        const fs::path chromeDic = chromeDef / "Custom Dictionary.txt";
        const std::string seedBody = "fromchrome\n";
        writeAll(chromeDic, seedBody + "checksum_v1 = " + settings::md5Hex(seedBody));
        const auto pushed = store.pushToChrome(0);
        CHECK(pushed.ok && pushed.added == 4 && pushed.total == 5);
        const std::string chromeOut = readAll(chromeDic);
        CHECK(!chromeOut.empty() && chromeOut.back() != '\n');
        const std::string expectedBody = "alphaword\nchromeword\nfromchrome\nna\xc3\xafveword\nzorkword\n";
        CHECK(chromeOut == expectedBody + "checksum_v1 = " + settings::md5Hex(expectedBody));
        CHECK(modeOf(chromeDic) == 0600);

        // Pull imports new Chrome-only words, skips checksum_v1, skips tombstoned word.
        const std::string pullBody = "alphaword\nandroidword\nDropMe\nfromchrome\n";
        writeAll(chromeDic, pullBody + "checksum_v1 = " + settings::md5Hex(pullBody));
        const auto pulled = store.pullFromChrome(0);
        CHECK(pulled.ok && pulled.added == 2 && pulled.skippedRemoved == 1);
        CHECK(store.known("androidword") == settings::ImeStore::Known::Personal);
        CHECK(store.known("fromchrome") == settings::ImeStore::Known::Personal);
        CHECK(store.known("dropme") == settings::ImeStore::Known::No);

        // Another language has its own words; what is shared goes on GTK apps' list and off again.
        stillwater::plugins::ResolvedInputSource german;
        german.locale = "de_DE";
        CHECK(store.setLanguage(german) && store.language() == "de");
        CHECK(store.personal().empty() && store.removed().empty());
        CHECK(store.add("zorkwort").empty());
        CHECK(!fs::exists(enchant / "de_DE.dic"));
        CHECK(store.setShared(true).empty() && store.shared() && readAll(enchant / "de_DE.dic") == "zorkwort\n");
        CHECK(store.setShared(false).empty() && !store.shared() && readAll(enchant / "de_DE.dic").empty());
        CHECK(store.setLanguage(english) && store.known("zorkwort") == settings::ImeStore::Known::No);
        CHECK(store.known("zorkword") == settings::ImeStore::Known::Personal);
        CHECK(!store.removed().empty() && !fs::exists(enchant / "en_US.dic"));

        // Push refuses to overwrite a symlinked Custom Dictionary.txt.
        fs::remove(chromeDic);
        fs::create_symlink(expWords, chromeDic);
        CHECK(!store.pushToChrome(0).ok);
    }

    fs::remove_all(root);
    if (g_fails) {
        std::fprintf(stderr, "settings-ime-transfer-test: %d failures\n", g_fails);
        return 1;
    }
    std::puts("settings-ime-transfer-test: ok");
    return 0;
}
