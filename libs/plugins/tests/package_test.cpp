// libs/plugins: manifest parsing, discovery, the enabled list, settings files.
#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "util/i18n.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using namespace stillwater::plugins;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                       \
        }                                                                     \
    } while (0)

static const char *kManifest = R"({
  "id": "dev.example.focus-timer",
  "name": "Focus Timer",
  "version": "1.2.0",
  "sdk": "^1.0",
  "parts": { "shell": "shell.wasm" },
  "permissions": ["wm.read", "wm.manage", "notify", "root"],
  "events": ["windows", "focus"],
  "contributes": {
    "barWidgets": [ { "id": "timer", "title": "Focus timer", "icon": "assets/timer.svg",
                      "popout": { "width": 360, "height": 440 } },
                    { "id": "Bad Id" } ],
    "desktopWidgets": [ { "id": "today", "cells": [3, 2], "minCells": [2, 2] } ],
    "commands": [ { "id": "start", "title": "Start", "keys": "Super+Alt+F" } ],
    "windowRules": [ { "match": { "appId": "org.gnome.Calculator" }, "floating": true, "size": [400, 600] },
                     { "floating": true } ]
  },
  "settings": [
    { "key": "minutes", "type": "integer", "default": 25, "min": 5, "max": 120 },
    { "key": "sound", "type": "boolean", "default": true },
    { "key": "mode", "type": "choice", "default": "work", "choices": [["work", "Work"], ["study", "Study"]] },
    { "key": "label", "type": "text", "default": "" }
  ]
})";

static void testManifest() {
    Manifest m;
    std::string err;
    CHECK(parseManifest(kManifest, m, err));
    CHECK(m.id == "dev.example.focus-timer");
    CHECK(m.permissions == (PermWmRead | PermWmManage | PermNotify));
    CHECK(m.events == (EventWindows | EventFocus));
    CHECK(m.barWidgets.size() == 1 && m.barWidgets[0].icon == "assets/timer.svg");
    CHECK(m.desktopWidgets.size() == 1 && m.desktopWidgets[0].cellsW == 3);
    CHECK(m.commands.size() == 1 && m.command("start"));
    CHECK(m.windowRules.size() == 1 && m.windowRules[0].floating == true && m.windowRules[0].size);
    CHECK(m.settings.size() == 4 && m.setting("minutes")->def.i == 25);
    CHECK(m.warnings.size() == 3);  // "root", "Bad Id", the rule without a match

    CHECK(!parseManifest("{\"id\": \"Not.Valid\"}", m, err));
    CHECK(!parseManifest("not json", m, err));
    CHECK(!parseManifest(R"({"id":"a.b","contributes":{"commands":[{"id":"x"}]}})", m, err));  // needs shell.wasm
    CHECK(!parseManifest(R"({"id":"a.b","parts":{"shell":"../x.wasm"}})", m, err));
    CHECK(!parseManifest(R"({"id":"a.b","sdk":"^2.0"})", m, err));
    CHECK(parseManifest(R"({"id":"a.b"})", m, err));  // nothing to do, but valid

    CHECK(validPackageId("dev.example.focus-timer"));
    CHECK(!validPackageId("single"));
    CHECK(!validPackageId("a..b"));
    CHECK(!validPackageId("a.-b"));
    CHECK(!validPackageId("A.b"));
}

// Apps: a package whose bar button opens an app needs no shell.wasm.
static void testApps() {
    Manifest m;
    std::string err;
    CHECK(parseManifest(R"({"id": "dev.example.pad", "parts": {"app": "app.wasm"},
        "contributes": {
            "apps": [{"id": "pad", "title": "Pad", "icon": "edit_note",
                      "windows": [{"id": "main", "size": [420, 520], "minSize": [300, 200]},
                                  {"id": "big", "kind": "window"}, {"id": "odd", "kind": "sheet"}]}],
            "barWidgets": [{"id": "pad", "icon": "edit_note", "opens": "pad"},
                           {"id": "ghost", "opens": "nothing"}]
        }})", m, err));
    CHECK(err.empty() && m.appPart == "app.wasm" && m.shellPart.empty());
    CHECK(m.apps.size() == 1 && m.apps[0].windows.size() == 3);
    const auto *w = m.app("pad")->window("main");
    CHECK(w && w->kind == "popout" && w->width == 420 && w->minWidth == 300);
    CHECK(m.app("pad")->window("big")->kind == "window");
    CHECK(m.app("pad")->window("odd")->kind == "popout");  // unknown kind: a warning, popout
    CHECK(m.barWidgets.size() == 1 && m.barWidgets[0].opens == "pad" && !m.barWidgets[0].hasPopout);
    CHECK(m.warnings.size() == 2);  // the odd kind, the ghost button
    Manifest m2;
    CHECK(!parseManifest(R"({"id": "dev.example.pad", "contributes": {"apps": [{"id": "pad", "windows": [{"id": "main"}]}]}})", m2, err));
    CHECK(err.find("parts.app") != std::string::npos);
    Manifest m3;
    CHECK(!parseManifest(R"({"id": "dev.example.pad", "parts": {"app": "app.wasm"},
        "contributes": {"apps": [{"id": "pad", "windows": [{"id": "main"}]}], "barWidgets": [{"id": "w"}]}})", m3, err));
    CHECK(err.find("parts.shell") != std::string::npos);  // a drawn button still needs shell.wasm
}

