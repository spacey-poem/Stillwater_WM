// packages.cpp: rpm's outputs (canned: this test runs where rpm may not), .deb files made here and read by
// Files' own ar + tar (a desktop entry, an icon, a command, a service, a script that adds a software source),
// Flatpak references, repository files and a bundle (a GVariant made here with Python's GLib), and the
// commands each kind of system gets.
#include "packages.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace files;
using P = Packages;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static std::string D;
static int sh(const std::string &cmd) { return std::system(("cd '" + D + "' && ( " + cmd + " ) >/dev/null 2>&1").c_str()); }
static void put(const std::string &rel, const std::string &bytes) {
    fs::create_directories(fs::path(D + "/" + rel).parent_path());
    std::ofstream(D + "/" + rel, std::ios::binary) << bytes;
}
static bool has(const std::vector<std::string> &v, const std::string &s) { return std::find(v.begin(), v.end(), s) != v.end(); }

static void rpmParsers() {
    P::Info in;
    in.format = P::Format::Rpm;
    std::string evr;
    CHECK(P::parseRpmQuery("code\n1.96.2-1734607745.el8\n1.96.2-1734607745.el8\nx86_64\nCode editing. Redefined.\nhttps://code.visualstudio.com/\n"
                           "408529731\nMultiple, see https://code.visualstudio.com/license\nMicrosoft Corporation\n1734607745\ncode-1.96.2-1734607745.el8.src.rpm\n"
                           "Visual Studio Code is a new choice of tool.\nSecond line.",
                           in, &evr));
    CHECK(in.name == "code" && in.version == "1.96.2-1734607745.el8" && evr == "1.96.2-1734607745.el8" && in.arch == "x86_64");
    CHECK(in.size == "389.6 MB" && in.vendor == "Microsoft Corporation" && !in.built.empty() && !in.sourcePackage);
    CHECK(in.description == "Visual Studio Code is a new choice of tool.\nSecond line.");
    P::Info src;
    CHECK(P::parseRpmQuery("tool\n1-1\n1-1\nx86_64\ns\n(none)\n10\nMIT\n(none)\n0\n(none)\n", src, nullptr) && src.sourcePackage && src.homepage.empty());
    CHECK(!P::parseRpmQuery("short\n", src, nullptr));

    // Signatures: rpm 4's words, rpm 6's, a bad digest, none at all
    P::Info s;
    P::parseRpmSignature("code.rpm:\n    Header V4 RSA/SHA256 Signature, key ID be1229cf: NOKEY\n    Header SHA256 digest: OK\n"
                         "    Payload SHA256 digest: OK\n    V4 RSA/SHA256 Signature, key ID be1229cf: NOKEY\n    MD5 digest: OK\n", s);
    CHECK(s.sig == P::Sig::NoKey && s.sigKey == "be1229cf");
    s = {};
    P::parseRpmSignature("f.rpm:\n    Header OpenPGP V4 RSA/SHA256 signature, key fingerprint: 115df9aef857853ee8445d0a0727707ea15b79cc: OK\n"
                         "    Header SHA256 digest: OK\n    Payload SHA256 digest: OK\n", s);
    CHECK(s.sig == P::Sig::Good && s.sigKey == "115df9aef857853ee8445d0a0727707ea15b79cc");
    s = {};
    P::parseRpmSignature("f.rpm:\n    Header V4 RSA/SHA256 Signature, key ID a15b79cc: OK\n    Payload SHA256 digest: BAD (Expected 1 != 2)\n", s);
    CHECK(s.sig == P::Sig::Bad);
    s = {};
    P::parseRpmSignature("f.rpm:\n    Header SHA256 digest: OK\n    Payload SHA256 digest: OK\n    MD5 digest: OK\n", s);
    CHECK(s.sig == P::Sig::None);

    // Who signed it: the short id (rpm 4) or the fingerprint (rpm 6) of the imported keys
    const std::string keys = "a15b79cc\tgpg(Fedora (43) <fedora-43-primary@fedoraproject.org>)\n"
                             "be1229cf\tgpg(Microsoft (Release signing) <gpgsecurity@microsoft.com>)\n";
    CHECK(P::signerFromKeys(keys, "be1229cf") == "Microsoft (Release signing)");
    CHECK(P::signerFromKeys(keys, "115df9aef857853ee8445d0a0727707ea15b79cc") == "Fedora (43)");
    CHECK(P::signerFromKeys("115df9aef857853ee8445d0a0727707ea15b79cc\tFedora (43) <x@y> public key\n", "0727707ea15b79cc") == "Fedora (43)");
    CHECK(P::signerFromKeys(keys, "deadbeef").empty());

    // Scripts
    const auto sc = P::parseRpmScripts("postinstall scriptlet (using /bin/sh):\nif [ \"$1\" = 1 ]; then\n  echo '[code]' > /etc/yum.repos.d/vscode.repo\nfi\n\n"
                                       "preuninstall program: /sbin/ldconfig\n"
                                       "posttrans scriptlet (using /bin/sh):\nupdate-desktop-database\n");
    CHECK(sc.size() == 3);
    if (sc.size() == 3) {
        CHECK(sc[0].when == "After installing" && sc[0].lines == 3);
        CHECK(sc[1].when == "Before removing" && sc[1].lines == 1);
        CHECK(sc[2].when == "After the transaction" && sc[2].lines == 1);
        CHECK(P::sourcesIn(sc[0].text) == std::vector<std::string>{"/etc/yum.repos.d/vscode.repo"});
    }
    CHECK(P::parseRpmScripts("").empty());
    CHECK(P::sourcesIn("YUM=/etc/yum.repos.d/google-chrome.repo; cat > /etc/apt/sources.list.d/x.list; ls /etc/yum.repos.d/").size() == 2);

    // Files, sorted into commands, services, sources
    P::Info c;
    c.files = P::parseRpmFiles("0\tdrwxr-xr-x\t/usr/share/code\n120\t-rwxr-xr-x\t/usr/bin/code\n40\t-rw-r--r--\t/usr/share/applications/code.desktop\n"
                               "900\t-rw-r--r--\t/usr/share/code/a.js\n900\t-rw-r--r--\t/usr/share/code/b.js\n900\t-rw-r--r--\t/usr/share/code/c.js\n"
                               "70\t-rw-r--r--\t/usr/lib/systemd/system/code-tunnel.service\n50\t-rw-r--r--\t/etc/yum.repos.d/vscode.repo\n"
                               "0\tlrwxrwxrwx\t/usr/bin/code-alias\nnot a line\n");
    CHECK(c.files.size() == 9 && c.files[0].dir && c.files[8].link);
    P::classify(c);
    CHECK(c.fileCount == 8);
    CHECK(c.commands == (std::vector<std::string>{"code", "code-alias"}));
    CHECK(c.services == std::vector<std::string>{"code-tunnel.service"});
    CHECK(has(c.sources, "/etc/yum.repos.d/vscode.repo"));
    CHECK(c.mainDir == "/usr/share/code" && c.mainDirCount == 3);
}

