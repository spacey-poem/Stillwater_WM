#include "status.hpp"

#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <string>
#include <sys/stat.h>

namespace lockstatus {
namespace {

std::string first(const std::string &path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

bool exists(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0;
}

// The connected Wi-Fi's name for an interface (nmcli; "" without it).
std::string ssid(const std::string &ifname) {
    if (ifname.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != std::string::npos) return "";
    const std::string cmd = "nmcli -t -g GENERAL.CONNECTION device show " + ifname + " 2>/dev/null";
    FILE *p = ::popen(cmd.c_str(), "r");
    if (!p) return "";
    char buf[256] = {};
    std::string s = std::fgets(buf, sizeof buf, p) ? buf : "";
    ::pclose(p);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

}  // namespace

Status read(bool network) {
    Status st;
    const std::string ps = "/sys/class/power_supply/";
    if (DIR *d = ::opendir(ps.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string n = e->d_name, dir = ps + n + "/";
            if (n[0] == '.') continue;
            const std::string type = first(dir + "type");
            if (type == "Battery" && first(dir + "scope") != "Device") {
                st.hasBattery = true;
                st.percent = std::atoi(first(dir + "capacity").c_str());
                const std::string s = first(dir + "status");
                st.charging = s == "Charging" || s == "Full";
            } else if (type == "Mains" && first(dir + "online") == "1") {
                st.onAc = true;
            }
        }
        ::closedir(d);
    }
    if (st.onAc && st.hasBattery && !st.charging && st.percent >= 95) st.charging = true;  // held at a charge limit

    if (!network) return st;

    const std::string net = "/sys/class/net/";
    std::string wifiIf;
    bool wired = false;
    if (DIR *d = ::opendir(net.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string n = e->d_name, dir = net + n + "/";
            if (n[0] == '.' || n == "lo") continue;
            if (first(dir + "operstate") != "up") continue;
            if (exists(dir + "wireless") || exists(dir + "phy80211")) {
                if (wifiIf.empty()) wifiIf = n;
            } else if (exists(dir + "device") && first(dir + "type") == "1" && first(dir + "carrier") == "1") {
                wired = true;  // a real Ethernet port (not a bridge, VPN or tunnel)
            }
        }
        ::closedir(d);
    }
    if (wired) {
        st.net = Status::Wired;
    } else if (!wifiIf.empty()) {
        st.net = Status::Wifi;
        st.netName = ssid(wifiIf);
    }
    return st;
}

std::string Status::text() const {
    std::string s;
    if (hasBattery) s = std::to_string(percent) + "%";
    return s;
}

}  // namespace lockstatus
