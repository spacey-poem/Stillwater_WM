// libs/plugins: manifest parsing, discovery, the enabled list, settings files.
#include "plugins/image.hpp"
#include "plugins/signature.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "util/i18n.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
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

// A sealed bar's hints (clamped, unknown indicator: dot) and a package's icon pictures
// (iconFile: inside its assets/ only).
static void testSealedBar(const fs::path &root) {
    Manifest m;
    std::string err;
    CHECK(parseManifest(R"({"id": "dev.example.tide", "parts": {"shell": "shell.wasm"},
        "contributes": {"barStyles": [
            {"id": "tide", "edge": "bottom", "thickness": 56,
             "sealed": {"iconSize": 99, "spacing": 6, "radius": -4, "indicator": "sparkles"}},
            {"id": "plain"}, {"id": "on", "sealed": true}]}})", m, err));
    CHECK(m.barStyles.size() == 3);
    const auto &h = m.barStyles[0].hints;
    CHECK(m.barStyles[0].sealed && h.iconSize == 48 && h.spacing == 6 && h.radius == 0 && h.padding < 0 && h.indicator == "dot");
    CHECK(!m.barStyles[1].sealed && m.barStyles[2].sealed && m.barStyles[2].hints.iconSize < 0);
    // The icon pack: glyph names only; one picture or a light/dark pair.
    Manifest pack;
    CHECK(parseManifest(R"({"id": "dev.example.pack", "parts": {"shell": "shell.wasm"},
        "contributes": {"barStyles": [{"id": "p", "sealed": {"statusIcons": {
            "wifi": "assets/w.svg", "notifications": {"light": "assets/l.svg", "dark": "assets/d.svg"},
            "Bad Name": "assets/x.svg", "../x": "assets/x.svg", "empty": {}, "dark_only": {"dark": "assets/d.svg"}}}}]}})", pack, err));
    const auto &icons = pack.barStyles[0].hints.statusIcons;
    CHECK(icons.size() == 3 && icons.at("wifi").light == "assets/w.svg" && icons.at("wifi").dark == "assets/w.svg");
    CHECK(icons.at("notifications").light == "assets/l.svg" && icons.at("notifications").dark == "assets/d.svg");
    CHECK(icons.at("dark_only").light == "assets/d.svg");

    const fs::path pkg = root / "iconpkg";
    fs::create_directories(pkg / "assets" / "sub");
    { std::ofstream(pkg / "assets" / "sub" / "a.svg") << "<svg/>"; }
    { std::ofstream(root / "outside.svg") << "<svg/>"; }
    fs::create_symlink(root / "outside.svg", pkg / "assets" / "out.svg");
    CHECK(iconFile(pkg.string(), "assets/sub/a.svg") == fs::canonical(pkg / "assets" / "sub" / "a.svg").string());
    CHECK(iconFile(pkg.string(), "asset:sub/a.svg") == iconFile(pkg.string(), "assets/sub/a.svg"));
    CHECK(iconFile(pkg.string(), "assets/out.svg").empty());       // a link out of the package
    CHECK(iconFile(pkg.string(), "assets/../../outside.svg").empty());
    CHECK(iconFile(pkg.string(), "assets/missing.svg").empty());
    CHECK(iconFile(pkg.string(), "edit_note").empty());            // a glyph name is no file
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

void writeText(const fs::path &p, const std::string &t) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << t;
}