static void commands() {
    P::Info r;
    r.read = true;
    r.format = P::Format::Rpm;
    r.source = "/home/a/Downloads/code-1.96.rpm";
    r.name = "code";
    P::System fedora;
    fedora.native = P::Format::Rpm;
    fedora.dnf = true;
    fedora.root = "sudo";
    fedora.flatpak = true;
    CHECK(P::installCommand(r, fedora) == "sudo dnf install './code-1.96.rpm'");
    CHECK(P::removeCommand(r, fedora).empty());  // not installed
    r.installed = true;
    CHECK(P::removeCommand(r, fedora) == "sudo dnf remove 'code'");
    P::System atomic = fedora;
    atomic.atomic = true;
    CHECK(P::installCommand(r, atomic) == "sudo rpm-ostree install './code-1.96.rpm'");
    CHECK(P::removeCommand(r, atomic) == "sudo rpm-ostree uninstall 'code'");
    P::System noSudo = fedora;
    noSudo.root = "pkexec";
    CHECK(P::installCommand(r, noSudo) == "pkexec dnf install './code-1.96.rpm'");
    r.archOk = false;
    CHECK(P::installCommand(r, fedora).empty());
    r.archOk = true;
    r.sourcePackage = true;
    CHECK(P::installCommand(r, fedora).empty());
    r.sourcePackage = false;
    r.source = "/x/it's here.rpm";
    CHECK(P::installCommand(r, fedora) == "sudo dnf install './it'\\''s here.rpm'");

    P::System ubuntu;
    ubuntu.native = P::Format::Deb;
    ubuntu.apt = true;
    ubuntu.root = "sudo";
    CHECK(P::installCommand(r, ubuntu).empty());  // an RPM on Ubuntu
    P::Info d = r;
    d.format = P::Format::Deb;
    d.source = "/x/discord-0.0.78.deb";
    d.name = "discord";
    CHECK(P::installCommand(d, ubuntu) == "sudo apt install './discord-0.0.78.deb'");
    CHECK(P::removeCommand(d, ubuntu) == "sudo apt remove 'discord'");
    CHECK(P::installCommand(d, fedora).empty());

    P::Info f;
    f.read = true;
    f.format = P::Format::FlatpakRef;
    f.source = "/x/org.gimp.GIMP.flatpakref";
    f.id = "org.gimp.GIMP";
    f.branch = "stable";
    CHECK(P::installCommand(f, fedora) == "flatpak install --from './org.gimp.GIMP.flatpakref'");
    f.installed = true;
    CHECK(P::removeCommand(f, fedora) == "flatpak uninstall 'org.gimp.GIMP//stable'");
    f.format = P::Format::FlatpakBundle;
    f.source = "/x/gimp.flatpak";
    CHECK(P::installCommand(f, fedora) == "flatpak install --bundle './gimp.flatpak'");
    P::Info repo;
    repo.read = true;
    repo.format = P::Format::FlatpakRepo;
    repo.source = "/x/Flathub Beta.flatpakrepo";
    CHECK(P::installCommand(repo, fedora) == "flatpak remote-add --if-not-exists --from 'flathubbeta' './Flathub Beta.flatpakrepo'");
    repo.installed = true;
    repo.installedVersion = "flathub-beta";
    CHECK(P::removeCommand(repo, fedora) == "flatpak remote-delete 'flathub-beta'");
    P::System noFlatpak = fedora;
    noFlatpak.flatpak = false;
    CHECK(P::installCommand(f, noFlatpak).empty());
}

