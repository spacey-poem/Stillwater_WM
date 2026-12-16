// windows_apps.cpp on a made-up home: what counts as a Windows program, installers, prefixes and the
// runner each one gets, Proton builds found and ordered, and a run's command, environment and log.
#include "windows_apps.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace files::winapps;

namespace {

int failures = 0;

void check(const char *what, bool ok) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s\n", what);
}

void write(const fs::path &p, const std::string &data, bool exec = false) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << data;
    if (exec) fs::permissions(p, fs::perms::owner_all, fs::perm_options::add);
}

std::string read(const fs::path &p) {
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f), {}};
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/winapps-test-XXXXXX";
    if (!::mkdtemp(tmpl)) return 2;
    const fs::path root = tmpl;
    const fs::path home = root / "home";
    ::setenv("HOME", home.c_str(), 1);
    ::unsetenv("XDG_DATA_HOME");
    ::unsetenv("XDG_STATE_HOME");
    const fs::path bin = root / "bin";
    ::setenv("PATH", (bin.string() + ":/usr/bin:/bin").c_str(), 1);

    // Stand-ins: wine and umu-run write what they were given (argv, WINEPREFIX, PROTONPATH)
    const std::string record = "#!/bin/sh\n[ \"$1\" = --version ] && { echo 'wine-9.22 (Staging)'; exit 0; }\n"
                               "echo \"$0 $*|$WINEPREFIX|$PROTONPATH|$GAMEID\" > \"" + (root / "ran").string() + "\"\n";
    write(bin / "wine", record, true);
    write(home / ".local/share/lutris/runtime/umu/umu-run", record, true);
    const fs::path compat = home / ".local/share/Steam/compatibilitytools.d";
    write(compat / "GE-Proton9-27/proton", "", true);
    write(compat / "GE-Proton11-17/proton", "", true);
    write(compat / "not-a-build/readme", "");

    const std::string mz = std::string("MZ") + std::string(126, '\0');
    const fs::path dl = home / "Downloads";
    write(dl / "tool.exe", mz);
    write(dl / "Game Setup.EXE", mz);
    write(dl / "fake.exe", "not a program");
    write(dl / "thing.msi", std::string("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) + std::string(100, '\0'));
    write(dl / "renamed.msi", mz);

    check("an .exe with MZ is a Windows program", isWindowsProgram((dl / "tool.exe").string()));
    check("the extension in any case", isWindowsProgram((dl / "Game Setup.EXE").string()));
    check("an .exe without MZ is not", !isWindowsProgram((dl / "fake.exe").string()));
    check("an .msi with the compound-file header is", isWindowsProgram((dl / "thing.msi").string()));
    check("an .msi without it is not", !isWindowsProgram((dl / "renamed.msi").string()));
    check("setup in the name is an installer", isInstaller((dl / "Game Setup.EXE").string()));
    check("an .msi is an installer", isInstaller((dl / "thing.msi").string()));
    check("a plain tool is not", !isInstaller((dl / "tool.exe").string()));
    check("slug", slug("My Game  Setup (x64)") == "my-game-setup-x64");
    check("slug of nothing usable", slug("…") == "program");

    // What is installed
    check("wine found", wineAvailable() && wine().label == "Wine 9.22");
    const auto builds = protonBuilds();
    check("two Proton builds", builds.size() == 2);
    check("newest first", !builds.empty() && builds.front().label == "GE-Proton11-17");
    check("umu-run from Lutris", umuRun() == (home / ".local/share/lutris/runtime/umu/umu-run").string());
    check("proton available", protonAvailable());

    // Plans
    const std::string windows = (home / ".local/share/stillwater/windows").string();
    Plan p;
    check("auto picks Proton", plan((dl / "tool.exe").string(), "auto", false, false, &p) && p.runner.kind == RunnerKind::Proton);
    check("in the shared Proton prefix", p.prefix == windows + "/shared-proton" && p.newPrefix && !p.ownPrefix);
    check("wine preferred", plan((dl / "tool.exe").string(), "wine", false, false, &p) && p.runner.kind == RunnerKind::Wine &&
                                p.prefix == windows + "/shared-wine");
    check("an installer gets its own prefix", plan((dl / "Game Setup.EXE").string(), "wine", false, false, &p) &&
                                                  p.ownPrefix && p.prefix == windows + "/game-setup");
    check("unless shared", plan((dl / "Game Setup.EXE").string(), "wine", false, true, &p) && !p.ownPrefix &&
                               p.prefix == windows + "/shared-wine");

    // A program inside a prefix keeps the prefix and its runner
    const fs::path pre = home / "Games/old";
    write(pre / "system.reg", "");
    write(pre / "drive_c/Program Files/Old/old.exe", mz);
    write(pre / "drive_c/Program Files/Old/setup.exe", mz);
    check("enclosing prefix", enclosingPrefix((pre / "drive_c/Program Files/Old/old.exe").string()) == pre.string());
    check("no prefix for Downloads", enclosingPrefix((dl / "tool.exe").string()).empty());
    check("an unmarked prefix is Wine's", prefixKind(pre.string()) == RunnerKind::Wine);
    check("auto keeps the prefix's Wine", plan((pre / "drive_c/Program Files/Old/old.exe").string(), "auto", false, false, &p) &&
                                              p.insidePrefix && p.prefix == pre.string() && p.runner.kind == RunnerKind::Wine);
    check("an installer inside a prefix stays there", plan((pre / "drive_c/Program Files/Old/setup.exe").string(), "auto", false, false, &p) &&
                                                          !p.ownPrefix && p.prefix == pre.string());
    check("forced Proton", plan((pre / "drive_c/Program Files/Old/old.exe").string(), "proton", true, false, &p) &&
                               p.runner.kind == RunnerKind::Proton);
    write(pre / "version", "1");
    check("Proton's files say Proton", prefixKind(pre.string()) == RunnerKind::Proton);
    write(pre / ".stillwater-runner", "wine /usr/bin/wine\n");
    check("the marker wins", prefixKind(pre.string()) == RunnerKind::Wine);

    // A run: the runner's command, the prefix in the environment, the marker, the log
    auto waitRan = [&] {
        for (int i = 0; i < 100 && !fs::exists(root / "ran"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        std::string s = read(root / "ran");
        fs::remove(root / "ran");
        return s;
    };
    check("plan msi", plan((dl / "thing.msi").string(), "auto", false, false, &p));
    check("run msi", run((dl / "thing.msi").string(), p));
    {
        const std::string ran = waitRan();
        check("umu-run msiexec /i", ran.find("umu-run msiexec /i " + (dl / "thing.msi").string()) != std::string::npos);
        check("WINEPREFIX, PROTONPATH, GAMEID", ran.find("|" + windows + "/thing|" + (compat / "GE-Proton11-17").string() + "|umu-default") != std::string::npos);
        check("marker written", read(windows + "/thing/.stillwater-runner").rfind("proton ", 0) == 0);
        check("log made", fs::exists(home / ".local/state/stillwater/windows/thing.log"));
        if (failures) std::printf("  ran: %s\n", ran.c_str());
    }
    check("plan wine", plan((dl / "tool.exe").string(), "wine", true, false, &p));
    check("run wine", run((dl / "tool.exe").string(), p));
    {
        const std::string ran = waitRan();
        check("wine tool.exe in the shared prefix", ran.find("wine " + (dl / "tool.exe").string() + "|" + windows + "/shared-wine|") != std::string::npos);
    }

    // Isolation: the bwrap command line
    {
        Isolation iso{"/usr/bin/bwrap", "/home/u", "/run/user/7", "wayland-1", "/tmp/.X11-unix", ""};
        Plan ip;
        ip.runner.kind = RunnerKind::Wine;
        ip.runner.path = "/home/u/.local/share/lutris/runners/wine/wine-ge-8/bin/wine";
        ip.prefix = "/home/u/.local/share/stillwater/windows/shared-wine";
        const auto a = isolatedCommand(iso, "/home/u/Downloads/tool.exe", ip, {ip.runner.path, "/home/u/Downloads/tool.exe"});
        std::string line;
        for (const auto &x : a) line += x + " ";
        auto has = [&](const std::string &s) { return line.find(s) != std::string::npos; };
        auto pos = [&](const std::string &s) { return line.find(s); };
        check("bwrap first", a.front() == "/usr/bin/bwrap");
        check("home hidden", has("--tmpfs /home/u "));
        check("prefix writable", has("--bind " + ip.prefix + " " + ip.prefix + " "));
        check("its folder read-only", has("--ro-bind /home/u/Downloads /home/u/Downloads "));
        check("binds after the home tmpfs", pos("--tmpfs /home/u ") < pos("--bind " + ip.prefix) && pos("--tmpfs /home/u ") < pos("--ro-bind /home/u/Downloads"));
        check("runtime dir private", has("--perms 0700 --dir /run/user/7 ") && has("--ro-bind-try /run/user/7/wayland-1 "));
        check("pulse socket", has("/run/user/7/pulse/native"));
        check("no session bus socket", !has("/run/user/7/bus"));
        check("X11 sockets", has("--ro-bind-try /tmp/.X11-unix /tmp/.X11-unix"));
        check("Lutris's wine build", has("--ro-bind /home/u/.local/share/lutris/runners/wine/wine-ge-8 "));
        check("network kept", !has("--unshare-net") && !has("--unshare-all"));
        check("inner command last", line.size() > 40 && line.rfind("-- " + ip.runner.path + " /home/u/Downloads/tool.exe ") != std::string::npos);
        // A program inside its prefix: no read-only bind over its own folder
        const auto b = isolatedCommand(iso, ip.prefix + "/drive_c/Game/game.exe", ip, {"wine", "game.exe"});
        std::string line2;
        for (const auto &x : b) line2 += x + " ";
        check("in the prefix: writable", line2.find("--ro-bind " + ip.prefix + "/drive_c/Game") == std::string::npos);
        if (failures) std::printf("  isolated: %s\n", line.c_str());
    }

    fs::remove_all(root);
    if (failures) { std::printf("%d failed\n", failures); return 1; }
    std::printf("windows_apps: all passed\n");
    return 0;
}
