#include "screen_usage.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using settings::ScreenUsage;

namespace {

void check(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << '\n';
        std::exit(1);
    }
}

std::string hourList(int hour, double val) {
    std::string s;
    for (int i = 0; i < 24; ++i) {
        if (i > 0) s += ',';
        s += (i == hour) ? std::to_string(int(val)) : "0";
    }
    return s;
}

}  // namespace

int main() {
    check(ScreenUsage::formatDuration(0) == "0 min", "0s");
    check(ScreenUsage::formatDuration(15) == "Under 1 min", "15s");
    check(ScreenUsage::formatDuration(120) == "2 min", "120s");
    check(ScreenUsage::formatDuration(3600) == "1 h", "3600s");
    check(ScreenUsage::formatDuration(5400) == "1 h 30 min", "5400s");

    const int64_t now = 1700000000;
    check(ScreenUsage::formatWhen(0, now, false) == "Never", "when never");
    check(ScreenUsage::formatWhen(now - 30, now, false) == "Just now", "when just now");
    check(ScreenUsage::formatWhen(now - 600, now, false) == "10 min ago", "when 10m ago");

    check(ScreenUsage::shiftIsoDate("2026-03-01", -1) == "2026-02-28", "shift across month");
    check(ScreenUsage::shiftIsoDate("2026-01-01", -1) == "2025-12-31", "shift across year");

    const fs::path tmpDir = fs::temp_directory_path() / ("sw-screen-usage-test-" + std::to_string(::getpid()));
    fs::remove_all(tmpDir);
    fs::create_directories(tmpDir);
    ::setenv("MYSHELL_USAGE_DIR", tmpDir.c_str(), 1);

    // Write two days of synthetic TSV data.
    {
        std::ofstream out(tmpDir / "2026-12-15.tsv");
        out << "# myshell-usage 1\n";
        out << "firefox\t3\t1700000100\t" << hourList(10, 1800) << "\t" << hourList(10, 3600) << "\n";
        out << "foot\t1\t1700000050\t" << hourList(11, 600) << "\t" << hourList(11, 1200) << "\n";
    }
    {
        std::ofstream out(tmpDir / "2026-12-14.tsv");
        out << "# myshell-usage 1\n";
        out << "firefox\t2\t1699910000\t" << hourList(9, 900) << "\t" << hourList(9, 1800) << "\n";
    }
    {
        std::ofstream out(tmpDir / "last-used.tsv");
        out << "# myshell-usage 1\n";
        out << "foot\t1700000050\n";
        out << "firefox\t1700000100\n";
    }

    stillwater::svc::AppCatalog cat;
    stillwater::svc::AppEntry ff;
    ff.id = "firefox.desktop";
    ff.name = "Firefox";
    cat.apps.push_back(ff);
    cat.byId[ff.id] = 0;

    ScreenUsage su;
    const auto oneDay = su.period("2026-12-15", 1, &cat);
    check(oneDay.screen == 2400.0, "1-day total screen");
    check(oneDay.run == 4800.0, "1-day total run");
    check(oneDay.previous == 900.0, "1-day previous");
    check(oneDay.apps.size() == 2, "1-day app count");
    check(oneDay.apps[0].id == "firefox" && oneDay.apps[0].name == "Firefox", "1-day top app resolved");
    check(oneDay.apps[0].screen == 1800.0 && oneDay.apps[0].opens == 3, "1-day top app stats");
    check(oneDay.hours[10] == 1800.0 && oneDay.hours[11] == 600.0, "1-day hour buckets");

    const auto week = su.period("2026-12-15", 7, &cat);
    check(week.screen == 3300.0, "7-day total screen");
    check(week.days.size() == 7, "7-day bucket count");
    check(week.days[5].screen == 900.0 && week.days[6].screen == 2400.0, "7-day per-day values");

    const auto last = su.lastUsed(&cat);
    check(last.size() == 2, "lastUsed count");
    check(last[0].id == "firefox" && last[0].name == "Firefox", "lastUsed sorted most recent first");
    check(last[1].id == "foot", "lastUsed second");

    // Verify FLUSH_USAGE IPC round-trip.
    const fs::path sockPath = tmpDir / "wm.sock";
    const int srv = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(srv >= 0, "mock wm socket");
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", sockPath.c_str());
    check(::bind(srv, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0, "bind mock wm");
    check(::listen(srv, 1) == 0, "listen mock wm");
    ::setenv("MYSHELL_WM_SOCKET", sockPath.c_str(), 1);

    bool gotFlush = false;
    std::thread serverThread([&] {
        const int c = ::accept(srv, nullptr, nullptr);
        if (c >= 0) {
            char buf[64]{};
            const ssize_t n = ::recv(c, buf, sizeof buf - 1, 0);
            if (n > 0 && std::string(buf, size_t(n)).find("FLUSH_USAGE") != std::string::npos) {
                gotFlush = true;
                static constexpr const char kAck[] = "USAGE_FLUSHED\n";
                (void)::send(c, kAck, sizeof(kAck) - 1, 0);
            }
            ::close(c);
        }
    });

    check(su.refresh(true), "refresh acknowledged by mock wm");
    serverThread.join();
    check(gotFlush, "mock wm received FLUSH_USAGE");
    ::close(srv);

    fs::remove_all(tmpDir);
    std::cout << "ScreenUsage formatting, aggregation, lastUsed, and FLUSH_USAGE IPC verified\n";
    return 0;
}
