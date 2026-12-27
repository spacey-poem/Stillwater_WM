// NetworkManager: the Wi-Fi radio and link, a wired link, the networks in
// range while something lists them (the Wi-Fi panel), connecting (saved,
// open, or with a password) and why an attempt failed.
//
// Signals: the manager, its devices (a device's StateChanged carries the
// failure reason), its saved connections, and the link's access point
// only: every AP in range reports its signal, so those reach this process
// only while listing asks for the list (and then as a re-read of it on the
// device's scan, not per AP).
#include "services/backends.hpp"
#include "services/sdbus.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <sstream>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kNM = "org.freedesktop.NetworkManager";
constexpr const char *kRoot = "/org/freedesktop/NetworkManager";
constexpr const char *kDevice = "org.freedesktop.NetworkManager.Device";
constexpr const char *kWired = "org.freedesktop.NetworkManager.Device.Wired";
constexpr const char *kWireless = "org.freedesktop.NetworkManager.Device.Wireless";
constexpr const char *kAp = "org.freedesktop.NetworkManager.AccessPoint";
constexpr const char *kSettings = "org.freedesktop.NetworkManager.Settings";
constexpr const char *kSettingsPath = "/org/freedesktop/NetworkManager/Settings";
constexpr const char *kConn = "org.freedesktop.NetworkManager.Settings.Connection";
constexpr const char *kActiveConn = "org.freedesktop.NetworkManager.Connection.Active";
constexpr const char *kIp4Config = "org.freedesktop.NetworkManager.IP4Config";

