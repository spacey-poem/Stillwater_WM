#include "fingerprint_pam.hpp"

#include <fstream>
#include <glob.h>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace settings {
namespace {

bool isFile(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool isExec(const std::string &p) { return isFile(p) && ::access(p.c_str(), X_OK) == 0; }

std::string slurp(const std::string &p) {
    std::ifstream f(p);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// A PAM file's words; a [ ... ] control is one word.
std::vector<std::string> words(const std::string &line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    std::string w;
    while (in >> w) {
        if (w.front() == '[' && w.back() != ']') {
            std::string more;
            while (in >> more) {
                w += " " + more;
                if (more.back() == ']') break;
            }
        }
        out.push_back(w);
    }
    return out;
}

// /etc/pam.d first, then the vendor folder (libpam reads them in that order).
std::string pamFile(const std::string &root, const std::string &service) {
    if (service.empty() || service.find('/') != std::string::npos) return {};
    for (const char *dir : {"/etc/pam.d/", "/usr/lib/pam.d/", "/usr/share/pam.d/"}) {
        const std::string p = root + dir + service;
        if (isFile(p)) return p;
    }
    return {};
}

bool uses(const std::string &root, const std::string &service, const std::string &module, int depth) {
    if (depth > 8) return false;
    const std::string path = pamFile(root, service);
    if (path.empty()) return false;
    std::istringstream in(slurp(path));
    std::string line;
    while (std::getline(in, line)) {
        if (const auto hash = line.find('#'); hash != std::string::npos) line.resize(hash);
        const auto w = words(line);
        if (w.empty()) continue;
        if (w[0] == "@include") {
            if (w.size() > 1 && uses(root, w[1], module, depth + 1)) return true;
            continue;
        }
        std::string type = w[0];
        if (!type.empty() && type[0] == '-') type.erase(0, 1);
        if (type != "auth" || w.size() < 3) continue;
        if (w[1] == "include" || w[1] == "substack") {
            if (uses(root, w[2], module, depth + 1)) return true;
            continue;
        }
        if (w[2].find(module) != std::string::npos) return true;
    }
    return false;
}

std::string which(const std::string &root, const char *name) {
    for (const char *dir : {"/usr/local/sbin/", "/usr/local/bin/", "/usr/sbin/", "/usr/bin/", "/sbin/", "/bin/"}) {
        const std::string p = root + dir + name;
        if (isExec(p)) return std::string(dir) + name;
    }
    return {};
}

}  // namespace

bool pamStackUses(const std::string &root, const std::string &service, const std::string &module) {
    return uses(root, service, module, 0);
}

std::string fpInstallHint(const std::string &osRelease) {
    std::string id, like;
    std::istringstream in(osRelease);
    std::string line;
    auto value = [](std::string v) {
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'')) v = v.substr(1, v.size() - 2);
        return v;
    };
    while (std::getline(in, line)) {
        if (line.rfind("ID=", 0) == 0) id = value(line.substr(3));
        else if (line.rfind("ID_LIKE=", 0) == 0) like = value(line.substr(8));
    }
    const std::string all = " " + id + " " + like + " ";
    auto is = [&](const char *d) { return all.find(std::string(" ") + d + " ") != std::string::npos; };
    if (is("debian") || is("ubuntu")) return "sudo apt install libpam-fprintd";
    if (is("fedora") || is("rhel") || is("centos")) return "sudo dnf install fprintd-pam";
    if (is("arch")) return "sudo pacman -S fprintd";
    if (is("suse") || is("opensuse")) return "sudo zypper install fprintd-pam";
    return "Install your distribution's pam_fprintd package";
}

FpPam fpPamProbe(const std::string &root) {
    FpPam p;
    for (const char *pat : {"/usr/lib*/security/pam_fprintd.so", "/usr/lib*/*/security/pam_fprintd.so",
                            "/lib*/security/pam_fprintd.so", "/lib*/*/security/pam_fprintd.so"}) {
        glob_t g{};
        if (::glob((root + pat).c_str(), 0, nullptr, &g) == 0 && g.gl_pathc > 0) p.module = true;
        ::globfree(&g);
        if (p.module) break;
    }
    p.sudo = pamStackUses(root, "sudo", "pam_fprintd");
    p.polkit = pamStackUses(root, "polkit-1", "pam_fprintd");
    p.installHint = fpInstallHint(slurp(root + "/etc/os-release"));
    if (auto s = which(root, "stillwater-system-setup"); !s.empty()) {
        p.tool = FpPam::Tool::Setup;
        p.toolPath = s;
    } else if (auto d = which(root, "pam-auth-update"); !d.empty() && isFile(root + "/usr/share/pam-configs/fprintd")) {
        p.tool = FpPam::Tool::Debian;
        p.toolPath = d;
    } else if (auto a = which(root, "authselect"); !a.empty() && isFile(root + "/etc/authselect/authselect.conf")) {
        p.tool = FpPam::Tool::Authselect;
        p.toolPath = a;
    }
    return p;
}

std::string systemSetupPath(const std::string &root) {
    // Where system/install.sh puts it: off the PATH.
    for (const char *p : {"/usr/local/libexec/stillwater/stillwater-system-setup", "/usr/libexec/stillwater/stillwater-system-setup"})
        if (isExec(root + p)) return p;
    return which(root, "stillwater-system-setup");
}

std::vector<std::string> fpPamCommand(const FpPam &p, bool on) {
    switch (p.tool) {
    case FpPam::Tool::Setup:
        return {p.toolPath, "fingerprint", on ? "on" : "off"};
    case FpPam::Tool::Debian:
        // pkexec clears the environment; without a terminal debconf must not try to ask.
        return {"/usr/bin/env", "DEBIAN_FRONTEND=noninteractive", p.toolPath, on ? "--enable" : "--remove", "fprintd"};
    case FpPam::Tool::Authselect:
        return {p.toolPath, on ? "enable-feature" : "disable-feature", "with-fingerprint"};
    case FpPam::Tool::None:
        break;
    }
    return {};
}

}  // namespace settings
