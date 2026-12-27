#include "net_usage.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using namespace settings;
namespace fs = std::filesystem;

namespace {
void check(bool b, const char *msg) {
    if (!b) {
        std::cerr << "Assertion failed: " << msg << "\n";
        std::exit(1);
    }
}

std::string dayOffset(int delta) {
    std::time_t t = std::time(nullptr) + std::time_t(delta) * 86400;
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[16];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    return buf;
}
}  // namespace

int main() {
    // Formatting checks
    check(NetUsage::formatBytes(0) == "0 B", "0 B");
    check(NetUsage::formatBytes(999) == "999 B", "999 B");
    check(NetUsage::formatBytes(1500) == "1.5 KB", "1.5 KB");
    check(NetUsage::formatBytes(15000000) == "15 MB", "15 MB");
    check(NetUsage::formatRate(2500000) == "2.5 MB/s", "2.5 MB/s");

    // Aggregation + filtering + sorting checks
    NetSnapshot snap;
    const std::string today = dayOffset(0);
    const std::string yest = dayOffset(-1);
    snap.days[today]["a"] = {"a", "App A", "app.a", "a", {}, 1200, 800};
    snap.days[today]["b"] = {"b", "App B", "app.b", "b", {}, 400, 500};  // 900 < 1000 threshold
    snap.days[yest]["a"] = {"a", "App A", "app.a", "a", {}, 3000, 1000};
    snap.days[yest]["c"] = {"c", "App C", "app.c", "c", {}, 10000, 0};

    const auto oneDay = NetUsage::usage(snap, 1);
    check(oneDay.size() == 1 && oneDay[0].key == "a" && oneDay[0].rx == 1200, "1-day filter");

    const auto sevenDay = NetUsage::usage(snap, 7);
    check(sevenDay.size() == 2, "7-day threshold + merge");
    check(sevenDay[0].key == "c" && sevenDay[1].key == "a" && sevenDay[1].rx == 4200, "7-day sort");

    const auto daily = NetUsage::daily(snap, 7);
    check(daily.size() == 7, "7 daily buckets");
    check(daily[5].day == yest && daily[5].rx == 13000 && daily[5].tx == 1000, "yesterday sum");
    check(daily[6].day == today && daily[6].rx == 1600 && daily[6].tx == 1300, "today sum");

    // End-to-end JSON + mock netmon socket + clear()
    const fs::path tmp = fs::temp_directory_path() / ("settings-netusage-" + std::to_string(getpid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp / "MyShell/TelemetryService");
    {
        std::ofstream f(tmp / "MyShell/TelemetryService/netusage.json");
        f << "{\"version\":1,\"days\":{\"" << today << "\":{\"app:demo\":{\"name\":\"Demo App\",\"appId\":\"demo\",\"icon\":\"demo\",\"rx\":2000,\"tx\":1000}}}}";
    }
    const fs::path sockPath = tmp / "netmon.sock";
    const int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    check(srv >= 0, "socket");
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    check(sockPath.string().size() < sizeof(addr.sun_path), "sock path len");
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sockPath.c_str());
    check(bind(srv, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0, "bind");
    check(listen(srv, 1) == 0, "listen");

    setenv("XDG_DATA_HOME", tmp.c_str(), 1);
    setenv("STILLWATER_NETMON_SOCKET", sockPath.c_str(), 1);
    // The network broker's side: process 4242 is its, and what it moved was two others'.
    const fs::path netPath = tmp / "net.sock";
    const int netSrv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", netPath.c_str());
    check(bind(netSrv, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0 && listen(netSrv, 1) == 0, "the broker's socket");
    setenv("STILLWATER_NET_SOCKET", netPath.c_str(), 1);

    NetUsage nu;
    check(nu.start(), "NetUsage::start");
    pollfd spfd{srv, POLLIN, 0};
    check(poll(&spfd, 1, 3000) == 1, "mock client connected");
    const int cli = accept(srv, nullptr, nullptr);
    check(cli >= 0, "accept");
    const std::string msg = "{\"pid\":" + std::to_string(getpid()) + ",\"rx\":1500,\"tx\":500,\"comm\":\"test\"}\n{\"tick\":1000}\n";
    check(send(cli, msg.data(), msg.size(), 0) == ssize_t(msg.size()), "send delta");

    NetSnapshot live;
    bool gotLive = false;
    for (int i = 0; i < 20; ++i) {
        pollfd pfd{nu.fd(), POLLIN, 0};
        if (poll(&pfd, 1, 200) > 0 && nu.take(live)) {
            if (live.available && live.rxRate > 0) { gotLive = true; break; }
        }
    }
    check(gotLive, "received live rates");
    check(live.rxRate == 750.0 && live.txRate == 250.0, "smoothed rates match");
    const auto liveRows = NetUsage::usage(live, 1);
    check(liveRows.size() == 2, "base json + live app merged");

    pollfd npfd{netSrv, POLLIN, 0};
    check(poll(&npfd, 1, 3000) == 1, "the broker is watched");
    const int netCli = accept(netSrv, nullptr, nullptr);
    const std::string who = "{\"pid\":4242}\n{\"moved\":{\"maps.tiles\":[100,5000],\"calendar.feeds\":[1,1000],\"app:dev.example.none\":[200,7000]}}\n";
    check(send(netCli, who.data(), who.size(), 0) == ssize_t(who.size()), "send the broker's");
    usleep(200000);
    const std::string its = "{\"pid\":4242,\"rx\":13000,\"tx\":301,\"comm\":\"stillwater-netd\"}\n{\"tick\":1000}\n";
    check(send(cli, its.data(), its.size(), 0) == ssize_t(its.size()), "send the counter's");
    std::map<std::string, NetAppTotal> by;
    for (int i = 0; i < 20 && !by.count("plugin:dev.example.none"); ++i) {
        pollfd pfd{nu.fd(), POLLIN, 0};
        if (poll(&pfd, 1, 200) > 0 && nu.take(live))
            for (const auto &r : NetUsage::usage(live, 1)) by[r.key] = r;
    }
    check(by["plugin:dev.example.none"].rx == 7000 && by["plugin:dev.example.none"].name == "dev.example.none", "a plugin's under its own name");
    check(by["net:stillwater"].rx == 6000 && by["net:stillwater"].tx == 101 && by["net:stillwater"].name == "Stillwater", "our own parts' together");
    check(by.size() == 4, "nothing as the broker's");
    close(netCli);
    close(netSrv);

    nu.clear();
    bool cleared = false;
    for (int i = 0; i < 20; ++i) {
        pollfd pfd{nu.fd(), POLLIN, 0};
        if (poll(&pfd, 1, 200) > 0 && nu.take(live)) {
            if (NetUsage::usage(live, 7).empty()) { cleared = true; break; }
        }
    }
    check(cleared, "cleared history");

    nu.stop();
    close(cli);
    close(srv);
    fs::remove_all(tmp);
    std::cout << "NetUsage formatting, aggregation, socket streaming, and reset verified\n";
    return 0;
}
