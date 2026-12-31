// stillwater-pkg: package images (plugins/image.hpp, docs/plugins.md "Package images").
//
//   stillwater-pkg pack DIR OUT.swapp|OUT.swplugin|OUT.swlang   a package folder into an image (stored, aligned)
//                                                                  signed with this person's key when there is one (--unsigned: not)
//   stillwater-pkg keygen                                          makes that key: once, and keep a copy of it
//   stillwater-pkg key                                             its public half
//   stillwater-pkg sign DIR                                        signs a package folder in place
//   stillwater-pkg info IMAGE                                      what it is and what is in it
//   stillwater-pkg install IMAGE [--move]                          into ~/Applications, ~/Plugins or ~/Languages
//   stillwater-pkg list                                            every package the session sees, and where from
//   stillwater-pkg init-lang DIR ID LOCALE [NATIVE_NAME]           scaffold a language plugin folder
//   stillwater-pkg extract-strings SRC_DIR OUT.json                extract tr/trn plural-map template
//
// Installing places the file and nothing else: the session sees it at once, and a package of
// someone's own runs only once they turn it on (Settings > Plugins, which asks for its permissions).
#include "plugins/downloads.hpp"
#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "ui/style.hpp"
#include "plugins/signature.hpp"
#include "util/i18n.hpp"
#include "util/json.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <sys/stat.h>

using namespace stillwater::plugins;
namespace i18n = stillwater::i18n;
namespace json = stillwater::json;
namespace fs = std::filesystem;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: stillwater-pkg pack [--unsigned] DIR OUT.swapp|OUT.swplugin|OUT.swlang\n"
                 "       stillwater-pkg keygen | key | sign DIR\n"
                 "       stillwater-pkg info IMAGE\n"
                 "       stillwater-pkg install IMAGE [--move]\n"
                 "       stillwater-pkg list\n"
                 "       stillwater-pkg init-lang DIR ID LOCALE [NATIVE_NAME]\n"
                 "       stillwater-pkg extract-strings SRC_DIR OUT.json\n");
    return 2;
}

int fail(const std::string &why) {
    std::fprintf(stderr, "stillwater-pkg: %s\n", why.c_str());
    return 1;
}

// This person's signing key: false when there is a file but it can't be used.
// STILLWATER_SIGNING_KEY names another key file (install.sh: the project's .secrets/signing.key).
bool signingKey(std::string &secret) {
    std::string why;
    const char *other = std::getenv("STILLWATER_SIGNING_KEY");
    const std::string path = other && *other ? std::string(other) : signature::keyPath();
    if (other && *other && !fs::exists(path)) return fail("no key at " + path), false;
    secret = signature::readKey(path, why);
    return why.empty() ? true : (fail(why), false);
}

int keygen() {
    const std::string path = signature::keyPath();
    std::error_code ec;
    if (path.empty()) return fail("no home folder");
    if (fs::exists(fs::symlink_status(path, ec))) return fail("there is a key already: " + path + "\nPackages signed with it can only be updated with it.");
    std::string secret, key, err;
    if (!signature::generate(secret, key, err)) return fail(err);
    if (!writeFileAtomic(path, "stillwater-signing-key 1\n" + secret + "\n")) return fail("can't write " + path);
    std::printf("%s\nYour publisher key: %s\n\n"
                "stillwater-pkg pack signs with it from now on. Keep a copy of the file somewhere safe and private:\n"
                "without it you can't update what you signed, and whoever has it can.\n",
                path.c_str(), key.c_str());
    return 0;
}

const char *kindLabel(image::Kind k) {
    switch (k) {
    case image::Kind::App: return "application";
    case image::Kind::Lang: return "language";
    case image::Kind::Plugin: return "plugin";
    default: return "unknown";
    }
}