static void testFiles(const fs::path &root) {
    // A package in the user's folder, one named wrongly, one broken.
    const fs::path pk = root / "data/stillwater/plugins";
    fs::create_directories(pk / "dev.example.focus-timer");
    fs::create_directories(pk / "dev.example.wrong");
    fs::create_directories(pk / "dev.example.broken");
    writeFileAtomic((pk / "dev.example.focus-timer/manifest.json").string(), kManifest);
    writeFileAtomic((pk / "dev.example.wrong/manifest.json").string(), kManifest);
    writeFileAtomic((pk / "dev.example.broken/manifest.json").string(), "{");
    const auto found = discover();
    int ok = 0, bad = 0;
    for (const auto &p : found) {
        if (p.dir.find(root.string()) != 0) continue;  // a system package on this machine
        p.error.empty() ? ++ok : ++bad;
    }
    CHECK(ok == 1 && bad == 2);

    EnabledList en;
    en.load();
    CHECK(!en.enabled("dev.example.focus-timer"));
    en.enable("dev.example.focus-timer", PermWmRead | PermNotify);
    CHECK(en.save());
    EnabledList en2;
    en2.load();
    CHECK(en2.granted("dev.example.focus-timer") == (PermWmRead | PermNotify));

    Manifest m;
    std::string err;
    CHECK(parseManifest(kManifest, m, err));
    SettingsStore s(m, settingsPath(m.id));
    s.load();
    CHECK(s.get("minutes")->i == 25);
    CHECK(!s.get("nope"));
    Value v;
    v.kind = Value::Integer;
    v.i = 500;
    CHECK(!s.set("minutes", v).empty());  // out of range
    v.i = 50;
    bool changed = false;
    CHECK(s.set("minutes", v, &changed).empty() && changed);
    v.kind = Value::Choice;
    v.s = "play";
    CHECK(!s.set("mode", v).empty());
    v.s = "study";
    CHECK(s.set("mode", v).empty());
    v.kind = Value::Text;
    CHECK(!s.set("minutes", v).empty());  // wrong type
    SettingsStore s2(m, settingsPath(m.id));
    const auto ch = s2.load();
    CHECK(s2.get("minutes")->i == 50 && s2.get("mode")->s == "study");
    CHECK(ch.size() == 2);
    // Edited by hand to something bad: the default stands.
    writeFileAtomic(settingsPath(m.id), R"({"minutes": "lots", "sound": false})");
    const auto ch2 = s2.load();
    CHECK(s2.get("minutes")->i == 25 && s2.get("sound")->b == false);
    CHECK(ch2.size() == 3);  // minutes, sound, mode
}