static void flatpakFiles() {
    put("gimp.flatpakref", "[Flatpak Ref]\nTitle=GNU Image Manipulation Program\nName=org.gimp.GIMP\nBranch=stable\n"
                           "Url=https://dl.flathub.org/repo/\nSuggestRemoteName=flathub\nHomepage=https://www.gimp.org/\n"
                           "Comment=Create images and edit photographs\nIsRuntime=false\nGPGKey=mQINBFlD2sABEADsiUZUOYBg1UdDaWkEdJYkTSZD68214m8Q1fbrP5AptaUf\n"
                           "RuntimeRepo=https://dl.flathub.org/repo/flathub.flatpakrepo\n");
    P::Info in = P::inspectFile(D + "/gimp.flatpakref", true);
    CHECK(in.read && in.format == P::Format::FlatpakRef);
    CHECK(in.id == "org.gimp.GIMP" && in.branch == "stable" && in.name == "GNU Image Manipulation Program");
    CHECK(in.remoteUrl == "https://dl.flathub.org/repo/" && in.remoteName == "flathub" && in.keyIncluded && !in.isRuntime);
    CHECK(in.summary == "Create images and edit photographs" && in.homepage == "https://www.gimp.org/");
    if (!P::flatpakAvailable()) CHECK(in.note.find("Flatpak isn’t set up") != std::string::npos);

    put("beta.flatpakrepo", "[Flatpak Repo]\nTitle=Flathub beta\nUrl=https://dl.flathub.org/beta-repo/\nGPGKey=abc\n");
    P::Info r = P::inspectFile(D + "/beta.flatpakrepo", true);
    CHECK(r.read && r.name == "Flathub beta" && r.remoteUrl == "https://dl.flathub.org/beta-repo/" && r.keyIncluded);
    if (!P::flatpakAvailable()) CHECK(!r.installed);
    else CHECK(!r.sources.empty() || r.installed);

    put("broken.flatpakref", "[Something]\nName=x\n");
    CHECK(!P::inspectFile(D + "/broken.flatpakref").read);

    // flatpak list's columns: ref, version, installation
    P::Info l;
    l.format = P::Format::FlatpakRef;
    l.id = "org.gimp.GIMP";
    l.branch = "stable";
    P::parseFlatpakList("org.gnome.Platform/x86_64/47\t\tsystem\napp/org.gimp.GIMP/x86_64/stable\t3.0.4\tsystem\n", l);
    CHECK(l.installed && l.installedVersion == "3.0.4" && l.installation == "system" && l.compare == 0);
    P::Info l2 = {};
    l2.format = P::Format::FlatpakBundle;
    l2.id = "org.example.Tide";
    l2.branch = "stable";
    l2.version = "2.1.0";
    P::parseFlatpakList("app/org.example.Tide/x86_64/stable\t2.0.3\tuser\n", l2);
    CHECK(l2.installed && l2.compare > 0 && l2.installation == "user");
    P::Info l3 = {};
    l3.id = "org.other.App";
    P::parseFlatpakList("app/org.gimp.GIMP/x86_64/stable\t3.0.4\tsystem\n", l3);
    CHECK(!l3.installed);

    // Permissions from an app's metadata
    const auto perms = P::flatpakPermissions("[Application]\nname=org.x.App\n\n[Context]\nshared=network;ipc;\nsockets=x11;wayland;pulseaudio;\n"
                                             "filesystems=home;xdg-download:ro;!host;\ndevices=dri;all;\n\n[Session Bus Policy]\norg.freedesktop.Flatpak=talk\n");
    std::vector<std::string> texts;
    for (const auto &p : perms) texts.push_back(p.text + (p.notable ? "!" : ""));
    CHECK(has(texts, "The network"));
    CHECK(has(texts, "Your home folder!"));
    CHECK(has(texts, "Downloads (read-only)"));
    CHECK(has(texts, "Sound"));
    CHECK(has(texts, "X11 (sees other X11 windows)!"));
    CHECK(has(texts, "Every device (cameras, USB, game pads…)!"));
    CHECK(has(texts, "Runs programs outside its sandbox!"));
    CHECK(texts.size() == 7);

    P::Info a;
    P::parseAppstream("<?xml version=\"1.0\"?><component type=\"desktop-application\"><id>org.example.Tide</id><name>Tide</name>"
                      "<name xml:lang=\"de\">Gezeiten</name><summary>Tide tables &amp; charts</summary><project_license>GPL-3.0+</project_license>"
                      "<developer id=\"x\"><name>Harbour Labs</name></developer><description><p>See the tides.</p><ul><li>Charts</li><li>Alarms</li></ul></description>"
                      "<url type=\"homepage\">https://tide.example</url><releases><release version=\"2.1.0\" date=\"2026-11-01\"/><release version=\"2.0.0\"/></releases></component>",
                      a);
    CHECK(a.name == "Tide" && a.summary == "Tide tables & charts" && a.license == "GPL-3.0+" && a.vendor == "Harbour Labs");
    CHECK(a.version == "2.1.0" && a.homepage == "https://tide.example");
    CHECK(a.description == "See the tides.\n• Charts\n• Alarms");
}