int info(const std::string &path) {
    image::Index idx;
    std::string err, text;
    Manifest m;
    if (!image::readIndex(path, idx, err)) return fail(path + ": " + err);
    if (!image::readMember(path, idx, "manifest.json", text, 256 * 1024, err)) return fail(path + ": " + err);
    if (!parseManifest(text, m, err)) return fail(path + ": manifest.json: " + err);
    std::printf("%s %s (%s)\n", m.name.c_str(), m.version.c_str(), m.id.c_str());
    std::printf("kind: %s, kept in %s\n", kindLabel(image::kindOf(path)),
                image::folderFor(image::kindOf(path)).c_str());
    std::printf("parts:%s%s%s%s%s%s%s%s\n", m.appPart.empty() ? "" : (" app=" + m.appPart).c_str(), m.shellPart.empty() ? "" : (" shell=" + m.shellPart).c_str(),
                m.settingsPart.empty() ? "" : (" settings-ui=" + m.settingsPart).c_str(),
                m.imePart.empty() ? "" : (" ime=" + m.imePart).c_str(),
                m.filesPart.empty() ? "" : (" files=" + m.filesPart).c_str(),
                m.correctorPart.empty() ? "" : (" corrector=" + m.correctorPart).c_str(),
                m.archivePart.empty() ? "" : (" archive=" + m.archivePart).c_str(),
                m.spatialPart.empty() ? "" : (" spatial=" + m.spatialPart).c_str());
    if (!m.languages.empty()) {
        std::printf("languages:\n");
        for (const auto &l : m.languages) {
            std::printf("  %s (%s, %s)\n", l.locale.c_str(), l.nativeName.c_str(), l.direction.c_str());
            if (l.ui && !l.ui->catalog.empty()) std::printf("    ui catalog: %s\n", l.ui->catalog.c_str());
            for (const auto &in : l.inputs) {
                std::printf("    input %s: %s (xkb=%s%s%s, ime=%s%s)\n", in.id.c_str(), in.title.c_str(),
                            in.xkb.layout.empty() ? "-" : in.xkb.layout.c_str(),
                            in.xkb.variant.empty() ? "" : "/", in.xkb.variant.c_str(),
                            in.imeKind.c_str(), in.autocorrect.any() ? ", autocorrect" : "");
            }
        }
    }
    std::printf("permissions:");
    for (const std::string &p : permNames(m.permissions)) std::printf(" %s", p.c_str());
    if (!m.publishes.empty()) {
        std::printf("\npublishes:");
        for (const std::string &k : m.publishes) std::printf(" %s", k.c_str());
    }
    for (const auto &s : m.styles) {
        const bool good = image::readMember(path, idx, s.file, text, kMaxStyleBytes, err) && stillwater::ui::style::parse(text, &err);
        std::printf("\nstyle: %s (%s)%s%s", s.title.c_str(), s.file.c_str(), good ? "" : ": CAN'T BE USED: ", good ? "" : err.c_str());
    }
    for (const auto &d : m.downloads)
        std::printf("\ndownload: %s, %.1f MB from %s, %s", d.title.c_str(), double(downloadBytes(d)) / (1024 * 1024), downloadHost(d).c_str(), d.license.c_str());
    if (const std::string why = classConflict(m); !why.empty()) std::printf("\nclass: REFUSED: %s", why.c_str());
    else std::printf("\nclass: %s", (m.permissions & kPermObserve) || hasImePart(m) || hasCorrector(m) || hasSpatial(m) ? "confined (told what it asks for, sends nothing)" : "not confined (told nothing about the desktop)");
    std::string key;
    if (!image::signer(path, idx, key, err)) std::printf("\nsignature: BROKEN: %s", err.c_str());
    else if (key.empty()) std::printf("\nsignature: none");
    else std::printf("\nsignature: good, by %s", key.c_str());
    std::printf("\nfiles:\n");
    for (const image::Entry &e : idx.entries)
        std::printf("  %-40s %10llu bytes at %llu%s\n", e.name.c_str(), (unsigned long long)e.size, (unsigned long long)e.offset,
                    e.offset % 4096 ? "" : " (aligned)");
    return 0;
}