std::string trimCopy(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> splitList(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',' || c == ';' || std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string joinList(const std::vector<std::string> &items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += ", ";
        out += items[i];
    }
    return out;
}

bool parseIpv4(const std::string &s, uint32_t &netOrderOut) {
    in_addr addr{};
    if (inet_pton(AF_INET, s.c_str(), &addr) != 1) return false;
    netOrderOut = addr.s_addr;
    return true;
}

std::string formatIpv4(uint32_t netOrder) {
    char buf[INET_ADDRSTRLEN]{};
    in_addr addr{netOrder};
    if (!inet_ntop(AF_INET, &addr, buf, sizeof buf)) return {};
    return buf;
}

std::string propertiesRule(const std::string &more) {
    return std::string("type='signal',sender='") + kNM +
           "',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'," + more;
}

int onProperties(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *path = sd_bus_message_get_path(msg);
    const char *iface = nullptr;
    if (!path || sd_bus_message_read_basic(msg, 's', &iface) < 0 || !iface) return 0;
    const bool ap = !std::strcmp(iface, kAp);
    if (ap && st->activeAp != path) return 0;
    const bool wireless = !std::strcmp(iface, kWireless);
    sdbus::forEachEntry(msg, [&](const char *name, sd_bus_message *m) {
        sd_bus_message_skip(m, "v");
        if (ap) {
            st->dirty |= !std::strcmp(name, "Strength") ? ApSignal : !std::strcmp(name, "Ssid") ? Net : 0u;
        } else if (wireless && (!std::strcmp(name, "LastScan") || !std::strcmp(name, "AccessPoints"))) {
            if (!std::strcmp(name, "LastScan")) st->scanRequested = false;
            if (st->listing) st->dirty |= WifiScan;
        } else if (std::strcmp(name, "Statistics") && std::strcmp(name, "LastScan")) {
            st->dirty |= Net;
        }
    });
    return 0;
}

// NMDeviceStateReason -> what the Wi-Fi card says under "Couldn't connect".
std::string reasonText(uint32_t reason) {
    switch (reason) {
    case 7: case 8: case 9: case 10: return "Wrong password, or none given";
    case 11: return "Timed out";
    case 5: return "No address from the network (DHCP)";
    case 53: return "Network not found";
    default: return "";
    }
}

int onDeviceState(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *path = sd_bus_message_get_path(msg);
    uint32_t now = 0, old = 0, reason = 0;
    if (!path || sd_bus_message_read(msg, "uuu", &now, &old, &reason) < 0) return 0;
    if (path != st->wifiDevice) {
        st->dirty |= Net;
        return 0;
    }
    if (now == 120 && !st->lastConnecting.empty()) {  // failed
        st->failedSsid = st->lastConnecting;
        st->failedReason = reasonText(reason);
        st->failedUntil = monoMs() + 6000;
    } else if (now == 100) {
        st->failedSsid.clear();
        st->failedUntil = 0;
    }
    st->dirty |= Net;
    return 0;
}

int onSettings(sd_bus_message *, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    st->savedValid = false;
    st->dirty |= Net;
    if (st->listing) st->dirty |= WifiScan;
    return 0;
}

std::string ssidOf(const sdbus::Var &v) { return std::string(v.bytes.begin(), v.bytes.end()); }

void readIpv4Settings(sd_bus_message *s, NetIpConfig &cfg) {
    sdbus::forEachEntry(s, [&](const char *name, sd_bus_message *m) {
        if (!std::strcmp(name, "address-data")) {
            if (sd_bus_message_enter_container(m, 'v', "aa{sv}") >= 0) {
                if (sd_bus_message_enter_container(m, 'a', "a{sv}") >= 0) {
                    bool first = true;
                    while (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                        std::string addr;
                        int prefix = 24;
                        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                            const char *k = nullptr;
                            sd_bus_message_read_basic(m, 's', &k);
                            sdbus::Var v;
                            sdbus::readVar(m, v);
                            if (k && !std::strcmp(k, "address")) addr = v.s;
                            else if (k && !std::strcmp(k, "prefix") && v.i > 0) prefix = int(v.i);
                            sd_bus_message_exit_container(m);
                        }
                        if (first && !addr.empty()) {
                            cfg.ipv4Address = addr;
                            cfg.ipv4Prefix = prefix;
                            first = false;
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (!std::strcmp(name, "addresses")) {
            if (sd_bus_message_enter_container(m, 'v', "aau") >= 0) {
                if (sd_bus_message_enter_container(m, 'a', "au") >= 0) {
                    bool first = cfg.ipv4Address.empty();
                    while (sd_bus_message_enter_container(m, 'a', "u") > 0) {
                        uint32_t ip = 0, pfx = 0, gw = 0;
                        int idx = 0;
                        uint32_t u = 0;
                        while (sd_bus_message_read_basic(m, 'u', &u) > 0) {
                            if (idx == 0) ip = u;
                            else if (idx == 1) pfx = u;
                            else if (idx == 2) gw = u;
                            ++idx;
                        }
                        if (first && ip) {
                            cfg.ipv4Address = formatIpv4(ip);
                            if (pfx > 0 && pfx <= 32) cfg.ipv4Prefix = int(pfx);
                            if (gw && cfg.ipv4Gateway.empty()) cfg.ipv4Gateway = formatIpv4(gw);
                            first = false;
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (!std::strcmp(name, "dns")) {
            if (sd_bus_message_enter_container(m, 'v', "au") >= 0) {
                if (sd_bus_message_enter_container(m, 'a', "u") >= 0) {
                    std::vector<std::string> servers;
                    uint32_t ip = 0;
                    while (sd_bus_message_read_basic(m, 'u', &ip) > 0) {
                        const std::string sIp = formatIpv4(ip);
                        if (!sIp.empty()) servers.push_back(sIp);
                    }
                    cfg.dnsServers = joinList(servers);
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else {
            sdbus::Var v;
            sdbus::readVar(m, v);
            if (!std::strcmp(name, "method") && !v.s.empty()) cfg.ipv4Method = v.s;
            else if (!std::strcmp(name, "gateway") && !v.s.empty()) cfg.ipv4Gateway = v.s;
            else if (!std::strcmp(name, "ignore-auto-dns")) cfg.dnsAuto = !v.b();
            else if (!std::strcmp(name, "dns-search")) cfg.dnsSearch = joinList(v.strs);
        }
    });
}

void readActiveIp4Config(sd_bus *bus, const std::string &ip4Path, NetIpConfig &cfg) {
    if (!bus || ip4Path.empty() || ip4Path == "/") return;
    sdbus::getAllRaw(bus, kNM, ip4Path.c_str(), kIp4Config, [&](const char *name, sd_bus_message *m) {
        if (!std::strcmp(name, "AddressData")) {
            if (sd_bus_message_enter_container(m, 'v', "aa{sv}") >= 0) {
                if (sd_bus_message_enter_container(m, 'a', "a{sv}") >= 0) {
                    bool first = true;
                    while (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                        std::string addr;
                        int prefix = 0;
                        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                            const char *k = nullptr;
                            sd_bus_message_read_basic(m, 's', &k);
                            sdbus::Var v;
                            sdbus::readVar(m, v);
                            if (k && !std::strcmp(k, "address")) addr = v.s;
                            else if (k && !std::strcmp(k, "prefix")) prefix = int(v.i);
                            sd_bus_message_exit_container(m);
                        }
                        if (first && !addr.empty()) {
                            cfg.activeIpv4 = prefix > 0 ? addr + "/" + std::to_string(prefix) : addr;
                            first = false;
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (!std::strcmp(name, "NameserverData")) {
            if (sd_bus_message_enter_container(m, 'v', "aa{sv}") >= 0) {
                if (sd_bus_message_enter_container(m, 'a', "a{sv}") >= 0) {
                    std::vector<std::string> dns;
                    while (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
                        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
                            const char *k = nullptr;
                            sd_bus_message_read_basic(m, 's', &k);
                            sdbus::Var v;
                            sdbus::readVar(m, v);
                            if (k && !std::strcmp(k, "address") && !v.s.empty()) dns.push_back(v.s);
                            sd_bus_message_exit_container(m);
                        }
                        sd_bus_message_exit_container(m);
                    }
                    if (!dns.empty()) cfg.activeDns = joinList(dns);
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
            } else {
                sd_bus_message_skip(m, "v");
            }
        } else if (!std::strcmp(name, "Gateway")) {
            sdbus::Var v;
            sdbus::readVar(m, v);
            cfg.activeGateway = v.s;
        } else {
            sd_bus_message_skip(m, "v");
        }
    });
}

// The saved connections (Wi-Fi by SSID, wired, VPNs).
void readSaved(BusState &st) {
    st.saved.clear();
    st.savedWired.clear();
    st.savedVpns.clear();
    st.savedValid = true;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    if (sd_bus_call_method(st.sys, kNM, kSettingsPath, kSettings, "ListConnections", &err, &reply, "") < 0) {
        sd_bus_error_free(&err);
        return;
    }
    std::vector<std::string> paths;
    if (sd_bus_message_enter_container(reply, 'a', "o") >= 0) {
        const char *p = nullptr;
        while (sd_bus_message_read_basic(reply, 'o', &p) > 0) paths.emplace_back(p);
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    for (const std::string &path : paths) {
        sd_bus_message *s = nullptr;
        sd_bus_error e = SD_BUS_ERROR_NULL;
        if (sd_bus_call_method(st.sys, kNM, path.c_str(), kConn, "GetSettings", &e, &s, "") < 0) {
            sd_bus_error_free(&e);
            continue;
        }
        std::string id, uuid, type, ssid, iface, serviceType;
        NetIpConfig cfg;
        if (sd_bus_message_enter_container(s, 'a', "{sa{sv}}") >= 0) {
            while (sd_bus_message_enter_container(s, 'e', "sa{sv}") > 0) {
                const char *group = nullptr;
                sd_bus_message_read_basic(s, 's', &group);
                const std::string g = group ? group : "";
                if (g == "ipv4") {
                    readIpv4Settings(s, cfg);
                } else {
                    sdbus::readDict(s, [&](const char *name, const sdbus::Var &v) {
                        if (g == "connection" && !std::strcmp(name, "id")) id = v.s;
                        else if (g == "connection" && !std::strcmp(name, "uuid")) uuid = v.s;
                        else if (g == "connection" && !std::strcmp(name, "type")) type = v.s;
                        else if (g == "connection" && !std::strcmp(name, "autoconnect")) cfg.autoConnect = v.b();
                        else if (g == "connection" && !std::strcmp(name, "interface-name")) iface = v.s;
                        else if (g == "802-11-wireless" && !std::strcmp(name, "ssid")) ssid = ssidOf(v);
                        else if (g == "vpn" && !std::strcmp(name, "service-type")) serviceType = v.s;
                    });
                }
                sd_bus_message_exit_container(s);
            }
            sd_bus_message_exit_container(s);
        }
        sd_bus_message_unref(s);
        if (type == "802-11-wireless" && !ssid.empty()) {
            if (!st.saved.count(ssid)) st.saved[ssid] = {path, id, cfg};
        } else if (type == "802-3-ethernet") {
            st.savedWired.push_back({path, id, iface, cfg});
        } else if (type == "vpn" || type == "wireguard") {
            if (type == "wireguard" && serviceType.empty()) serviceType = "wireguard";
            st.savedVpns.push_back({path, id, uuid, serviceType, cfg});
        }
    }
}

void readWifiList(BusState &st) {
    if (!st.savedValid) readSaved(st);
    Network &n = st.status.network;
    std::vector<WifiNetwork> list;
    for (const std::string &ap : st.aps) {
        WifiNetwork w;
        w.ap = ap;
        uint32_t flags = 0, wpa = 0, rsn = 0;
        if (!sdbus::getAll(st.sys, kNM, ap.c_str(), kAp, [&](const char *name, const sdbus::Var &v) {
                if (!std::strcmp(name, "Ssid")) w.ssid = ssidOf(v);
                else if (!std::strcmp(name, "Strength")) w.strength = int(v.i);
                else if (!std::strcmp(name, "Frequency")) w.frequency = int(v.i);
                else if (!std::strcmp(name, "Flags")) flags = uint32_t(v.i);
                else if (!std::strcmp(name, "WpaFlags")) wpa = uint32_t(v.i);
                else if (!std::strcmp(name, "RsnFlags")) rsn = uint32_t(v.i);
            }))
            continue;
        if (w.ssid.empty()) continue;  // hidden
        w.secure = (flags & 1) || wpa || rsn;
        auto it = st.saved.find(w.ssid);
        w.known = it != st.saved.end();
        if (w.known) {
            w.connPath = it->second.path;
            w.config = it->second.config;
        }
        w.active = n.wifiConnected && w.ssid == n.ssid;
        if (w.active) {
            for (const auto &sw : n.savedNetworks) {
                if (sw.ssid == w.ssid) {
                    w.config = sw.config;
                    break;
                }
            }
        }
        auto same = std::find_if(list.begin(), list.end(), [&](const WifiNetwork &o) { return o.ssid == w.ssid; });
        if (same == list.end()) list.push_back(w);
        else if (w.strength > same->strength) *same = w;  // the strongest AP of an SSID
        for (auto &sw : n.savedNetworks) {
            if (sw.ssid == w.ssid) sw.inRange = true;
        }
    }
    std::sort(list.begin(), list.end(), [](const WifiNetwork &a, const WifiNetwork &b) {
        if (a.active != b.active) return a.active;
        if (a.known != b.known) return a.known;
        return a.strength > b.strength;
    });
    n.networks = std::move(list);
}

std::string activeConnectionId(BusState &st, const std::string &active) {
    if (active.empty() || active == "/") return "";
    sdbus::Var id;
    sdbus::get(st.sys, kNM, active.c_str(), "org.freedesktop.NetworkManager.Connection.Active", "Id", id);
    return id.s;
}

void failed(BusState &st, const std::string &ssid, const std::string &why) {
    st.failedSsid = ssid;
    st.failedReason = why;
    st.failedUntil = monoMs() + 6000;
    st.dirty |= Net;
}

// a{sa{sv}} for AddAndActivateConnection: the SSID, and WPA-PSK when a
// password is given (NetworkManager fills in the rest from the AP).
int appendNewConnection(sd_bus_message *m, const std::string &ssid, const std::string &password) {
    int r = sd_bus_message_open_container(m, 'a', "{sa{sv}}");
    if (r < 0) return r;
    sd_bus_message_open_container(m, 'e', "sa{sv}");
    sd_bus_message_append_basic(m, 's', "802-11-wireless");
    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_open_container(m, 'e', "sv");
    sd_bus_message_append_basic(m, 's', "ssid");
    sd_bus_message_open_container(m, 'v', "ay");
    sd_bus_message_append_array(m, 'y', ssid.data(), ssid.size());
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    if (!password.empty()) {
        sd_bus_message_open_container(m, 'e', "sa{sv}");
        sd_bus_message_append_basic(m, 's', "802-11-wireless-security");
        sd_bus_message_open_container(m, 'a', "{sv}");
        sd_bus_message_append(m, "{sv}", "key-mgmt", "s", "wpa-psk");
        sd_bus_message_append(m, "{sv}", "psk", "s", password.c_str());
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
    }
    return sd_bus_message_close_container(m);
}

// Without NetworkManager's check: does a TCP handshake with a public resolver's HTTPS port
// complete over the default route? Three at once (two IPv4, one IPv6), 3 s in all; nothing is
// sent but the handshake. 4 (full) if any answers, else 1 (none).
int probeInternet() {
    struct Target {
        int family;
        const char *addr;
    };
    constexpr Target targets[] = {{AF_INET, "1.1.1.1"}, {AF_INET, "9.9.9.9"}, {AF_INET6, "2606:4700:4700::1111"}};
    pollfd fds[3];
    int n = 0;
    for (const Target &t : targets) {
        const int fd = socket(t.family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) continue;
        sockaddr_storage ss{};
        socklen_t len = 0;
        if (t.family == AF_INET) {
            auto *a = reinterpret_cast<sockaddr_in *>(&ss);
            a->sin_family = AF_INET;
            a->sin_port = htons(443);
            inet_pton(AF_INET, t.addr, &a->sin_addr);
            len = sizeof *a;
        } else {
            auto *a = reinterpret_cast<sockaddr_in6 *>(&ss);
            a->sin6_family = AF_INET6;
            a->sin6_port = htons(443);
            inet_pton(AF_INET6, t.addr, &a->sin6_addr);
            len = sizeof *a;
        }
        const int r = connect(fd, reinterpret_cast<sockaddr *>(&ss), len);
        if (r == 0) {
            close(fd);
            for (int i = 0; i < n; ++i) close(fds[i].fd);
            return 4;
        }
        if (errno != EINPROGRESS) {  // no route (this family has no default route)
            close(fd);
            continue;
        }
        fds[n++] = {fd, POLLOUT, 0};
    }
    int verdict = 1;
    const uint64_t until = monoMs() + 3000;
    while (n > 0 && verdict == 1) {
        const uint64_t now = monoMs();
        if (now >= until) break;
        const int r = poll(fds, nfds_t(n), int(until - now));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        for (int i = 0; i < n;) {
            if (!fds[i].revents) {
                ++i;
                continue;
            }
            int err = 0;
            socklen_t el = sizeof err;
            getsockopt(fds[i].fd, SOL_SOCKET, SO_ERROR, &err, &el);
            if (err == 0) verdict = 4;
            close(fds[i].fd);
            fds[i] = fds[--n];
        }
    }
    for (int i = 0; i < n; ++i) close(fds[i].fd);
    return verdict;
}

void appendIpv4Dict(sd_bus_message *m, const NetIpConfig &cfg, sd_bus_message *existing = nullptr) {
    sd_bus_message_open_container(m, 'e', "sa{sv}");
    sd_bus_message_append_basic(m, 's', "ipv4");
    sd_bus_message_open_container(m, 'a', "{sv}");
    if (existing && sd_bus_message_enter_container(existing, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(existing, 'e', "sv") > 0) {
            const char *k = nullptr;
            sd_bus_message_read_basic(existing, 's', &k);
            const std::string key = k ? k : "";
            if (key == "method" || key == "address-data" || key == "addresses" || key == "gateway" ||
                key == "dns" || key == "dns-search" || key == "ignore-auto-dns") {
                sd_bus_message_skip(existing, "v");
            } else {
                sd_bus_message_open_container(m, 'e', "sv");
                sd_bus_message_append_basic(m, 's', key.c_str());
                sd_bus_message_copy(m, existing, 0);
                sd_bus_message_close_container(m);
            }
            sd_bus_message_exit_container(existing);
        }
        sd_bus_message_exit_container(existing);
    }
    sd_bus_message_append(m, "{sv}", "method", "s", cfg.ipv4Method.c_str());
    if (cfg.ipv4Method == "manual" && !cfg.ipv4Address.empty()) {
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append_basic(m, 's', "address-data");
        sd_bus_message_open_container(m, 'v', "aa{sv}");
        sd_bus_message_open_container(m, 'a', "a{sv}");
        sd_bus_message_open_container(m, 'a', "{sv}");
        sd_bus_message_append(m, "{sv}", "address", "s", cfg.ipv4Address.c_str());
        sd_bus_message_append(m, "{sv}", "prefix", "u", uint32_t(std::clamp(cfg.ipv4Prefix, 1, 32)));
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        if (!cfg.ipv4Gateway.empty()) sd_bus_message_append(m, "{sv}", "gateway", "s", cfg.ipv4Gateway.c_str());
    }
    sd_bus_message_append(m, "{sv}", "ignore-auto-dns", "b", int(!cfg.dnsAuto));
    if (!cfg.dnsAuto) {
        const auto servers = splitList(cfg.dnsServers);
        if (!servers.empty()) {
            sd_bus_message_open_container(m, 'e', "sv");
            sd_bus_message_append_basic(m, 's', "dns");
            sd_bus_message_open_container(m, 'v', "au");
            sd_bus_message_open_container(m, 'a', "u");
            for (const auto &s : servers) {
                uint32_t ip = 0;
                if (parseIpv4(s, ip)) sd_bus_message_append_basic(m, 'u', &ip);
            }
            sd_bus_message_close_container(m);
            sd_bus_message_close_container(m);
            sd_bus_message_close_container(m);
        }
    }
    const auto search = splitList(cfg.dnsSearch);
    if (!search.empty()) {
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append_basic(m, 's', "dns-search");
        sd_bus_message_open_container(m, 'v', "as");
        sd_bus_message_open_container(m, 'a', "s");
        for (const auto &d : search) sd_bus_message_append_basic(m, 's', d.c_str());
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
    }
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
}

void updateConnectionConfig(BusState &st, const std::string &connPath, const NetIpConfig &cfg, const std::string &devicePath) {
    if (connPath.empty()) return;
    sd_bus_message *cur = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    if (sd_bus_call_method(st.sys, kNM, connPath.c_str(), kConn, "GetSettings", &err, &cur, "") < 0) {
        st.status.netError = sdbus::errorText(&err);
        ++st.status.netErrorSeq;
        sd_bus_error_free(&err);
        st.dirty |= Net;
        return;
    }
    sd_bus_message *req = nullptr;
    if (sd_bus_message_new_method_call(st.sys, &req, kNM, connPath.c_str(), kConn, "Update") < 0) {
        sd_bus_message_unref(cur);
        return;
    }
    bool wroteIpv4 = false;
    sd_bus_message_open_container(req, 'a', "{sa{sv}}");
    if (sd_bus_message_enter_container(cur, 'a', "{sa{sv}}") >= 0) {
        while (sd_bus_message_enter_container(cur, 'e', "sa{sv}") > 0) {
            const char *group = nullptr;
            sd_bus_message_read_basic(cur, 's', &group);
            const std::string g = group ? group : "";
            if (g == "ipv4") {
                wroteIpv4 = true;
                appendIpv4Dict(req, cfg, cur);
            } else if (g == "connection") {
                sd_bus_message_open_container(req, 'e', "sa{sv}");
                sd_bus_message_append_basic(req, 's', "connection");
                sd_bus_message_open_container(req, 'a', "{sv}");
                if (sd_bus_message_enter_container(cur, 'a', "{sv}") >= 0) {
                    while (sd_bus_message_enter_container(cur, 'e', "sv") > 0) {
                        const char *k = nullptr;
                        sd_bus_message_read_basic(cur, 's', &k);
                        if (k && !std::strcmp(k, "autoconnect")) {
                            sd_bus_message_skip(cur, "v");
                        } else {
                            sd_bus_message_open_container(req, 'e', "sv");
                            sd_bus_message_append_basic(req, 's', k ? k : "");
                            sd_bus_message_copy(req, cur, 0);
                            sd_bus_message_close_container(req);
                        }
                        sd_bus_message_exit_container(cur);
                    }
                    sd_bus_message_exit_container(cur);
                }
                sd_bus_message_append(req, "{sv}", "autoconnect", "b", int(cfg.autoConnect));
                sd_bus_message_close_container(req);
                sd_bus_message_close_container(req);
            } else {
                sd_bus_message_open_container(req, 'e', "sa{sv}");
                sd_bus_message_append_basic(req, 's', g.c_str());
                sd_bus_message_copy(req, cur, 0);
                sd_bus_message_close_container(req);
            }
            sd_bus_message_exit_container(cur);
        }
        sd_bus_message_exit_container(cur);
    }
    if (!wroteIpv4) appendIpv4Dict(req, cfg);
    sd_bus_message_close_container(req);
    sd_bus_message_unref(cur);

    sd_bus_error uerr = SD_BUS_ERROR_NULL;
    sd_bus_message *ureply = nullptr;
    if (sd_bus_call(st.sys, req, 0, &uerr, &ureply) < 0) {
        st.status.netError = sdbus::errorText(&uerr);
        ++st.status.netErrorSeq;
        sd_bus_error_free(&uerr);
        sd_bus_message_unref(req);
        st.dirty |= Net;
        return;
    }
    sd_bus_message_unref(ureply);
    sd_bus_message_unref(req);
    st.savedValid = false;
    st.dirty |= Net;

    // Re-apply to the active device if one was passed so IP/DNS changes take effect immediately.
    if (!devicePath.empty()) {
        sdbus::callAsync(st.sys, kNM, kRoot, kNM, "ActivateConnection",
                         [&](sd_bus_message *m) {
                             return sd_bus_message_append(m, "ooo", connPath.c_str(), devicePath.c_str(), "/");
                         },
                         [&st](sd_bus_message *, const sd_bus_error *e) {
                             if (e) {
                                 st.status.netError = sdbus::errorText(e);
                                 ++st.status.netErrorSeq;
                             }
                             st.dirty |= Net;
                         });
    }
}

}  // namespace

std::string serializeNetConfig(const NetIpConfig &cfg, const std::string &devicePath) {
    std::ostringstream o;
    o << "method=" << cfg.ipv4Method << "\n"
      << "addr=" << cfg.ipv4Address << "\n"
      << "prefix=" << cfg.ipv4Prefix << "\n"
      << "gw=" << cfg.ipv4Gateway << "\n"
      << "dns_auto=" << (cfg.dnsAuto ? 1 : 0) << "\n"
      << "dns=" << cfg.dnsServers << "\n"
      << "search=" << cfg.dnsSearch << "\n"
      << "autoconnect=" << (cfg.autoConnect ? 1 : 0) << "\n"
      << "device=" << devicePath << "\n";
    return o.str();
}

bool parseNetConfig(const std::string &text, NetIpConfig &cfg, std::string *devicePath) {
    cfg = NetIpConfig{};
    if (devicePath) devicePath->clear();
    std::istringstream in(text);
    std::string line;
    bool any = false;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        any = true;
        if (k == "method" && !v.empty()) cfg.ipv4Method = v;
        else if (k == "addr") cfg.ipv4Address = trimCopy(v);
        else if (k == "prefix") {
            try { cfg.ipv4Prefix = std::stoi(v); } catch (...) { cfg.ipv4Prefix = 24; }
        } else if (k == "gw") cfg.ipv4Gateway = trimCopy(v);
        else if (k == "dns_auto") cfg.dnsAuto = (v != "0" && v != "false");
        else if (k == "dns") cfg.dnsServers = trimCopy(v);
        else if (k == "search") cfg.dnsSearch = trimCopy(v);
        else if (k == "autoconnect") cfg.autoConnect = (v != "0" && v != "false");
        else if (k == "device" && devicePath) *devicePath = trimCopy(v);
    }
    return any;
}

bool validateNetIpConfig(const NetIpConfig &cfg, std::string &errorOut) {
    errorOut.clear();
    if (cfg.ipv4Method != "auto" && cfg.ipv4Method != "manual" && cfg.ipv4Method != "disabled") {
        errorOut = "Invalid IPv4 method";
        return false;
    }
    if (cfg.ipv4Method == "manual") {
        uint32_t tmp = 0;
        if (cfg.ipv4Address.empty() || !parseIpv4(cfg.ipv4Address, tmp)) {
            errorOut = "Enter a valid IPv4 address (e.g. 192.168.1.50)";
            return false;
        }
        if (cfg.ipv4Prefix < 1 || cfg.ipv4Prefix > 32) {
            errorOut = "Prefix length must be between 1 and 32";
            return false;
        }
        if (!cfg.ipv4Gateway.empty() && !parseIpv4(cfg.ipv4Gateway, tmp)) {
            errorOut = "Enter a valid gateway IPv4 address";
            return false;
        }
    }
    if (!cfg.dnsAuto) {
        const auto servers = splitList(cfg.dnsServers);
        for (const auto &s : servers) {
            uint32_t tmp = 0;
            if (!parseIpv4(s, tmp)) {
                errorOut = "Invalid DNS server IPv4 address: " + s;
                return false;
            }
        }
    }
    return true;
}

void networkCheck(BusState &st) {
    if (!st.sys) return;
    if (st.concheckNm) {
        // NetworkManager checks by itself every 5 minutes and on each link change; a minute is
        // what the bar should lag behind an upstream that died with the link still up. Its
        // Connectivity changes arrive as a property change; the reply is not needed.
        // Only when it may be done without a password (GetPermissions never asks for one): nobody asked
        // for this, and somebody whose desk is away would find a password card for each minute of it.
        sdbus::callAsync(st.sys, kNM, kRoot, kNM, "GetPermissions", nullptr, [&st](sd_bus_message *m, const sd_bus_error *) {
            if (!m || sd_bus_message_enter_container(m, 'a', "{ss}") <= 0) return;
            bool may = false;
            const char *what = nullptr, *answer = nullptr;
            while (sd_bus_message_read(m, "{ss}", &what, &answer) > 0)
                may |= !std::strcmp(what, "org.freedesktop.NetworkManager.network-control") && !std::strcmp(answer, "yes");
            if (may) sdbus::callAsync(st.sys, kNM, kRoot, kNM, "CheckConnectivity", nullptr, nullptr);
        });
        return;
    }
    if (st.concheckOff || st.probing.exchange(true)) return;
    if (st.prober.joinable()) st.prober.join();  // the last one, done
    st.prober = std::thread([&st] {
        st.probeResult = probeInternet();
        st.probing = false;
        const uint64_t one = 1;
        if (st.wake >= 0) (void)!write(st.wake, &one, sizeof one);
    });
}

void networkMatches(BusState &st) {
    sd_bus_add_match(st.sys, nullptr, propertiesRule(std::string("path='") + kRoot + "'").c_str(), onProperties, &st);
    sd_bus_add_match(st.sys, nullptr, propertiesRule("path_namespace='/org/freedesktop/NetworkManager/Devices'").c_str(), onProperties,
                     &st);
    sd_bus_add_match(st.sys, nullptr,
                     (std::string("type='signal',sender='") + kNM + "',interface='" + kDevice +
                      "',member='StateChanged',path_namespace='/org/freedesktop/NetworkManager/Devices'")
                         .c_str(),
                     onDeviceState, &st);
    sd_bus_add_match(st.sys, nullptr,
                     (std::string("type='signal',sender='") + kNM + "',interface='" + kSettings + "',path='" + kSettingsPath + "'").c_str(),
                     onSettings, &st);
    sd_bus_add_match(st.sys, nullptr,
                     (std::string("type='signal',sender='") + kNM + "',interface='" + kConn +
                      "',member='Updated',path_namespace='/org/freedesktop/NetworkManager/Settings'")
                         .c_str(),
                     onSettings, &st);
}

void readNetwork(BusState &st) {
    const Network old = st.status.network;
    Network n;
    std::vector<std::string> devices;
    uint32_t connectivity = 0;
    std::string primaryType;
    bool checkAvailable = false, checkEnabled = false;
    if (!sdbus::getAll(st.sys, kNM, kRoot, kNM, [&](const char *name, const sdbus::Var &v) {
            if (!std::strcmp(name, "WirelessEnabled")) n.wifiEnabled = v.b();
            else if (!std::strcmp(name, "Connectivity")) connectivity = uint32_t(v.i);
            else if (!std::strcmp(name, "Devices")) devices = v.strs;
            else if (!std::strcmp(name, "PrimaryConnectionType")) primaryType = v.s;
            else if (!std::strcmp(name, "ConnectivityCheckAvailable")) checkAvailable = v.b();
            else if (!std::strcmp(name, "ConnectivityCheckEnabled")) checkEnabled = v.b();
        })) {
        st.status.network = Network{};  // no NetworkManager
        st.activeAp.clear();
        st.concheckAt = 0;
        return;
    }
    n.present = true;
    if (!st.savedValid) readSaved(st);
    st.activeAp.clear();
    st.wifiDevice.clear();
    std::string wifiIp4ConfigPath;
    for (const std::string &dev : devices) {
        uint32_t type = 0, state = 0, ip4conn = 0;
        std::string iface, driver, active, ip4ConfigPath;
        if (!sdbus::getAll(st.sys, kNM, dev.c_str(), kDevice, [&](const char *name, const sdbus::Var &v) {
                if (!std::strcmp(name, "DeviceType")) type = uint32_t(v.i);
                else if (!std::strcmp(name, "State")) state = uint32_t(v.i);
                else if (!std::strcmp(name, "Interface")) iface = v.s;
                else if (!std::strcmp(name, "Driver")) driver = v.s;
                else if (!std::strcmp(name, "ActiveConnection")) active = v.s;
                else if (!std::strcmp(name, "Ip4Connectivity")) ip4conn = uint32_t(v.i);
                else if (!std::strcmp(name, "Ip4Config")) ip4ConfigPath = v.s;
            }))
            continue;
        if (type == 1) {  // ethernet (USB tethering too)
            WiredDevice wd;
            wd.devicePath = dev;
            wd.interface = iface;
            wd.connected = (state == 100);
            wd.usbTethered = driver == "rndis_host" || driver == "cdc_ether" || driver == "cdc_ncm" || driver == "ipheth";
            sdbus::getAll(st.sys, kNM, dev.c_str(), kWired, [&](const char *name, const sdbus::Var &v) {
                if (!std::strcmp(name, "Carrier")) wd.carrier = v.b();
                else if (!std::strcmp(name, "Speed")) wd.speedMbps = int(v.i);
            });
            if (!active.empty() && active != "/") {
                sdbus::Var connVar, idVar;
                if (sdbus::get(st.sys, kNM, active.c_str(), kActiveConn, "Connection", connVar)) wd.connPath = connVar.s;
                if (sdbus::get(st.sys, kNM, active.c_str(), kActiveConn, "Id", idVar)) wd.connName = idVar.s;
            }
            if (wd.connPath.empty()) {
                for (const auto &sw : st.savedWired) {
                    if (sw.interface.empty() || sw.interface == iface) {
                        wd.connPath = sw.path;
                        wd.connName = sw.id;
                        wd.config = sw.config;
                        break;
                    }
                }
            } else {
                for (const auto &sw : st.savedWired) {
                    if (sw.path == wd.connPath) {
                        wd.config = sw.config;
                        break;
                    }
                }
            }
            if (wd.connected) readActiveIp4Config(st.sys, ip4ConfigPath, wd.config);
            if (wd.connName.empty()) wd.connName = iface;
            n.wiredDevices.push_back(wd);
            if (state == 100 && !n.wired) {
                n.wired = true;
                n.wiredInterface = iface;
                n.wiredName = wd.connName;
                n.usbTethered = wd.usbTethered;
                n.wiredInternet = int(ip4conn);
            }
        }
        if (type != 2 || !st.wifiDevice.empty()) continue;  // the first Wi-Fi device
        st.wifiDevice = dev;
        if (state >= 40 && state < 100) {
            n.connecting = true;
            n.connectingSsid = activeConnectionId(st, active);
            if (!n.connectingSsid.empty()) st.lastConnecting = n.connectingSsid;
        }
        std::string ap;
        uint32_t bitrate = 0;
        sdbus::getAll(st.sys, kNM, dev.c_str(), kWireless, [&](const char *name, const sdbus::Var &v) {
            if (!std::strcmp(name, "ActiveAccessPoint")) ap = v.s;
            else if (!std::strcmp(name, "Bitrate")) bitrate = uint32_t(v.i);
            else if (!std::strcmp(name, "AccessPoints")) st.aps = v.strs;
        });
        if (state != 100 || ap.empty() || ap == "/") continue;
        n.wifiConnected = true;
        n.bitrate = int(bitrate / 1000);
        st.activeAp = ap;
        wifiIp4ConfigPath = ip4ConfigPath;
        sdbus::getAll(st.sys, kNM, ap.c_str(), kAp, [&](const char *name, const sdbus::Var &v) {
            // Steps of 10: the signal wanders a point or two every few
            // seconds, and nothing shown needs finer (the bars change at 34 and 67).
            if (!std::strcmp(name, "Strength")) n.strength = (int(v.i) + 5) / 10 * 10;
            else if (!std::strcmp(name, "Ssid")) n.ssid = ssidOf(v);
            else if (!std::strcmp(name, "Frequency")) n.frequency = int(v.i);
        });
    }
    // Saved Wi-Fi networks (including out-of-range ones so they can be configured or forgotten).
    for (const auto &[ssid, sw] : st.saved) {
        SavedWifiNetwork item;
        item.ssid = ssid;
        item.name = sw.id.empty() ? ssid : sw.id;
        item.connPath = sw.path;
        item.active = n.wifiConnected && ssid == n.ssid;
        item.config = sw.config;
        if (item.active) readActiveIp4Config(st.sys, wifiIp4ConfigPath, item.config);
        n.savedNetworks.push_back(std::move(item));
    }
    std::sort(n.savedNetworks.begin(), n.savedNetworks.end(), [](const SavedWifiNetwork &a, const SavedWifiNetwork &b) {
        if (a.active != b.active) return a.active;
        return a.ssid < b.ssid;
    });
    // VPN connections (NetworkManager vpn & wireguard).
    sdbus::Var activeConnsVar;
    std::map<std::string, std::pair<std::string, uint32_t>> activeByConnPath;
    if (sdbus::get(st.sys, kNM, kRoot, kNM, "ActiveConnections", activeConnsVar)) {
        for (const std::string &apPath : activeConnsVar.strs) {
            std::string connPath;
            uint32_t astate = 0;
            sdbus::getAll(st.sys, kNM, apPath.c_str(), kActiveConn, [&](const char *name, const sdbus::Var &v) {
                if (!std::strcmp(name, "Connection")) connPath = v.s;
                else if (!std::strcmp(name, "State")) astate = uint32_t(v.i);
            });
            if (!connPath.empty()) activeByConnPath[connPath] = {apPath, astate};
        }
    }
    for (const auto &sv : st.savedVpns) {
        VpnConnection vpn;
        vpn.id = sv.id;
        vpn.uuid = sv.uuid;
        vpn.connPath = sv.path;
        vpn.serviceType = sv.serviceType;
        vpn.config = sv.config;
        if (auto it = activeByConnPath.find(sv.path); it != activeByConnPath.end()) {
            vpn.activePath = it->second.first;
            vpn.connecting = (it->second.second == 1);
            vpn.active = (it->second.second == 2);
            if (vpn.active) {
                sdbus::Var ip4Var;
                if (sdbus::get(st.sys, kNM, vpn.activePath.c_str(), kActiveConn, "Ip4Config", ip4Var))
                    readActiveIp4Config(st.sys, ip4Var.s, vpn.config);
            }
        }
        n.vpns.push_back(std::move(vpn));
    }
    n.wiredPrimary = n.wired && (primaryType == "802-3-ethernet" || !n.wifiConnected);
    // The internet: NetworkManager's verdict when it checks; with no check URI it guesses
    // "full" from a default route alone, so our probe stands in.
    const bool linkUp = n.wired || n.wifiConnected;
    st.concheckNm = checkAvailable && checkEnabled;
    st.concheckOff = checkAvailable && !checkEnabled;
    const std::string key = linkUp ? n.wiredInterface + "|" + (n.wifiConnected ? n.ssid : "") + "|" + primaryType : "";
    if (!linkUp) {
        st.concheckAt = 0;
        st.probed = 0;
    } else if (key != st.linkKey || !st.concheckAt) {
        // NetworkManager re-checks on a link change itself; the probe goes soon (the route settles).
        if (!st.concheckNm) st.probed = 0;
        st.concheckAt = monoMs() + (st.concheckNm ? 60000 : 1500);
    }
    st.linkKey = key;
    n.internet = !linkUp ? 1 : st.concheckNm ? int(connectivity) : st.concheckOff ? 0 : st.probed;
    if (!st.concheckNm) n.wiredInternet = 0;  // NetworkManager's per-device guess means nothing then
    n.portal = n.wifiConnected && n.internet == 2;
    if (monoMs() < st.failedUntil) n.failedSsid = st.failedSsid, n.failedReason = st.failedReason;
    n.listing = st.listing;
    n.scanning = st.listing && st.scanRequested;
    n.networks = st.listing ? old.networks : std::vector<WifiNetwork>{};
    st.status.network = n;
    // The link's access point (its signal) has a rule of its own.
    if (st.activeAp != st.apMatched) {
        st.apSlot = sd_bus_slot_unref(st.apSlot);
        st.apMatched = st.activeAp;
        if (!st.activeAp.empty())
            sd_bus_add_match(st.sys, &st.apSlot, propertiesRule("path='" + st.activeAp + "'").c_str(), onProperties, &st);
    }
    if (st.listing) readWifiList(st);
}

void readNetworkList(BusState &st) {
    if (st.listing) {
        // The device's AccessPoints may have changed with the scan.
        if (!st.wifiDevice.empty()) {
            sdbus::Var aps;
            if (sdbus::get(st.sys, kNM, st.wifiDevice.c_str(), kWireless, "AccessPoints", aps)) st.aps = aps.strs;
        }
        st.status.network.scanning = st.scanRequested;
        readWifiList(st);
    }
}

void readApSignal(BusState &st) {
    if (st.activeAp.empty()) return;
    sdbus::Var v;
    if (sdbus::get(st.sys, kNM, st.activeAp.c_str(), kAp, "Strength", v)) st.status.network.strength = (int(v.i) + 5) / 10 * 10;
}

void networkCommand(BusState &st, const Command &c) {
    switch (c.kind) {
    case Command::WifiEnable: {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        sd_bus_set_property(st.sys, kNM, kRoot, kNM, "WirelessEnabled", &err, "b", int(c.on));
        sd_bus_error_free(&err);
        break;
    }
    case Command::WifiList:
        st.listing = c.on;
        if (c.on) {
            st.listUntil = monoMs() + 120000;  // stops by itself, in case nobody says
            if (!st.wifiDevice.empty() && !st.scanRequested) {
                st.scanRequested = true;
                sdbus::callAsync(st.sys, kNM, st.wifiDevice.c_str(), kWireless, "RequestScan",
                                 [](sd_bus_message *m) { return sd_bus_message_append(m, "a{sv}", 0); },
                                 [&st](sd_bus_message *, const sd_bus_error *e) {
                                     if (e) st.scanRequested = false;  // too soon after the last: the list as it is
                                     st.dirty |= WifiScan;
                                 });
            }
        }
        st.dirty |= Net;
        break;
    case Command::WifiConnect: {
        if (st.wifiDevice.empty()) break;
        if (!st.savedValid) readSaved(st);
        const std::string ssid = c.target, device = st.wifiDevice;
        st.lastConnecting = ssid;
        st.failedSsid.clear();
        st.failedUntil = 0;
        auto done = [&st, ssid](sd_bus_message *, const sd_bus_error *e) {
            if (e) failed(st, ssid, sdbus::errorText(e));
            st.dirty |= Net;
        };
        auto saved = st.saved.find(ssid);
        if (saved != st.saved.end() && c.text.empty()) {
            const std::string conn = saved->second.path;
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "ActivateConnection",
                             [&](sd_bus_message *m) { return sd_bus_message_append(m, "ooo", conn.c_str(), device.c_str(), "/"); }, done);
        } else {
            std::string ap = "/";
            for (const WifiNetwork &w : st.status.network.networks)
                if (w.ssid == ssid) ap = w.ap;
            const std::string password = c.text;
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "AddAndActivateConnection",
                             [&](sd_bus_message *m) {
                                 const int r = appendNewConnection(m, ssid, password);
                                 return r < 0 ? r : sd_bus_message_append(m, "oo", device.c_str(), ap.c_str());
                             },
                             done);
        }
        break;
    }
    case Command::WifiDisconnect:
        if (!st.wifiDevice.empty()) sdbus::callAsync(st.sys, kNM, st.wifiDevice.c_str(), kDevice, "Disconnect", nullptr, nullptr);
        break;
    case Command::WifiForget: {
        if (c.target.empty()) break;
        sdbus::callAsync(st.sys, kNM, c.target.c_str(), kConn, "Delete", nullptr,
                         [&st](sd_bus_message *, const sd_bus_error *e) {
                             if (e) {
                                 st.status.netError = sdbus::errorText(e);
                                 ++st.status.netErrorSeq;
                             }
                             st.savedValid = false;
                             st.dirty |= Net;
                         });
        break;
    }
    case Command::NetSaveConfig: {
        NetIpConfig cfg;
        std::string devicePath;
        if (!parseNetConfig(c.text, cfg, &devicePath)) break;
        std::string err;
        if (!validateNetIpConfig(cfg, err)) {
            st.status.netError = err;
            ++st.status.netErrorSeq;
            st.dirty |= Net;
            break;
        }
        updateConnectionConfig(st, c.target, cfg, devicePath);
        break;
    }
    case Command::WiredConnect: {
        if (c.target.empty()) break;
        if (!c.on) {
            sdbus::callAsync(st.sys, kNM, c.target.c_str(), kDevice, "Disconnect", nullptr, nullptr);
        } else if (!c.text.empty()) {
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "ActivateConnection",
                             [&](sd_bus_message *m) {
                                 return sd_bus_message_append(m, "ooo", c.text.c_str(), c.target.c_str(), "/");
                             },
                             [&st](sd_bus_message *, const sd_bus_error *e) {
                                 if (e) {
                                     st.status.netError = sdbus::errorText(e);
                                     ++st.status.netErrorSeq;
                                 }
                                 st.dirty |= Net;
                             });
        } else {
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "AddAndActivateConnection",
                             [&](sd_bus_message *m) {
                                 const int r = sd_bus_message_append(m, "a{sa{sv}}", 0);
                                 return r < 0 ? r : sd_bus_message_append(m, "oo", c.target.c_str(), "/");
                             },
                             [&st](sd_bus_message *, const sd_bus_error *e) {
                                 if (e) {
                                     st.status.netError = sdbus::errorText(e);
                                     ++st.status.netErrorSeq;
                                 }
                                 st.dirty |= Net;
                             });
        }
        break;
    }
    case Command::VpnToggle: {
        if (c.on && !c.target.empty()) {
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "ActivateConnection",
                             [&](sd_bus_message *m) {
                                 return sd_bus_message_append(m, "ooo", c.target.c_str(), "/", "/");
                             },
                             [&st](sd_bus_message *, const sd_bus_error *e) {
                                 if (e) {
                                     st.status.netError = sdbus::errorText(e);
                                     ++st.status.netErrorSeq;
                                 }
                                 st.dirty |= Net;
                             });
        } else if (!c.on && !c.text.empty()) {
            sdbus::callAsync(st.sys, kNM, kRoot, kNM, "DeactivateConnection",
                             [&](sd_bus_message *m) {
                                 return sd_bus_message_append(m, "o", c.text.c_str());
                             },
                             [&st](sd_bus_message *, const sd_bus_error *e) {
                                 if (e) {
                                     st.status.netError = sdbus::errorText(e);
                                     ++st.status.netErrorSeq;
                                 }
                                 st.dirty |= Net;
                             });
        }
        break;
    }
    default:
        break;
    }
}

}  // namespace stillwater::svc