static void flatpakBundle() {
    // A bundle as flatpak build-bundle writes one: OSTree's static delta superblock
    put("make_bundle.py", R"PY(
import gzip, struct, sys
import gi
gi.require_version('GLib', '2.0')
from gi.repository import GLib
appdata = gzip.compress(b'<component><id>org.example.Tide</id><name>Tide</name><summary>Tide tables</summary>'
                        b'<releases><release version="2.1.0"/></releases></component>')
png = b'\x89PNG\r\n\x1a\n' + b'\0' * 40
meta = {
  'ref': GLib.Variant('s', 'app/org.example.Tide/x86_64/stable'),
  'origin': GLib.Variant('s', 'https://tide.example/repo/'),
  'runtime-repo': GLib.Variant('s', 'https://dl.flathub.org/repo/flathub.flatpakrepo'),
  'metadata': GLib.Variant('s', '[Application]\nname=org.example.Tide\nruntime=org.gnome.Platform/x86_64/47\n\n[Context]\nshared=network;\nfilesystems=xdg-documents;\n'),
  'appdata': GLib.Variant('ay', appdata),
  'icon-64': GLib.Variant('ay', png),
  'installed-size': GLib.Variant('t', struct.unpack('<Q', struct.pack('>Q', 5 * 1024 * 1024))[0]),
  'gpg-keys': GLib.Variant('ay', b'KEY'),
}
commit = ({}, b'', [], 'subject', 'body', 0, b'\1' * 32, b'\2' * 32)
v = GLib.Variant('(a{sv}tayay(a{sv}aya(say)sstayay)aya(uayttay)a(yaytt))', (meta, 0, b'', b'\3' * 32, commit, [], [], []))
open(sys.argv[1], 'wb').write(v.get_data_as_bytes().get_data())
)PY");
    if (sh("python3 -I make_bundle.py tide.flatpak") != 0) {
        std::fprintf(stderr, "skipped: no python3 with GLib to make a bundle\n");
        return;
    }
    P::Info in = P::inspectFile(D + "/tide.flatpak", true);
    CHECK(in.read && in.format == P::Format::FlatpakBundle);
    CHECK(in.id == "org.example.Tide" && in.arch == "x86_64" && in.branch == "stable" && !in.isRuntime);
    CHECK(in.name == "Tide" && in.summary == "Tide tables" && in.version == "2.1.0");
    CHECK(in.runtime == "org.gnome.Platform/x86_64/47" && in.remoteUrl == "https://tide.example/repo/" && in.keyIncluded);
    CHECK(in.size == "5.0 MB");
    CHECK(in.permissions.size() == 2);
    CHECK(!in.icon.empty() && fs::exists(in.icon));
    put("junk.flatpak", "not a variant at all");
    CHECK(!P::inspectFile(D + "/junk.flatpak").read);
}