int initLang(const std::string &dir, const std::string &id, const std::string &locale, const std::string &nativeName) {
    if (!validPackageId(id)) return fail("invalid package id '" + id + "' (must be reverse-DNS lowercase, e.g. org.example.lang.fr)");
    std::string xkbLayout = locale;
    if (auto us = xkbLayout.find('_'); us != std::string::npos) xkbLayout.resize(us);
    if (auto hy = xkbLayout.find('-'); hy != std::string::npos) xkbLayout.resize(hy);
    for (char &c : xkbLayout) c = char(std::tolower(static_cast<unsigned char>(c)));
    std::string badge = xkbLayout.substr(0, 2);
    for (char &c : badge) c = char(std::toupper(static_cast<unsigned char>(c)));

    const std::string manifest =
        "{\n"
        "  \"id\": \"" + id + "\",\n"
        "  \"name\": \"" + nativeName + " Language Pack\",\n"
        "  \"version\": \"1.0.0\",\n"
        "  \"sdk\": \"1\",\n"
        "  \"author\": \"Language Pack Author\",\n"
        "  \"description\": \"UI plural-map strings, keyboard layout and autocorrect data for " + locale + ".\",\n"
        "  \"contributes\": {\n"
        "    \"languages\": [\n"
        "      {\n"
        "        \"locale\": \"" + locale + "\",\n"
        "        \"nativeName\": \"" + nativeName + "\",\n"
        "        \"direction\": \"ltr\",\n"
        "        \"ui\": {\n"
        "          \"catalog\": \"ui/" + locale + ".json\"\n"
        "        },\n"
        "        \"inputs\": [\n"
        "          {\n"
        "            \"id\": \"" + xkbLayout + "-default\",\n"
        "            \"title\": \"" + nativeName + "\",\n"
        "            \"badge\": \"" + badge + "\",\n"
        "            \"xkb\": { \"layout\": \"" + xkbLayout + "\", \"variant\": \"\" },\n"
        "            \"ime\": { \"kind\": \"none\" },\n"
        "            \"autocorrect\": {\n"
        "              \"freq\": \"ac/" + locale + ".freq\",\n"
        "              \"fixes\": \"ac/fixes.txt\",\n"
        "              \"keyboard\": \"ac/keyboard.json\",\n"
        "              \"rules\": \"ac/rules.json\"\n"
        "            }\n"
        "          }\n"
        "        ]\n"
        "      }\n"
        "    ]\n"
        "  }\n"
        "}\n";
    const std::string uiCatalog =
        "{\n"
        "  \"locale\": \"" + locale + "\",\n"
        "  \"direction\": \"ltr\",\n"
        "  \"messages\": {\n"
        "    \"settings.ime.autocorrect\": { \"other\": \"Autocorrect\" },\n"
        "    \"settings.ime.words\": { \"one\": \"{n} word\", \"other\": \"{n} words\" }\n"
        "  }\n"
        "}\n";
    const std::string kbJson =
        "{\n"
        "  \"rows\": [\"qwertyuiop\", \"asdfghjkl\", \"zxcvbnm\"],\n"
        "  \"offsets\": [0.0, 0.25, 0.75],\n"
        "  \"soundAlike\": []\n"
        "}\n";
    std::error_code ec;
    fs::create_directories(dir + "/ui", ec);
    fs::create_directories(dir + "/ac", ec);
    if (!writeFileAtomic(dir + "/manifest.json", manifest) ||
        !writeFileAtomic(dir + "/ui/" + locale + ".json", uiCatalog) ||
        !writeFileAtomic(dir + "/ac/" + locale + ".freq", "# word\tcount\n") ||
        !writeFileAtomic(dir + "/ac/fixes.txt", "# typo\tcorrection\n") ||
        !writeFileAtomic(dir + "/ac/keyboard.json", kbJson) ||
        !writeFileAtomic(dir + "/ac/rules.json", "{\n  \"abbreviations\": []\n}\n")) {
        return fail("could not write language pack scaffold into " + dir);
    }
    std::printf("Created language pack scaffold in %s\nPack with: stillwater-pkg pack %s %s.swlang\n",
                dir.c_str(), dir.c_str(), locale.c_str());
    return 0;
}

bool skipSpaceAndComments(const std::string &src, size_t &i) {
    while (i < src.size()) {
        if (std::isspace(static_cast<unsigned char>(src[i]))) {
            ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            i += 2;
            while (i < src.size() && src[i] != '\n') ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            i = std::min(src.size(), i + 2);
        } else {
            return true;
        }
    }
    return false;
}