static void testNet(const fs::path &root) {
    NetRule r;
    std::string why;
    CHECK(parseNetRule("api.example.com", r, why) && r.https && !r.wildcard && r.host == "api.example.com" && !r.local);
    CHECK(parseNetRule("*.cdn.example.com", r, why) && r.wildcard && r.host == "cdn.example.com");
    CHECK(parseNetRule("http://nas.local:8080", r, why) && !r.https && r.port == 8080 && r.local);
    CHECK(parseNetRule("http://192.168.1.4", r, why) && r.local);
    CHECK(parseNetRule("http://[::1]:9000", r, why) && r.host == "::1" && r.port == 9000 && r.local);
    CHECK(!parseNetRule("http://example.com", r, why));  // plain HTTP to the internet
    CHECK(!parseNetRule("ftp://example.com", r, why));
    CHECK(!parseNetRule("*.com", r, why));
    CHECK(!parseNetRule("Example.com", r, why));
    CHECK(!parseNetRule("a..b", r, why));
    CHECK(!parseNetRule("example.com:99999", r, why));
    CHECK(!parseNetRule("user@example.com", r, why));

    std::vector<NetRule> rules(3);
    CHECK(parseNetRule("api.example.com", rules[0], why));
    CHECK(parseNetRule("*.cdn.example.com", rules[1], why));
    CHECK(parseNetRule("http://localhost:8080", rules[2], why));
    CHECK(netAllowed(rules, "https", "api.example.com", 443));
    CHECK(!netAllowed(rules, "https", "api.example.com", 8443));  // only the default port without one listed
    CHECK(!netAllowed(rules, "http", "api.example.com", 80));     // listed as HTTPS
    CHECK(!netAllowed(rules, "https", "evil-api.example.com", 443));
    CHECK(netAllowed(rules, "https", "a.cdn.example.com", 443));
    CHECK(netAllowed(rules, "https", "a.b.cdn.example.com", 443));
    CHECK(!netAllowed(rules, "https", "cdn.example.com", 443));   // *. is its subdomains
    CHECK(!netAllowed(rules, "https", "xcdn.example.com", 443));
    CHECK(netAllowed(rules, "http", "localhost", 8080));
    CHECK(!netAllowed(rules, "http", "localhost", 8081));

    CHECK(addressIsLocal("127.0.0.1") && addressIsLocal("10.1.2.3") && addressIsLocal("172.20.0.1") &&
          addressIsLocal("192.168.0.9") && addressIsLocal("169.254.1.1") && addressIsLocal("100.100.1.1"));
    CHECK(!addressIsLocal("172.32.0.1") && !addressIsLocal("8.8.8.8") && !addressIsLocal("93.184.216.34"));
    CHECK(addressIsLocal("::1") && addressIsLocal("fd00::1") && addressIsLocal("fe80::1") && addressIsLocal("::ffff:127.0.0.1"));
    CHECK(!addressIsLocal("2606:4700::1111") && !addressIsLocal("::ffff:8.8.8.8") && !addressIsLocal("nonsense"));
    CHECK(addressKind("127.0.0.1") == AddressKind::Machine && addressKind("169.254.169.254") == AddressKind::Machine &&
          addressKind("0.0.0.0") == AddressKind::Machine && addressKind("fe80::1") == AddressKind::Machine);
    CHECK(addressKind("192.168.1.1") == AddressKind::Network && addressKind("100.101.1.2") == AddressKind::Network &&
          addressKind("fd12::1") == AddressKind::Network && addressKind("::ffff:10.0.0.1") == AddressKind::Network);

    // Where each kind of rule may land.
    NetRule pub, lan, lanHttp, nas, loc;
    CHECK(parseNetRule("music.example.com", pub, why) && !pub.lan && !pub.local);
    CHECK(parseNetRule("lan:music.example.com", lan, why) && lan.lan && lan.host == "music.example.com" && lan.text == "lan:music.example.com");
    CHECK(netRuleLabel(lan) == "music.example.com (may be on your network)");
    CHECK(parseNetRule("lan:http://music.example.com:4533", lanHttp, why) && !lanHttp.https && lanHttp.lan);
    CHECK(parseNetRule("http://nas.local", nas, why) && nas.local);
    CHECK(parseNetRule("http://localhost:8080", loc, why) && loc.local);
    CHECK(parseNetRule("lan:*.ts.net", r, why) && r.wildcard && r.lan);
    CHECK(parseNetRule("lan:nas.local", r, why) && !r.lan && r.local);  // local by name already
    CHECK(!parseNetRule("lan:ftp://x.example.com", r, why));
    const auto may = [&](const NetRule &rule, AddressKind k) { std::string w; return netAddressAllowed(rule, k, w); };
    CHECK(may(pub, AddressKind::Public) && !may(pub, AddressKind::Network) && !may(pub, AddressKind::Machine));
    CHECK(may(lan, AddressKind::Public) && may(lan, AddressKind::Network) && !may(lan, AddressKind::Machine));
    CHECK(!may(lanHttp, AddressKind::Public) && may(lanHttp, AddressKind::Network) && !may(lanHttp, AddressKind::Machine));
    CHECK(may(nas, AddressKind::Public) && may(nas, AddressKind::Network) && may(nas, AddressKind::Machine));  // a global IPv6 address too
    CHECK(may(loc, AddressKind::Machine));
    std::vector<NetRule> both{pub, lan};
    CHECK(netAllowed(both, "https", "music.example.com", 443)->lan);  // the lan: one wins

    // The manifest's list, and the hosts approved when it was enabled.
    Manifest m;
    std::string err;
    CHECK(parseManifest(R"({"id": "dev.example.feeds", "name": "Feeds", "version": "1", "sdk": "1",
        "permissions": ["net"], "net": ["api.example.com", "http://example.org", "*.cdn.example.com"]})", m, err));
    CHECK(m.permissions == PermNet && m.net.size() == 2 && m.warnings.size() == 1);  // the plain-HTTP internet host
    EnabledList en;
    en.load();
    en.enable(m.id, PermNet, std::vector<NetRule>{m.net[0]});  // as an older manifest listed
    CHECK(en.save());
    EnabledList en2;
    en2.load();
    CHECK(en2.hosts(m).size() == 1 && en2.hosts(m)[0].text == "api.example.com");
    en2.enable(m.id, PermNet, m.net);
    CHECK(en2.hosts(m).size() == 2);
    en2.enable(m.id, 0, m.net);  // net taken back: no hosts
    CHECK(en2.hosts(m).empty());
    (void)root;
}