static void debs() {
    if (sh("command -v dpkg-deb") != 0) {
        std::fprintf(stderr, "skipped: no dpkg-deb to make .deb files with\n");
        return;
    }
    put("pkg/DEBIAN/control", "Package: harbour-viewer-test\nVersion: 2.4.1-1\nArchitecture: all\nMaintainer: Harbour Labs <dev@harbour.example>\n"
                              "Installed-Size: 120\nHomepage: https://harbour.example\nDescription: Views harbour charts\n Charts of the harbour,\n .\n with tides.\n");
    put("pkg/DEBIAN/postinst", "#!/bin/sh\nset -e\necho 'deb https://harbour.example/apt stable main' > /etc/apt/sources.list.d/harbour.list\n");
    put("pkg/usr/bin/harbour-viewer", "#!/bin/sh\necho hi\n");
    put("pkg/usr/share/applications/harbour-viewer.desktop", "[Desktop Entry]\nType=Application\nName=Harbour Viewer\nName[de]=Hafen\nIcon=harbour-viewer\nExec=harbour-viewer\n");
    put("pkg/usr/share/icons/hicolor/48x48/apps/harbour-viewer.png", std::string("\x89PNG\r\n\x1a\n", 8) + std::string(32, '\0'));
    put("pkg/usr/share/icons/hicolor/256x256/apps/harbour-viewer.png", std::string("\x89PNG\r\n\x1a\n", 8) + std::string(64, '\0'));
    put("pkg/usr/lib/systemd/system/harbour-sync.service", "[Service]\nExecStart=/usr/bin/harbour-viewer\n");
    put("pkg/usr/share/harbour/a.dat", std::string(5000, 'a'));
    put("pkg/usr/share/harbour/b.dat", "b");
    sh("chmod 755 pkg/DEBIAN/postinst pkg/usr/bin/harbour-viewer");
    for (const char *z : {"xz", "zstd", "gzip"}) {
        const std::string name = std::string("harbour-") + z + ".deb";
        if (sh(std::string("dpkg-deb --root-owner-group -Z") + z + " --build pkg " + name) != 0) {
            std::fprintf(stderr, "skipped: dpkg-deb -Z%s\n", z);
            continue;
        }
        const P::Info in = P::inspectFile(D + "/" + name, true);
        CHECK(in.read && in.name == "harbour-viewer-test" && in.version == "2.4.1-1" && in.arch == "all" && in.archOk);
        CHECK(in.summary == "Views harbour charts" && in.description == "Charts of the harbour,\n\nwith tides.");
        CHECK(in.homepage == "https://harbour.example" && in.vendor == "Harbour Labs <dev@harbour.example>" && in.size == "120.0 KB");
        CHECK(!in.installed);
        CHECK(in.scripts.size() == 1 && in.scripts[0].when == "After installing" && in.scripts[0].lines == 3);
        CHECK(has(in.sources, "/etc/apt/sources.list.d/harbour.list"));
        CHECK(in.commands == std::vector<std::string>{"harbour-viewer"});
        CHECK(in.services == std::vector<std::string>{"harbour-sync.service"});
        CHECK(in.apps == std::vector<std::string>{"/usr/share/applications/harbour-viewer.desktop"});
        CHECK(in.appEntries.size() == 1 && in.appEntries[0].name == "Harbour Viewer");
        CHECK(!in.icon.empty() && in.icon.find("/256x256/") != std::string::npos && fs::exists(in.icon));
        CHECK(in.fileCount == 7 && in.mainDir == "/usr/share/harbour");
        CHECK(in.detailed && in.note.empty());
        // Quick: no files kept
        const P::Info quick = P::inspectFile(D + "/" + name, false);
        CHECK(quick.read && quick.files.empty() && quick.apps.size() == 1 && !quick.detailed);
    }
    put("fake.deb", "!<arch>\nnot really");
    const P::Info fake = P::inspectFile(D + "/fake.deb");
    CHECK(!fake.read && !fake.note.empty());
    CHECK(P::arMembers(D + "/pkg/DEBIAN/control").empty());
}