bool parseCppStringLit(const std::string &src, size_t &i, std::string &out) {
    out.clear();
    if (!skipSpaceAndComments(src, i) || src[i] != '"') return false;
    while (i < src.size() && src[i] == '"') {
        ++i;
        while (i < src.size() && src[i] != '"') {
            if (src[i] == '\\' && i + 1 < src.size()) {
                const char c = src[++i];
                switch (c) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case '\\': out.push_back('\\'); break;
                case '"': out.push_back('"'); break;
                default: out.push_back(c); break;
                }
                ++i;
            } else {
                out.push_back(src[i++]);
            }
        }
        if (i < src.size() && src[i] == '"') ++i;
        if (!skipSpaceAndComments(src, i)) break;
    }
    return true;
}

bool isIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

int extractStrings(const std::string &srcDir, const std::string &outPath) {
    std::error_code ec;
    if (!fs::exists(srcDir, ec)) return fail("directory not found: " + srcDir);

    std::map<std::string, i18n::MessageEntry> catalog;
    size_t filesScanned = 0;

    auto shouldSkipDir = [](const std::string &name) {
        return name == "build" || name == "target" || name == "vendor" || name == ".git" ||
               name == "graphify-out" || name == "out" || name == "tests";
    };

    for (fs::recursive_directory_iterator it(srcDir, fs::directory_options::skip_permission_denied, ec), end;
         it != end; it.increment(ec)) {
        if (ec) continue;
        if (it->is_directory(ec)) {
            if (shouldSkipDir(it->path().filename().string())) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        const std::string ext = it->path().extension().string();
        if (ext != ".c" && ext != ".cc" && ext != ".cpp" && ext != ".cxx" && ext != ".h" && ext != ".hpp") continue;
        std::string text;
        if (!readFile(it->path().string(), text, 4 * 1024 * 1024)) continue;
        ++filesScanned;

        for (size_t i = 0; i < text.size();) {
            if (text[i] == '"') {
                std::string dummy;
                parseCppStringLit(text, i, dummy);
                continue;
            }
            if (i + 1 < text.size() && text[i] == '/' && (text[i + 1] == '/' || text[i + 1] == '*')) {
                skipSpaceAndComments(text, i);
                continue;
            }
            bool isTrn = false;
            size_t kwLen = 0;
            if ((i == 0 || !isIdentChar(text[i - 1])) && text.compare(i, 3, "trn") == 0 &&
                (i + 3 < text.size() && !isIdentChar(text[i + 3]))) {
                isTrn = true;
                kwLen = 3;
            } else if ((i == 0 || !isIdentChar(text[i - 1])) && text.compare(i, 2, "tr") == 0 &&
                       (i + 2 < text.size() && !isIdentChar(text[i + 2]))) {
                isTrn = false;
                kwLen = 2;
            } else {
                ++i;
                continue;
            }
            size_t j = i + kwLen;
            if (!skipSpaceAndComments(text, j) || text[j] != '(') {
                i += kwLen;
                continue;
            }
            ++j;
            std::string key, s1, s2;
            if (!parseCppStringLit(text, j, key) || !skipSpaceAndComments(text, j) || text[j] != ',') {
                i += kwLen;
                continue;
            }
            ++j;
            if (!parseCppStringLit(text, j, s1)) {
                i += kwLen;
                continue;
            }
            if (isTrn) {
                if (!skipSpaceAndComments(text, j) || text[j] != ',') {
                    i += kwLen;
                    continue;
                }
                ++j;
                if (!parseCppStringLit(text, j, s2)) {
                    i += kwLen;
                    continue;
                }
                auto &e = catalog[key];
                if (!e.hasForm[size_t(i18n::Plural::One)]) {
                    e.forms[size_t(i18n::Plural::One)] = s1;
                    e.hasForm[size_t(i18n::Plural::One)] = true;
                }
                if (!e.hasForm[size_t(i18n::Plural::Other)]) {
                    e.forms[size_t(i18n::Plural::Other)] = s2;
                    e.hasForm[size_t(i18n::Plural::Other)] = true;
                }
            } else {
                auto &e = catalog[key];
                if (!e.hasForm[size_t(i18n::Plural::Other)]) {
                    e.forms[size_t(i18n::Plural::Other)] = s1;
                    e.hasForm[size_t(i18n::Plural::Other)] = true;
                }
            }
            i = j;
        }
    }

    std::string out = "{\n  \"locale\": \"template\",\n  \"direction\": \"ltr\",\n  \"messages\": {\n";
    size_t idx = 0;
    for (const auto &[k, e] : catalog) {
        out += "    " + json::quote(k) + ": {";
        bool firstForm = true;
        for (int p = 0; p < 6; ++p) {
            if (!e.hasForm[p]) continue;
            if (!firstForm) out += ",";
            out += " " + json::quote(i18n::pluralKey(i18n::Plural(p))) + ": " + json::quote(e.forms[p]);
            firstForm = false;
        }
        out += " }";
        if (++idx < catalog.size()) out += ",";
        out += "\n";
    }
    out += "  }\n}\n";
    if (!writeFileAtomic(outPath, out)) return fail("could not write " + outPath);
    std::printf("Extracted %zu keys from %zu files -> %s\n", catalog.size(), filesScanned, outPath.c_str());
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) return usage();
    const std::string verb = argv[1];
    std::string err;
    const bool unsign = verb == "pack" && argc == 5 && !std::strcmp(argv[2], "--unsigned");
    if (verb == "pack" && (argc == 4 || unsign)) {
        const char *dir = argv[argc - 2], *out = argv[argc - 1];
        std::string secret;
        if (!unsign && !signingKey(secret)) return 1;
        std::string json;
        Manifest m;
        if (readFile(std::string(dir) + "/manifest.json", json) && parseManifest(json, m, err))
            for (const auto &s : m.styles) {
                const std::string text = styleText(dir, s, err);
                if (text.empty() || !stillwater::ui::style::parse(text, &err)) return fail("style '" + s.id + "': " + err);
            }
        if (!image::pack(dir, out, err, secret)) return fail(err);
        std::printf("%s\n", out);
        if (secret.empty()) std::fprintf(stderr, "stillwater-pkg: not signed%s\n", unsign ? "" : " (stillwater-pkg keygen makes a key)");
        return 0;
    }
    if (verb == "keygen" && argc == 2) return keygen();
    if ((verb == "key" && argc == 2) || (verb == "sign" && argc == 3)) {
        std::string secret;
        if (!signingKey(secret)) return 1;
        if (secret.empty()) return fail("no signing key: stillwater-pkg keygen");
        if (verb == "sign" && !image::signFolder(argv[2], secret, err)) return fail(err);
        std::printf("%s\n", signature::publicOf(secret).c_str());
        return 0;
    }
    if (verb == "info" && argc == 3) return info(argv[2]);
    if (verb == "install" && (argc == 3 || (argc == 4 && !std::strcmp(argv[3], "--move")))) {
        std::string replaced, why, text, key;
        image::Index idx;
        Manifest m;
        // Asked for by name on a command line: done, but not without a word.
        if (image::readIndex(argv[2], idx, err) && image::readMember(argv[2], idx, "manifest.json", text, 256 * 1024, err) && parseManifest(text, m, err) &&
            image::signer(argv[2], idx, key, err) && image::claim(m, key, why) == image::Claim::Unconfirmed)
            std::fprintf(stderr, "stillwater-pkg: note: %s\n", why.c_str());
        const std::string at = image::install(argv[2], argc == 4, err, &replaced);
        if (at.empty()) return fail(err);
        std::printf("%s%s\n", at.c_str(), replaced.empty() || replaced == at ? "" : (" (replaced " + replaced + ")").c_str());
        return 0;
    }
    if (verb == "list" && argc == 2) {
        EnabledList on;
        on.load();
        for (const Package &p : discover()) {
            const std::string from = !p.image.empty() ? p.image : p.dir;
            std::printf("%-36s %-10s %-8s %s%s\n", p.manifest.id.c_str(), p.manifest.version.c_str(),
                        !p.error.empty() ? "broken" : on.enabled(p.manifest.id) ? "on" : "off", from.c_str(),
                        p.error.empty() ? "" : ("  (" + p.error + ")").c_str());
        }
        return 0;
    }
    if (verb == "init-lang" && (argc == 5 || argc == 6)) {
        return initLang(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : argv[4]);
    }
    if (verb == "extract-strings" && argc == 4) {
        return extractStrings(argv[2], argv[3]);
    }
    return usage();
}