// A one-member ZIP written by hand (for what pack() never makes): `method` 0 stored, 8 "deflated".
static void writeZip(const fs::path &at, const std::string &name, const std::string &data, uint16_t method) {
    std::string o;
    auto p16 = [&](uint16_t v) { o += char(v & 0xff), o += char(v >> 8); };
    auto p32 = [&](uint32_t v) { p16(uint16_t(v & 0xffff)), p16(uint16_t(v >> 16)); };
    p32(0x04034b50), p16(10), p16(0), p16(method), p16(0), p16(0), p32(0), p32(uint32_t(data.size())), p32(uint32_t(data.size()));
    p16(uint16_t(name.size())), p16(0), o += name, o += data;
    const uint32_t cd = uint32_t(o.size());
    p32(0x02014b50), p16(20), p16(10), p16(0), p16(method), p16(0), p16(0), p32(0), p32(uint32_t(data.size())), p32(uint32_t(data.size()));
    p16(uint16_t(name.size())), p16(0), p16(0), p16(0), p16(0), p32(0), p32(0), o += name;
    const uint32_t cdSize = uint32_t(o.size()) - cd;
    p32(0x06054b50), p16(0), p16(0), p16(1), p16(1), p32(cdSize), p32(cd), p16(0);
    std::ofstream(at, std::ios::binary) << o;
}