int main() {
    // The commands and notes below are for a Debian-family system, whatever runs the test
    setenv("STILLWATER_PKG_SYSTEM", "deb", 1);
    setenv("STILLWATER_PKG_SYSTEM_NAME", "Test Linux", 1);
    char tmpl[] = "/tmp/packages-test-XXXXXX";
    D = mkdtemp(tmpl);
    setenv("XDG_CACHE_HOME", (D + "/cache").c_str(), 1);
    CHECK(P::formatOf("/x/a.RPM") == P::Format::Rpm && P::formatOf("/x/a.deb") == P::Format::Deb);
    CHECK(P::formatOf("/x/a.flatpakref") == P::Format::FlatpakRef && P::formatOf("/x/a.flatpakrepo") == P::Format::FlatpakRepo);
    CHECK(P::formatOf("/x/a.flatpak") == P::Format::FlatpakBundle && P::formatOf("/x/a.tar.gz") == P::Format::None);
    CHECK(P::systemFormat() == P::Format::Deb && P::systemName() == "Test Linux");
    rpmParsers();
    commands();
    flatpakFiles();
    flatpakBundle();
    debs();
    // An RPM here (no rpm, or the other family): read or not, never installable
    put("x.rpm", "not an rpm");
    const P::Info rpm = P::inspectFile(D + "/x.rpm", true);
    CHECK(!rpm.installable() && !rpm.note.empty());
    fs::remove_all(D);
    if (failures) { std::fprintf(stderr, "%d failed\n", failures); return 1; }
    std::puts("ok");
    return 0;
}