// Signed packages: what a signature covers, whose an id is, what may replace what.
void testSigned(const fs::path &root) {
    namespace img = image;
    namespace sig = signature;
    std::string a, aPub, b, bPub, err, key;
    CHECK(sig::generate(a, aPub, err) && sig::generate(b, bPub, err) && a != b && aPub.size() == 64 && sig::publicOf(a) == aPub);
    // RFC 8032, 7.1 TEST 1: the key derivation is Ed25519's
    CHECK(sig::publicOf("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60") == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    CHECK(sig::sha256Hex("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const fs::path src = root / "signed-src";
    auto version = [&](const std::string &v, const std::string &code = "code") {
        writeText(src / "manifest.json", R"({"id":"dev.example.signed","name":"Signed","version":")" + v + R"(","sdk":"1","parts":{"app":"app.wasm"},"contributes":{"apps":[{"id":"main","title":"Signed"}]}})");
        writeText(src / "app.wasm", code);
        writeText(src / "assets/a.txt", "asset");
    };
    auto make = [&](const std::string &name, const std::string &secret) {
        const std::string out = (root / name).string();
        CHECK(img::pack(src.string(), out, err, secret));
        return out;
    };
    auto who = [&](const std::string &path) {
        img::Index i;
        std::string k, e;
        if (!img::readIndex(path, i, e)) return "unreadable: " + e;
        return img::signer(path, i, k, e) ? k : "bad: " + e;
    };
    version("1.0.0");
    const std::string a1 = make("a1.swapp", a);
    CHECK(who(a1) == aPub);
    CHECK(who(make("plain.swapp", "")) == "");
    std::string x, y;
    CHECK(readFile(a1, x) && readFile(make("a1-again.swapp", a), y) && x == y);  // the same bytes every time

    // Changed after signing, each with its checksums right (a package taken apart and packed again)
    auto repacked = [&](const std::string &name, const std::function<void(const fs::path &)> &change) {
        const fs::path d = root / ("x-" + name);
        img::Index i;
        std::string t;
        CHECK(img::readIndex(a1, i, err));
        for (const auto &e : i.entries) {
            CHECK(img::readMember(a1, i, e.name, t, 1 << 20, err));
            writeText(d / e.name, t);
        }
        change(d);
        const std::string out = (root / (name + ".swapp")).string();
        const std::string cmd = "cd '" + d.string() + "' && python3 -c \"import zipfile,os,sys\nz=zipfile.ZipFile(sys.argv[1],'w')\n"
                                "[z.write(os.path.join(r,f)[2:]) for r,_,fs in os.walk('.') for f in fs]\nz.close()\" '" + out + "'";
        CHECK(std::system(cmd.c_str()) == 0);
        return out;
    };
    CHECK(who(repacked("same", [](const fs::path &) {})) == aPub);  // any packer's archive of the same files
    CHECK(who(repacked("code", [](const fs::path &d) { writeText(d / "app.wasm", "evil"); })).rfind("bad: app.wasm", 0) == 0);
    CHECK(who(repacked("added", [](const fs::path &d) { writeText(d / "more.txt", "x"); })).rfind("bad:", 0) == 0);
    CHECK(who(repacked("gone", [](const fs::path &d) { fs::remove(d / "assets/a.txt"); })).rfind("bad:", 0) == 0);
    CHECK(who(repacked("swapped", [](const fs::path &d) { fs::rename(d / "assets/a.txt", d / "assets/b.txt"); })).rfind("bad:", 0) == 0);
    auto inSignature = [&](const std::string &name, const std::string &from, const std::string &to) {
        return who(repacked(name, [&](const fs::path &d) {
            std::string t;
            readFile((d / "SIGNATURE").string(), t);
            const size_t at = t.find(from);
            CHECK(at != std::string::npos);
            t.replace(at, from.size(), to);
            writeText(d / "SIGNATURE", t);
        }));
    };
    CHECK(inSignature("otherkey", aPub, bPub) == "bad: its signature is wrong");  // claimed by someone else
    CHECK(inSignature("list", "assets/a.txt", "assets/c.txt") == "bad: its signature is wrong");
    CHECK(inSignature("magic", "signature 1", "signature 2").rfind("bad:", 0) == 0);
    CHECK(inSignature("empty", "key ", "").rfind("bad:", 0) == 0);

    // Installing: the first signed one takes the id, its publisher's updates go in, nobody else's.
    auto claimOf = [&](const std::string &path) {
        img::Index i;
        std::string t, k, why;
        Manifest m;
        CHECK(img::readIndex(path, i, err) && img::readMember(path, i, "manifest.json", t, 1 << 20, err) && parseManifest(t, m, err) && img::signer(path, i, k, err));
        return img::claim(m, k, why);
    };
    auto found = [&]() -> Package {
        for (auto &p : discover())
            if (p.manifest.id == "dev.example.signed") return p;
        return {};
    };
    version("0.9.0");
    const std::string plain0 = make("plain0.swapp", "");
    CHECK(claimOf(plain0) == img::Claim::New);
    CHECK(!img::install(plain0, false, err).empty() && found().publisher.empty() && found().error.empty());
    CHECK(claimOf(a1) == img::Claim::Unconfirmed);  // an unsigned one is there: no telling
    CHECK(claimOf((root / "plain.swapp").string()) == img::Claim::Unconfirmed);
    CHECK(!img::install(a1, false, err).empty());
    CHECK(found().publisher == aPub && found().error.empty() && found().manifest.version == "1.0.0");
    version("2.0.0");
    const std::string a2 = make("a2.swapp", a), b2 = make("b2.swapp", b), plain2 = make("plain2.swapp", "");
    CHECK(claimOf(a2) == img::Claim::New && claimOf(b2) == img::Claim::Refused && claimOf(plain2) == img::Claim::Refused);
    CHECK(img::install(b2, false, err).empty() && err.find("another author") != std::string::npos);
    CHECK(img::install(plain2, false, err).empty() && err.find("isn’t signed") != std::string::npos);
    CHECK(img::install((root / "code.swapp").string(), false, err).empty() && err.find("app.wasm") != std::string::npos);
    CHECK(found().manifest.version == "1.0.0");
    // Put in the folder by hand, newer: it neither runs nor hides the real one
    fs::copy_file(b2, root / "Applications/zz.swapp");
    CHECK(found().manifest.version == "1.0.0" && found().error.empty());
    fs::remove(img::install(a2, false, err));
    CHECK(found().manifest.version == "2.0.0" && found().error.find("someone else") != std::string::npos);  // alone: shown, not run
    fs::remove(root / "Applications/zz.swapp");
    CHECK(claimOf(b2) == img::Claim::Refused);  // uninstalled: the name stays its publisher's
    {
        EnabledList l;
        l.load();
        CHECK(l.publisher("dev.example.signed") == aPub);
        l.enable("dev.example.signed", 0);
        l.disable("dev.example.signed");
        CHECK(l.publisher("dev.example.signed") == aPub && l.forgetPublisher("dev.example.signed") && l.save());
    }
    CHECK(claimOf(b2) == img::Claim::New);

    // A package folder, signed in place
    CHECK(img::folderSigner(src.string(), key, err) && key.empty());
    CHECK(img::signFolder(src.string(), a, err) && img::folderSigner(src.string(), key, err) && key == aPub);
    CHECK(who(make("from-signed.swapp", "")) == "");  // packed without a key: no stale signature
    writeText(src / "app.wasm", "changed");
    CHECK(!img::folderSigner(src.string(), key, err) && key.empty());

    // The key file: private, or not used
    std::string why;
    CHECK(sig::readKey((root / "none").string(), why).empty() && why.empty());
    writeText(root / "k", "stillwater-signing-key 1\n" + a + "\n");
    fs::permissions(root / "k", fs::perms(0644));
    CHECK(sig::readKey((root / "k").string(), why).empty() && !why.empty());
    fs::permissions(root / "k", fs::perms(0600));
    CHECK(sig::readKey((root / "k").string(), why) == a && why.empty());
}

#ifdef MYSHELL_DEV_OVERRIDES
// The preinstalled tier: shipped folders that run as a third party's, updated only by images their own
// publisher signed (and newer), never refused back to the shipped one by an older or stranger's image.
static void testPreinstalled(const fs::path &root) {
    namespace img = image;
    namespace sig = signature;
    std::string a, aPub, b, bPub, err;
    CHECK(sig::generate(a, aPub, err) && sig::generate(b, bPub, err));
    const fs::path pre = root / "preinstalled", ship = pre / "dev.example.pre", src = root / "pre-src";
    setenv("STILLWATER_PREINSTALLED_PLUGINS", pre.c_str(), 1);
    auto manifest = [](const std::string &v) {
        return R"({"id":"dev.example.pre","name":"Pre","version":")" + v + R"(","sdk":"1","enabledByDefault":true,"parts":{"shell":"shell.wasm"}})";
    };
    writeText(ship / "manifest.json", manifest("1.0.0"));
    writeText(ship / "shell.wasm", "shipped");
    CHECK(img::signFolder(ship.string(), a, err));
    auto find = [&]() -> Package {
        for (auto &p : discover())
            if (p.manifest.id == "dev.example.pre") return p;
        return {};
    };
    Package p = find();
    CHECK(p.preinstalled && !p.system && p.image.empty() && p.publisher == aPub && p.shippedVersion == "1.0.0");
    EnabledList list;
    list.load();
    CHECK(list.adoptDefaults(discover()) && list.enabled("dev.example.pre"));  // on by default, as a system one

    Manifest m;
    CHECK(parseManifest(manifest("1.1.0"), m, err));
    std::string why;
    CHECK(img::claim(m, aPub, why) == img::Claim::New);
    CHECK(img::claim(m, bPub, why) == img::Claim::Refused);
    CHECK(img::claim(m, "", why) == img::Claim::Refused);
    Manifest old;
    CHECK(parseManifest(manifest("1.0.0"), old, err) && img::claim(old, aPub, why) == img::Claim::Refused);

    auto pack = [&](const std::string &v, const std::string &secret, const std::string &name) {
        fs::remove_all(src);
        writeText(src / "manifest.json", manifest(v));
        writeText(src / "shell.wasm", "update " + v);
        const std::string out = (root / name).string();
        CHECK(img::pack(src.string(), out, err, secret));
        return out;
    };
    // A stranger's image put in the folder by hand: ignored, the shipped one runs.
    const fs::path plugins = img::folderFor(img::Kind::Plugin);
    fs::create_directories(plugins);
    fs::copy_file(pack("2.0.0", b, "stranger.swplugin"), plugins / "Pre.swplugin", fs::copy_options::overwrite_existing);
    p = find();
    CHECK(p.image.empty() && p.dir == fs::weakly_canonical(ship).string());
    // Its author's: an update over it.
    fs::copy_file(pack("1.1.0", a, "update.swplugin"), plugins / "Pre.swplugin", fs::copy_options::overwrite_existing);
    p = find();
    CHECK(p.preinstalled && !p.image.empty() && p.manifest.version == "1.1.0" && p.shipped == fs::weakly_canonical(ship).string());
    // Uninstall updates: the image goes, the shipped one is back.
    fs::remove(plugins / "Pre.swplugin");
    p = find();
    CHECK(p.preinstalled && p.image.empty() && p.manifest.version == "1.0.0");
    // Shipped unsigned: nothing replaces it.
    fs::remove(ship / signature::kMember);
    CHECK(img::claim(m, aPub, why) == img::Claim::Refused);
    unsetenv("STILLWATER_PREINSTALLED_PLUGINS");
}
#endif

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
    testSealedBar(root);
    testNet(root);
    testImages(root);
    testFileActions(root);
    testLanguages(root);
    testSigned(root);
#ifdef MYSHELL_DEV_OVERRIDES
    testPreinstalled(root);
#endif
    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("plugin_package_test: ok\n");
    return failures ? 1 : 0;
}
