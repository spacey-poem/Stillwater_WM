// DDC/CI packets and MonitorBrightness on the fake bus (MYSHELL_DDC_FAKE).

#include "display/ddc.hpp"
#include "display/monitor_brightness.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

using namespace stillwater::iface;

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); \
            ++failures;                                                  \
        }                                                                \
    } while (0)

static std::vector<uint8_t> reply(std::vector<uint8_t> body) {
    uint8_t chk = 0x50;
    for (uint8_t b : body) chk ^= b;
    body.push_back(chk);
    return body;
}

static std::string readAll(const std::string &p) {
    std::ifstream f(p);
    std::string s;
    std::getline(f, s);
    return s;
}

// Drains until `done` or 3 s.
template <class F>
static bool waitFor(MonitorBrightness &mb, F done, int ms = 3000) {
    for (int i = 0; i < ms / 10; ++i) {
        pollfd p{mb.fd(), POLLIN, 0};
        ::poll(&p, 1, 10);
        mb.drain();
        if (done()) return true;
    }
    return false;
}

int main() {
    // The canonical packets (DDC/CI 1.1, ddcutil's traces).
    CHECK((ddc::getVcpRequest(0x10) == std::vector<uint8_t>{0x51, 0x82, 0x01, 0x10, 0xac}));
    CHECK((ddc::setVcpRequest(0x10, 50) == std::vector<uint8_t>{0x51, 0x84, 0x03, 0x10, 0x00, 0x32, 0x9a}));

    uint16_t cur = 0, max = 0;
    std::string err;
    auto ok = reply({0x6e, 0x88, 0x02, 0x00, 0x10, 0x00, 0x00, 0x64, 0x00, 0x2a});
    CHECK(ddc::parseVcpReply(ok.data(), ok.size(), 0x10, cur, max, &err));
    CHECK(cur == 42 && max == 100);
    auto bad = ok;
    bad.back() ^= 1;
    CHECK(!ddc::parseVcpReply(bad.data(), bad.size(), 0x10, cur, max, &err) && err == "bad checksum");
    auto unsupported = reply({0x6e, 0x88, 0x02, 0x01, 0x10, 0x00, 0x00, 0x64, 0x00, 0x2a});
    CHECK(!ddc::parseVcpReply(unsupported.data(), unsupported.size(), 0x10, cur, max, &err) && err == "feature not supported");
    const uint8_t null[] = {0x6e, 0x80, 0xbe};
    CHECK(!ddc::parseVcpReply(null, sizeof null, 0x10, cur, max, &err) && err == "busy");
    auto other = reply({0x6e, 0x88, 0x02, 0x00, 0x12, 0x00, 0x00, 0x64, 0x00, 0x2a});
    CHECK(!ddc::parseVcpReply(other.data(), other.size(), 0x10, cur, max, &err));

    // The manager on the fake bus: DP-1 answers (max 200), HDMI-A-1 doesn't, eDP-1 is the panel.
    const std::string dir = "/tmp/sw_ddc_test_" + std::to_string(getpid());
    std::filesystem::create_directories(dir);
    { std::ofstream(dir + "/DP-1") << "100 200\n"; }
    ::setenv("MYSHELL_DDC_FAKE", dir.c_str(), 1);
    int panel = 40;
    {
        MonitorBrightness mb({
            .isInternal = [](const std::string &n) { return n == "eDP-1"; },
            .internalPercent = [&] { return panel; },
            .setInternal = [&](int p) { panel = p; return true; },
        });
        mb.setOutputs({"eDP-1", "DP-1", "HDMI-A-1"});
        CHECK(mb.percent("eDP-1") == 40);
        CHECK(mb.percent("DP-1") == -1);  // probing
        CHECK(waitFor(mb, [&] { return mb.percent("DP-1") == 50 && mb.json().find(R"("name":"HDMI-A-1","kind":"ddc","state":"unsupported")") != std::string::npos; }));
        CHECK(mb.set("eDP-1", 70) && panel == 70);
        CHECK(!mb.set("HDMI-A-1", 30));
        // A drag: many values, the last one lands.
        for (int p = 10; p <= 80; ++p) CHECK(mb.set("DP-1", p));
        CHECK(mb.percent("DP-1") == 80);
        CHECK(waitFor(mb, [&] { return readAll(dir + "/DP-1") == "160 200"; }));
        CHECK(mb.set("DP-1", 0) && mb.percent("DP-1") == 1);  // never black
        CHECK(waitFor(mb, [&] { return readAll(dir + "/DP-1") == "2 200"; }));
        // Someone changes it on the monitor itself: a refresh reads it back.
        { std::ofstream(dir + "/DP-1") << "150 200\n"; }
        mb.refresh();
        CHECK(waitFor(mb, [&] { return mb.percent("DP-1") == 75; }));
        // Unplugged and back.
        mb.setOutputs({"eDP-1"});
        CHECK(mb.percent("DP-1") == -1);
        mb.setOutputs({"eDP-1", "DP-1"});
        CHECK(waitFor(mb, [&] { return mb.percent("DP-1") == 75; }));
        // Asleep (a suspend): it stops answering and a write fails. The slider keeps its level and
        // still moves; the monitor is probed again by itself and the last level lands once it's awake.
        { std::ofstream(dir + "/DP-1") << "asleep\n"; }
        ::chmod((dir + "/DP-1").c_str(), 0444);
        CHECK(mb.set("DP-1", 40));
        CHECK(waitFor(mb, [&] { return mb.json().find(R"("name":"DP-1","kind":"ddc","state":"probing","percent":40)") != std::string::npos; }));
        CHECK(mb.percent("DP-1") == 40 && mb.set("DP-1", 45));
        // Unplugged and back while asleep (a monitor's wake): its level is remembered.
        mb.setOutputs({"eDP-1"});
        mb.setOutputs({"eDP-1", "DP-1"});
        CHECK(mb.percent("DP-1") == 45 && mb.set("DP-1", 45));
        ::chmod((dir + "/DP-1").c_str(), 0644);
        { std::ofstream(dir + "/DP-1") << "150 200\n"; }
        CHECK(waitFor(mb, [&] { return readAll(dir + "/DP-1") == "90 200" && mb.json().find(R"("name":"DP-1","kind":"ddc","state":"ready","percent":45)") != std::string::npos; }, 20000));
        // A monitor that never answered is unsupported, yet found by itself once its DDC/CI comes up.
        mb.setOutputs({"eDP-1", "DP-1", "HDMI-A-1"});
        CHECK(waitFor(mb, [&] { return mb.json().find(R"("name":"HDMI-A-1","kind":"ddc","state":"unsupported")") != std::string::npos; }));
        CHECK(!mb.set("HDMI-A-1", 30));
        { std::ofstream(dir + "/HDMI-A-1") << "30 100\n"; }
        CHECK(waitFor(mb, [&] { return mb.percent("HDMI-A-1") == 30; }, 20000));
        std::printf("%s", mb.describe().c_str());
    }  // the thread stops here
    std::filesystem::remove_all(dir);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("ddc_test: ok\n");
    return failures ? 1 : 0;
}
