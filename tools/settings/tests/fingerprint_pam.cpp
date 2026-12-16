// Settings' fingerprint card: reading the PAM stack (includes, substacks, bracketed controls,
// comments), the install hint per distribution and the commands pkexec runs.
#undef NDEBUG
#include "fingerprint_pam.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static void put(const fs::path &p, const std::string &s, bool exec = false) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << s;
    if (exec) fs::permissions(p, fs::perms::owner_all);
}

int main() {
    using namespace settings;
    char tmpl[] = "/tmp/fp-pam-XXXXXX";
    const fs::path root = ::mkdtemp(tmpl);
    const std::string r = root.string();

    // Ubuntu as it was: the module installed, the profile off.
    put(root / "etc/pam.d/common-auth",
        "auth\t[success=2 default=ignore]\tpam_unix.so nullok\n"
        "# auth sufficient pam_fprintd.so   (a comment doesn't count)\n"
        "auth\trequisite\t\t\tpam_deny.so\n");
    put(root / "etc/pam.d/sudo", "#%PAM-1.0\nsession required pam_env.so\n@include common-auth\n");
    put(root / "usr/lib/pam.d/polkit-1", "@include common-auth\n@include common-account\n");
    put(root / "usr/lib/x86_64-linux-gnu/security/pam_fprintd.so", "");
    put(root / "usr/share/pam-configs/fprintd", "Name: Fingerprint authentication\n");
    put(root / "usr/sbin/pam-auth-update", "#!/bin/sh\n", true);
    put(root / "etc/os-release", "NAME=\"Ubuntu\"\nID=ubuntu\nID_LIKE=debian\n");
    FpPam p = fpPamProbe(r);
    assert(p.module && !p.sudo && !p.polkit && !p.on());
    assert(p.tool == FpPam::Tool::Debian && p.toolPath == "/usr/sbin/pam-auth-update");
    assert(p.installHint == "sudo apt install libpam-fprintd");
    const auto cmd = fpPamCommand(p, true);
    assert(cmd.size() == 5 && cmd[0] == "/usr/bin/env" && cmd[3] == "--enable" && cmd[4] == "fprintd");

    // pam-auth-update --enable fprintd: the bracketed control, through both includes.
    put(root / "etc/pam.d/common-auth",
        "auth\t[success=3 default=ignore]\tpam_fprintd.so max-tries=1 timeout=10\n"
        "auth\t[success=2 default=ignore]\tpam_unix.so nullok try_first_pass\n");
    p = fpPamProbe(r);
    assert(p.sudo && p.polkit && p.on());

    // Fedora's authselect: substack, include, a "-auth" line; our setup tool wins when installed.
    fs::remove_all(root / "etc/pam.d");
    fs::remove_all(root / "usr/lib/pam.d");
    put(root / "etc/pam.d/sudo", "auth include system-auth\n");
    put(root / "etc/pam.d/polkit-1", "auth substack password-auth\n");
    put(root / "etc/pam.d/system-auth", "-auth sufficient pam_fprintd.so\nauth sufficient pam_unix.so\n");
    put(root / "etc/pam.d/password-auth", "auth sufficient pam_unix.so\n");
    put(root / "usr/local/bin/stillwater-system-setup", "#!/bin/sh\n", true);
    put(root / "etc/os-release", "ID=fedora\n");
    p = fpPamProbe(r);
    assert(p.sudo && !p.polkit && p.on());
    assert(p.tool == FpPam::Tool::Setup && fpPamCommand(p, false) == (std::vector<std::string>{"/usr/local/bin/stillwater-system-setup", "fingerprint", "off"}));
    assert(p.installHint == "sudo dnf install fprintd-pam");

    // A loop of includes ends; a missing service is off; no module, no tool.
    put(root / "etc/pam.d/a", "@include b\n");
    put(root / "etc/pam.d/b", "@include a\n");
    assert(!pamStackUses(r, "a", "pam_fprintd") && !pamStackUses(r, "nothing", "pam_fprintd"));
    assert(!pamStackUses(r, "../etc/pam.d/sudo", "pam_fprintd"));
    fs::remove_all(root / "usr");
    p = fpPamProbe(r);
    assert(!p.module && p.tool == FpPam::Tool::None && fpPamCommand(p, true).empty());
    assert(fpInstallHint("ID=\"opensuse-tumbleweed\"\nID_LIKE=\"opensuse suse\"\n") == "sudo zypper install fprintd-pam");
    assert(fpInstallHint("ID=gentoo\n") == "Install your distribution's pam_fprintd package");

    fs::remove_all(root);
    std::puts("ok");
}
