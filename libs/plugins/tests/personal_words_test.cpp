// A person's own words (plugins/personal_words.hpp): a folder per language, private until shared.
#include "plugins/personal_words.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace stillwater::plugins;
using Words = std::vector<std::string>;

static int g_failed = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); ++g_failed; } } while (0)

static std::string read(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
static void write(const fs::path &p, const std::string &s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
static int mode(const fs::path &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 ? int(st.st_mode & 0777) : -1;
}

int main() {
    const fs::path root = fs::temp_directory_path() / ("sw_personal_words_" + std::to_string(getpid()));
    const fs::path ac = root / "data/MyShell/autocorrect", enchant = root / "enchant";
    setenv("HOME", root.c_str(), 1);
    setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
    setenv("ENCHANT_CONFIG_DIR", enchant.c_str(), 1);

    CHECK(wordLanguage("en_US") == "en" && wordLanguage("EN-gb") == "en" && wordLanguage("sr_RS@latin") == "sr");
    CHECK(wordLanguage("../../x") == "und" && wordLanguage("") == "und" && wordLanguage("a") == "und" && wordLanguage("abcdefghi") == "und");

    // English starts with what there was: Enchant's lists copied, the learning files moved.
    write(enchant / "en_US.dic", "# mine\nalpha\nbeta");
    write(enchant / "en_GB.dic", "beta\ngamma\n");
    write(enchant / "de_DE.dic", "Haustür\n");
    write(ac / "learning.tsv", "key\t00\n");
    write(ac / "suggestions.tsv", "delta\tundo\t1\n");
    std::string err;
    {
        PersonalWords en;
        CHECK(en.open("en_US") && en.dir() == (ac / "lang/en").string());
        CHECK((en.words() == Words{"beta", "gamma", "alpha"}));
        CHECK(mode(ac / "lang") == 0700 && mode(ac / "lang/en") == 0700 && mode(ac / "lang/en/words.txt") == 0600);
        CHECK(read(ac / "lang/en/suggestions.tsv") == "delta\tundo\t1\n" && read(ac / "lang/en/learning.tsv") == "key\t00\n");
        CHECK(!fs::exists(ac / "learning.tsv") && !fs::exists(ac / "suggestions.tsv") && !fs::exists(ac / "lang/.en.new"));
        CHECK(read(enchant / "en_US.dic") == "# mine\nalpha\nbeta" && read(enchant / "en_GB.dic") == "beta\ngamma\n");

        // Private: what is added stays here, and the apps' lists don't count.
        CHECK(!en.shared() && en.alsoInApps() == 3);
        CHECK(en.add({"delta", "alpha", " ", "#no", "two\nlines"}, err));
        CHECK((en.words() == Words{"beta", "gamma", "alpha", "delta"}));
        CHECK(read(enchant / "en_US.dic") == "# mine\nalpha\nbeta");
        const std::string was = en.stamp();
        write(enchant / "en_US.dic", "# mine\nalpha\nbeta\ntheirs\n");
        CHECK(en.stamp() == was && en.words().size() == 4);

        // Shared: ours go there, theirs count here, and a word goes from everywhere.
        CHECK(en.share(true, err) && en.shared() && en.stamp() != was);
        CHECK(read(enchant / "en_US.dic") == "# mine\nalpha\nbeta\ntheirs\ndelta\n");
        CHECK(en.words().size() == 5 && en.alsoInApps() == 0);
        CHECK(en.add({"epsilon", "theirs"}, err) && read(enchant / "en_US.dic").ends_with("delta\nepsilon\n"));
        CHECK(en.remove("beta", err) && read(enchant / "en_US.dic") == "# mine\nalpha\ntheirs\ndelta\nepsilon\n" && read(enchant / "en_GB.dic") == "gamma\n");
        write(enchant / "en_US.dic", read(enchant / "en_US.dic") + "later\n");

        // No longer: only what we put there goes, and what the apps had is kept here.
        CHECK(en.share(false, err) && !en.shared());
        CHECK(read(enchant / "en_US.dic") == "# mine\nalpha\ntheirs\nlater\n");
        const Words all = en.words();
        CHECK(all.size() == 6 && std::find(all.begin(), all.end(), "later") != all.end());
        // And what was there from before, if they say so.
        CHECK(en.alsoInApps() == 4 && en.takeOutOfApps(err) && en.alsoInApps() == 0);
        CHECK(read(enchant / "en_US.dic") == "# mine\n" && read(enchant / "en_GB.dic").empty() && en.words().size() == 6);
    }
    {
        // Opened again: nothing is brought in twice.
        write(enchant / "en_US.dic", "again\n");
        PersonalWords en;
        CHECK(en.open("en_GB") && en.words().size() == 6);
        // Another language: its own, with nothing copied; its list has its locale's name.
        PersonalWords de;
        CHECK(de.open("de-AT") && de.words().empty() && de.dir() != en.dir());
        CHECK(de.add({"Türschloß"}, err) && de.share(true, err));
        CHECK(read(enchant / "de_AT.dic") == "Türschloß\n" && read(enchant / "de_DE.dic") == "Haustür\n");
        CHECK((de.words() == Words{"Türschloß", "Haustür"}));
        CHECK((PersonalWords::languages() == Words{"de", "en"}));
        PersonalWords odd;
        CHECK(odd.open("xx/../../../oops") && odd.dir() == (ac / "lang/xx").string());
        CHECK(odd.add({"w"}, err) && odd.share(true, err) && fs::exists(enchant / "xx.dic"));
    }
    {
        // Two programs at once lose nothing.
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([t] {
                PersonalWords w;
                std::string e;
                w.open("fr_FR");
                for (int i = 0; i < 25; ++i) w.add({"w" + std::to_string(t) + "x" + std::to_string(i)}, e);
            });
        for (auto &t : ts) t.join();
        PersonalWords w;
        CHECK(w.open("fr_FR") && w.words().size() == 100);
        // A list that can't be written says so, and nothing is half done.
        if (getuid() != 0) {
            chmod(w.dir().c_str(), 0500);
            CHECK(!w.add({"no"}, err) && !err.empty());
            chmod(w.dir().c_str(), 0700);
            CHECK(w.words().size() == 100);
        }
    }
    fs::remove_all(root);
    std::printf("personal_words_test: %s\n", g_failed ? "FAILED" : "ok");
    return g_failed != 0;
}