static std::string slurp(const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

static void testImages(const fs::path &root) {
    namespace img = stillwater::plugins::image;
    CHECK(img::kindOf("/x/Pad.swapp") == img::Kind::App && img::kindOf("Y.SWPLUGIN") == img::Kind::Plugin && img::kindOf("z.zip") == img::Kind::None);
    CHECK(img::folderFor(img::Kind::App) == (root / "Applications").string());

    // A package folder: manifest, app part, an asset.
    const fs::path src = root / "src/pad";
    fs::create_directories(src / "assets");
    auto manifest = [](const char *version) {
        return std::string(R"({"id": "dev.example.pad", "name": "Pad", "version": ")") + version +
               R"(", "parts": {"app": "app.wasm"}, "contributes": {"apps": [{"id": "pad", "windows": [{"id": "main"}]}]}})";
    };
    writeFileAtomic((src / "manifest.json").string(), manifest("1.0.0"));
    std::string wasm(10000, '\0');
    for (size_t i = 0; i < wasm.size(); ++i) wasm[i] = char(i * 7);
    writeFileAtomic((src / "app.wasm").string(), wasm);
    writeFileAtomic((src / "assets/icon.svg").string(), "<svg/>");
    writeFileAtomic((src / ".hidden").string(), "left out");

    // Packed: stored, aligned, read back in place.
    std::string err;
    const fs::path pad = root / "Pad.swapp";
    CHECK(img::pack(src.string(), pad.string(), err));
    img::Index idx;
    CHECK(img::readIndex(pad.string(), idx, err));
    CHECK(idx.entries.size() == 3 && idx.entries[0].name == "manifest.json" && !idx.find(".hidden"));
    for (const auto &e : idx.entries) CHECK(e.offset % 4096 == 0);
    std::string got;
    CHECK(img::readMember(pad.string(), idx, "app.wasm", got, 1 << 20, err) && got == wasm);
    CHECK(!img::pack(src.string(), (root / "Pad.zip").string(), err));  // not an image name

    // An .swapp needs an app part.
    const fs::path noApp = root / "src/noapp";
    fs::create_directories(noApp);
    writeFileAtomic((noApp / "manifest.json").string(), R"({"id": "dev.example.noapp", "parts": {"shell": "shell.wasm"}})");
    writeFileAtomic((noApp / "shell.wasm").string(), "x");
    CHECK(!img::pack(noApp.string(), (root / "NoApp.swapp").string(), err));
    CHECK(img::pack(noApp.string(), (root / "NoApp.swplugin").string(), err));

    // Refusals.
    writeZip(root / "deflated.swapp", "manifest.json", "{}", 8);
    CHECK(!img::readIndex((root / "deflated.swapp").string(), idx, err) && err.find("compressed") != std::string::npos);
    writeZip(root / "escape.swapp", "../manifest.json", "{}", 0);
    CHECK(!img::readIndex((root / "escape.swapp").string(), idx, err) && err.find("leaves") != std::string::npos);
    writeZip(root / "absolute.swapp", "/etc/passwd", "x", 0);
    CHECK(!img::readIndex((root / "absolute.swapp").string(), idx, err));
    writeFileAtomic((root / "junk.swapp").string(), "not a zip at all, just text that goes on long enough");
    CHECK(!img::readIndex((root / "junk.swapp").string(), idx, err));
    {  // a byte of app.wasm changed: its checksum catches it
        std::string bytes = slurp(pad);
        img::Index i2;
        CHECK(img::readIndex(pad.string(), i2, err));
        bytes[size_t(i2.find("app.wasm")->offset + 5)] ^= 0x55;
        std::ofstream(root / "damaged.swapp", std::ios::binary) << bytes;
        CHECK(img::readIndex((root / "damaged.swapp").string(), i2, err));
        CHECK(!img::readMember((root / "damaged.swapp").string(), i2, "app.wasm", got, 1 << 20, err));
        CHECK(img::unpacked((root / "damaged.swapp").string(), i2, "dev.example.damaged", err).empty());
    }

    // Installed (copied): in ~/Applications, found by discover with its unpacked view.
    std::string replaced;
    const std::string at = img::install(pad.string(), false, err, &replaced);
    CHECK(at == (root / "Applications/Pad.swapp").string() && replaced.empty() && fs::exists(pad));
    auto findPad = [&]() -> Package {
        for (auto &p : discover())
            if (p.manifest.id == "dev.example.pad") return p;
        return {};
    };
    Package p = findPad();
    CHECK(p.error.empty() && p.image == at && p.manifest.version == "1.0.0");
    CHECK(p.dir.find((root / "cache/stillwater/packages/dev.example.pad-").string()) == 0);
    CHECK(slurp(fs::path(p.dir) / "app.wasm") == wasm && slurp(fs::path(p.dir) / "assets/icon.svg") == "<svg/>");
    const std::string view1 = p.dir;
    CHECK(findPad().dir == view1);  // the same view again, not a new one

    // A newer version from elsewhere replaces it (moved): one image, a new view.
    writeFileAtomic((src / "manifest.json").string(), manifest("2.0.0"));
    const fs::path pad2 = root / "Downloads/pad-2.0.swapp";
    fs::create_directories(pad2.parent_path());
    CHECK(img::pack(src.string(), pad2.string(), err));
    const std::string at2 = img::install(pad2.string(), true, err, &replaced);
    CHECK(at2 == at && replaced == at && !fs::exists(pad2));
    p = findPad();
    CHECK(p.manifest.version == "2.0.0" && p.dir != view1);

    // The person's own folder of the same id (a developer's) wins over the image.
    const fs::path dev = root / "data/stillwater/plugins/dev.example.pad";
    fs::create_directories(dev);
    writeFileAtomic((dev / "manifest.json").string(), manifest("9.9.9"));
    p = findPad();
    CHECK(p.image.empty() && p.manifest.version == "9.9.9");
    fs::remove_all(dev);

    // A broken image is listed (by its file name), not loaded.
    fs::copy_file(root / "deflated.swapp", root / "Applications/Broken.swapp");
    bool listed = false;
    for (const auto &q : discover()) listed |= q.manifest.id == "Broken.swapp" && !q.error.empty();
    CHECK(listed);
}

