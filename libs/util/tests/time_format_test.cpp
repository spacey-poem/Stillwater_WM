#include "util/time_format.hpp"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace stillwater::timefmt;

namespace {

int g_fail = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond << "\n";             \
            ++g_fail;                                                                              \
        }                                                                                          \
    } while (0)

}  // namespace

int main() {
    // 24-hour and 12-hour minutes formatting.
    CHECK(formatMinutes(0, false) == "00:00");
    CHECK(formatMinutes(7 * 60 + 5, false) == "07:05");
    CHECK(formatMinutes(12 * 60, false) == "12:00");
    CHECK(formatMinutes(18 * 60 + 30, false) == "18:30");
    CHECK(formatMinutes(23 * 60 + 59, false) == "23:59");

    CHECK(formatMinutes(0, true) == "12:00 AM");
    CHECK(formatMinutes(7 * 60 + 5, true) == "7:05 AM");
    CHECK(formatMinutes(12 * 60, true) == "12:00 PM");
    CHECK(formatMinutes(13 * 60 + 45, true) == "1:45 PM");
    CHECK(formatMinutes(23 * 60 + 59, true) == "11:59 PM");

    // Persistence in TelemetryService.conf under a temporary XDG_CONFIG_HOME.
    const fs::path tmp = fs::temp_directory_path() / ("sw_timefmt_test_" + std::to_string(::getpid()));
    fs::create_directories(tmp / "MyShell");
    ::setenv("XDG_CONFIG_HOME", tmp.c_str(), 1);
    setOverride12Hour(std::nullopt);

    CHECK(set12Hour(true));
    CHECK(is12Hour());
    CHECK(formatMinutes(14 * 60 + 5) == "2:05 PM");

    CHECK(set12Hour(false));
    CHECK(!is12Hour());
    CHECK(formatMinutes(14 * 60 + 5) == "14:05");

    fs::remove_all(tmp);
    return g_fail == 0 ? 0 : 1;
}
