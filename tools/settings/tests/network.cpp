#include "pages.hpp"
#include "services/ui_service.hpp"

#include <iostream>
#include <string>

namespace {

int gFailures = 0;

void check(bool cond, const std::string &msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

void testConfigRoundTrip() {
    stillwater::svc::NetIpConfig cfg;
    cfg.ipv4Method = "manual";
    cfg.ipv4Address = "10.0.0.42";
    cfg.ipv4Prefix = 16;
    cfg.ipv4Gateway = "10.0.0.1";
    cfg.dnsAuto = false;
    cfg.dnsServers = "1.1.1.1, 8.8.8.8";
    cfg.dnsSearch = "corp.local, lan";
    cfg.autoConnect = false;

    const std::string wire = stillwater::svc::serializeNetConfig(cfg, "/org/freedesktop/NetworkManager/Devices/2");
    stillwater::svc::NetIpConfig parsed;
    std::string dev;
    check(stillwater::svc::parseNetConfig(wire, parsed, &dev), "parseNetConfig succeeds");
    check(parsed == cfg, "parseNetConfig round-trips all fields");
    check(dev == "/org/freedesktop/NetworkManager/Devices/2", "parseNetConfig extracts devicePath");
}

void testConfigValidation() {
    std::string err;

    stillwater::svc::NetIpConfig autoCfg;
    check(stillwater::svc::validateNetIpConfig(autoCfg, err), "default auto config is valid: " + err);

    stillwater::svc::NetIpConfig manualOk;
    manualOk.ipv4Method = "manual";
    manualOk.ipv4Address = "192.168.1.50";
    manualOk.ipv4Prefix = 24;
    manualOk.ipv4Gateway = "192.168.1.1";
    manualOk.dnsAuto = false;
    manualOk.dnsServers = "9.9.9.9, 1.1.1.1";
    check(stillwater::svc::validateNetIpConfig(manualOk, err), "valid manual IP + DNS passes: " + err);

    stillwater::svc::NetIpConfig badIp = manualOk;
    badIp.ipv4Address = "999.168.1.50";
    check(!stillwater::svc::validateNetIpConfig(badIp, err) && !err.empty(), "invalid IPv4 address rejected");

    stillwater::svc::NetIpConfig badPrefix = manualOk;
    badPrefix.ipv4Prefix = 33;
    check(!stillwater::svc::validateNetIpConfig(badPrefix, err) && !err.empty(), "invalid prefix > 32 rejected");

    stillwater::svc::NetIpConfig badGw = manualOk;
    badGw.ipv4Gateway = "not-an-ip";
    check(!stillwater::svc::validateNetIpConfig(badGw, err) && !err.empty(), "invalid gateway rejected");

    stillwater::svc::NetIpConfig badDns = manualOk;
    badDns.dnsServers = "1.1.1.1, bad.dns";
    check(!stillwater::svc::validateNetIpConfig(badDns, err) && !err.empty(), "invalid DNS server rejected");

    stillwater::svc::NetIpConfig badMethod;
    badMethod.ipv4Method = "bogus";
    check(!stillwater::svc::validateNetIpConfig(badMethod, err) && !err.empty(), "invalid IPv4 method rejected");
}

void testCommandKinds() {
    stillwater::svc::Command::Kind k{};
    check(stillwater::svc::commandKind("WifiForget", k) && k == stillwater::svc::Command::WifiForget, "WifiForget commandKind");
    check(stillwater::svc::commandKind("NetSaveConfig", k) && k == stillwater::svc::Command::NetSaveConfig, "NetSaveConfig commandKind");
    check(stillwater::svc::commandKind("WiredConnect", k) && k == stillwater::svc::Command::WiredConnect, "WiredConnect commandKind");
    check(stillwater::svc::commandKind("VpnToggle", k) && k == stillwater::svc::Command::VpnToggle, "VpnToggle commandKind");
}

void testSearchSections() {
    const auto wifiRes = settings::resolve("wifi");
    check(wifiRes.page != nullptr && wifiRes.page->id == "wifi", "wifi page resolves");
    if (wifiRes.page) {
        check(settings::sectionFor(*wifiRes.page, "ethernet") == "wired", "ethernet query jumps to wired section");
        check(settings::sectionFor(*wifiRes.page, "wireguard") == "vpn", "wireguard query jumps to vpn section");
        check(settings::sectionFor(*wifiRes.page, "forget").empty(), "forget query stays at top wifi section");
    }
}

}  // namespace

int main() {
    testConfigRoundTrip();
    testConfigValidation();
    testCommandKinds();
    testSearchSections();
    return gFailures == 0 ? 0 : 1;
}