// contributes.fileActions (Files' menu entries) and the type matcher; the approved list in plugins.json.
static void testFileActions(const fs::path &root) {
    Manifest m;
    std::string err;
    CHECK(parseManifest(R"({"id": "dev.example.edit", "parts": {"app": "app.wasm"},
        "contributes": {"apps": [{"id": "editor", "windows": [{"id": "main", "kind": "window"}]}],
          "fileActions": [
            {"id": "edit", "title": "Edit", "titleMany": "Edit {n} images", "icon": "edit", "app": "editor", "types": ["image/*", ".qoi"], "max": 500},
            {"id": "one", "title": "Open one", "app": "editor", "types": ["image/png"], "multiple": false},
            {"id": "lost", "app": "nowhere", "types": ["image/*"]},
            {"id": "all", "app": "editor", "types": ["*/*"]},
            {"id": "edit", "app": "editor", "types": ["image/*"]}]}})", m, err));
    CHECK(m.fileActions.size() == 2);
    const FileActionDecl *e = m.fileAction("edit");
    CHECK(e && e->multiple && e->max == 256 && e->titleMany == "Edit {n} images" && e->types.size() == 2);
    CHECK(m.fileAction("one") && m.fileAction("one")->max == 1);
    CHECK(!m.fileAction("lost") && !m.fileAction("all"));
    CHECK(fileTypeMatches("Photo.JPG", e->types) && fileTypeMatches("a.webp", e->types) && fileTypeMatches("x.qoi", e->types));
    CHECK(!fileTypeMatches("song.mp3", e->types) && !fileTypeMatches("README", e->types));
    CHECK(fileTypeMatches("a.png", m.fileAction("one")->types) && !fileTypeMatches("a.jpg", m.fileAction("one")->types));

    EnabledList l;
    l.load();
    l.enable("dev.example.edit", 0);
    l.setFileActions("dev.example.edit", {"edit"});
    CHECK(l.save());
    EnabledList r;
    r.load();
    CHECK(r.fileActionOn("dev.example.edit", "edit") && !r.fileActionOn("dev.example.edit", "one"));
    r.disable("dev.example.edit");
    CHECK(!r.fileActionOn("dev.example.edit", "edit"));
    (void)root;
}

