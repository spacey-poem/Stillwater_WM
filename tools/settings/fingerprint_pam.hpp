// Settings > Lock screen > Fingerprint: whether the system's password prompts take a finger.
// The lock asks fprintd itself; sudo, su and the polkit prompt only do when pam_fprintd is in
// their PAM stack. This reads that stack (no root needed: /etc/pam.d is world-readable) and says
// how to change it: stillwater-system-setup when installed, else the distribution's own tool
// (pam-auth-update's "fprintd" profile, authselect's with-fingerprint), never a hand edit.
#pragma once

#include <string>
#include <vector>

namespace settings {

struct FpPam {
    bool module = false;  // pam_fprintd.so is installed
    bool sudo = false;    // /etc/pam.d/sudo's auth stack has it (through its includes)
    bool polkit = false;  // polkit-1's (the prompt this system draws)
    enum class Tool { None, Setup, Debian, Authselect } tool = Tool::None;
    std::string toolPath;     // the tool's absolute path
    std::string installHint;  // the command that installs pam_fprintd here
    bool on() const { return sudo || polkit; }
};

// Everything under `root` ("" is the real system; the test hands a folder).
FpPam fpPamProbe(const std::string &root = "");
// Does `service`'s auth stack reach a line with `module`? Follows @include, include and substack.
bool pamStackUses(const std::string &root, const std::string &service, const std::string &module);
// The installed stillwater-system-setup, "" without one (also Settings' autologin switch's tool).
std::string systemSetupPath(const std::string &root = "");
// The install command for an /etc/os-release's text.
std::string fpInstallHint(const std::string &osRelease);
// What pkexec runs to turn it on or off (argv, the program first); empty when there's no tool.
std::vector<std::string> fpPamCommand(const FpPam &p, bool on);

}  // namespace settings