static void testLanguages(const fs::path &root) {
    namespace img = stillwater::plugins::image;
    Manifest m;
    std::string err;
    // Data-only language pack needs no wasm part.
    CHECK(parseManifest(R"json({
        "id": "org.example.lang.fr",
        "name": "French Pack",
        "version": "1.0.0",
        "sdk": "1",
        "contributes": {
            "languages": [
                {
                    "locale": "fr_FR",
                    "nativeName": "Français",
                    "direction": "ltr",
                    "ui": { "catalog": "ui/fr_FR.json", "fonts": ["assets/f.ttf", "../bad.ttf"] },
                    "input": {
                        "id": "fr-azerty",
                        "title": "French (AZERTY)",
                        "badge": "FR",
                        "xkb": { "layout": "fr", "variant": "oss" },
                        "ime": { "kind": "none" },
                        "autocorrect": {
                            "freq": "ac/fr.freq",
                            "hunspell": ["ac/fr.aff", "ac/fr.dic"],
                            "fixes": "ac/fixes.txt",
                            "keyboard": "ac/azerty.json"
                        }
                    }
                }
            ]
        }
    })json", m, err));
    CHECK(err.empty() && m.languages.size() == 1);
    const auto *ld = m.language("fr_FR");
    CHECK(ld && ld->nativeName == "Français" && ld->ui && ld->ui->catalog == "ui/fr_FR.json" && ld->ui->fonts.size() == 1);
    CHECK(ld->inputs.size() == 1 && ld->inputs[0].xkb.layout == "fr" && ld->inputs[0].xkb.variant == "oss");
    CHECK(ld->inputs[0].autocorrect.dic == "ac/fr.dic" && ld->inputs[0].autocorrect.aff == "ac/fr.aff");
    CHECK(m.inputSource("fr-azerty").second == &ld->inputs[0]);
    CHECK(m.warnings.size() == 1);  // "../bad.ttf"

    // Missing parts.ime fails when ime.kind == "wasm".
    Manifest badIme;
    CHECK(!parseManifest(R"({
        "id": "org.example.lang.ja",
        "contributes": {
            "languages": [{"locale": "ja_JP", "input": {"id": "ja", "ime": {"kind": "wasm"}}}]
        }
    })", badIme, err));
    CHECK(err.find("parts.ime") != std::string::npos);

    // Pack and install a .swlang image into ~/Languages.
    const fs::path src = root / "lang-src";
    fs::create_directories(src / "ui");
    fs::create_directories(src / "ac");
    writeFileAtomic((src / "manifest.json").string(), R"json({
        "id": "org.example.lang.fr",
        "name": "French Pack",
        "version": "1.0.0",
        "sdk": "1",
        "contributes": {
            "languages": [{
                "locale": "fr_FR",
                "nativeName": "Français",
                "ui": { "catalog": "ui/fr_FR.json" },
                "input": { "id": "fr-azerty", "title": "French (AZERTY)", "badge": "FR", "xkb": { "layout": "fr" } }
            }]
        }
    })json");
    writeFileAtomic((src / "ui/fr_FR.json").string(),
                    R"({"locale":"fr_FR","direction":"ltr","messages":{"hello":{"other":"Bonjour"}}})");
    const fs::path outLang = root / "French.swlang";
    CHECK(img::kindOf(outLang.string()) == img::Kind::Lang);
    CHECK(img::pack(src.string(), outLang.string(), err));
    const std::string installed = img::install(outLang.string(), false, err);
    CHECK(!installed.empty() && installed.find((root / "Languages/French Pack.swlang").string()) == 0);

    // Enable and collect input sources + LanguageConfig persistence.
    EnabledList on;
    on.load();
    on.enable("org.example.lang.fr", 0);
    CHECK(on.save());
    const auto sources = collectInputSources();
    bool hasDefault = false, hasFr = false;
    for (const auto &s : sources) {
        if (s.id == "default" && s.isDefault) hasDefault = true;
        if (s.id == "org.example.lang.fr/fr-azerty" && s.xkb.layout == "fr") hasFr = true;
    }
    CHECK(hasDefault && hasFr);

    LanguageConfig cfg;
    cfg.activeInput = "default";
    cfg.inputSources = {"default", "org.example.lang.fr/fr-azerty"};
    cfg.imeMode = "external";
    CHECK(cfg.save());
    LanguageConfig loaded;
    CHECK(loaded.load());
    CHECK(loaded.imeMode == "external" && loaded.inputSources.size() == 2);
    CHECK(nextInputSourceId(loaded, sources) == "org.example.lang.fr/fr-azerty");
    loaded.activeInput = "org.example.lang.fr/fr-azerty";
    CHECK(nextInputSourceId(loaded, sources) == "default");

    const auto uiLangs = collectUiLanguages();
    CHECK(uiLangs.size() >= 2);
    LanguageConfig uiCfg;
    uiCfg.uiLanguage = "org.example.lang.fr/fr_FR";
    CHECK(uiCfg.save());
    const auto synced = syncGlobalUiLanguage();
    CHECK(synced.locale == "fr_FR" && stillwater::i18n::tr("hello", "Hello") == "Bonjour");
    uiCfg.uiLanguage = "default";
    CHECK(uiCfg.save());
    CHECK(syncGlobalUiLanguage().isDefault && stillwater::i18n::tr("hello", "Hello") == "Hello");

    CHECK(resolvePackageAsset(src.string(), "ui/fr_FR.json") == fs::weakly_canonical(src / "ui/fr_FR.json").string());
    CHECK(resolvePackageAsset(src.string(), "../etc/passwd").empty());
}

int main() {
    testManifest();
    testApps();
    char tmpl[] = "/tmp/sw-plugins-test-XXXXXX";
    if (!mkdtemp(tmpl)) return 2;
    const fs::path root = tmpl;
    setenv("HOME", tmpl, 1);
    setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
    setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
    setenv("XDG_CACHE_HOME", (root / "cache").c_str(), 1);
    testFiles(root);
    testNet(root);
    testImages(root);
    testFileActions(root);
    testLanguages(root);
    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("plugin_package_test: ok\n");
    return failures ? 1 : 0;
}
