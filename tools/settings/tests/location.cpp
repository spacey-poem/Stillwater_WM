#include "services/backends.hpp"
#include "services/gnss_util.hpp"
#include "services/sdbus.hpp"
#include "services/ui_service.hpp"
#include "util/map_provider.hpp"
#include "location_util.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace stillwater::svc;
using namespace settings;

namespace stillwater::svc {
uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}
BusState::~BusState() {
    sd_bus_slot_unref(geoclueAgentSlot);
    sd_bus_slot_unref(geoclueClientSlot);
    sd_bus_slot_unref(locationPortalSlot);
    sd_bus_slot_unref(locationImplPortalSlot);
    if (sys) sd_bus_flush_close_unref(sys);
    if (user) sd_bus_flush_close_unref(user);
    gpsQuit = true;
    if (gpsThread.joinable()) gpsThread.join();
}
}  // namespace stillwater::svc

namespace {

void check(bool condition, const std::string &msg) {
    if (!condition) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
    std::cout << "  ✓ " << msg << "\n";
}

void testHaversine() {
    std::cout << "[Test 1] Haversine Distance Calculations:\n";
    // Distance to self is 0
    const double d0 = haversineDistanceMeters(19.24, 73.13, 19.24, 73.13);
    check(std::abs(d0) < 0.001, "Zero distance between identical points");

    // London (51.5074 N, 0.1278 W) to Paris (48.8566 N, 2.3522 E) is ~343-344 km
    const double dLondonParis = haversineDistanceMeters(51.5074, -0.1278, 48.8566, 2.3522);
    check(dLondonParis >= 340000.0 && dLondonParis <= 346000.0,
          "London to Paris distance (~343 km, got " + formatDistance(dLondonParis) + ")");

    // Mumbai (18.9388 N, 72.8354 E) to Kalyan (19.2437 N, 73.1355 E) is ~45 km
    const double dMumbaiKalyan = haversineDistanceMeters(18.9388, 72.8354, 19.2437, 73.1355);
    check(dMumbaiKalyan >= 40000.0 && dMumbaiKalyan <= 50000.0,
          "Mumbai to Kalyan distance (~45 km, got " + formatDistance(dMumbaiKalyan) + ")");
}

void testFormatting() {
    std::cout << "[Test 2] Coordinate and Accuracy Formatting:\n";
    const std::string coordNorthEast = formatCoord(19.2437, 73.1355);
    check(coordNorthEast.find("19.2437° N") != std::string::npos &&
          coordNorthEast.find("73.1355° E") != std::string::npos,
          "North / East hemisphere formatting: " + coordNorthEast);

    const std::string coordSouthWest = formatCoord(-33.8688, -151.2093);
    check(coordSouthWest.find("33.8688° S") != std::string::npos &&
          coordSouthWest.find("151.2093° W") != std::string::npos,
          "South / West hemisphere formatting: " + coordSouthWest);

    const std::string accMeters = formatAccuracy(250.0);
    check(accMeters == "± 250 m", "Meters accuracy format: " + accMeters);

    const std::string accKm = formatAccuracy(25000.0);
    check(accKm == "± 25.0 km", "Kilometers accuracy format: " + accKm);

    const std::string distMeters = formatDistance(450.0);
    check(distMeters == "450 m", "Distance in meters: " + distMeters);

    const std::string distKm = formatDistance(12500.0);
    check(distKm == "12.50 km", "Distance in km: " + distKm);
}

void testJsonParsing() {
    std::cout << "[Test 3] Geolocation JSON Payload Parsing:\n";
    const std::string mockJson = "{\n"
                                 "  \"location\": {\n"
                                 "    \"lat\": 19.2437,\n"
                                 "    \"lng\": 73.1355\n"
                                 "  },\n"
                                 "  \"accuracy\": 25000.0\n"
                                 "}";

    double lat = 0.0, lng = 0.0, acc = 0.0;
    bool ok = false;
    auto latPos = mockJson.find("\"lat\":");
    auto lngPos = mockJson.find("\"lng\":");
    if (latPos != std::string::npos && lngPos != std::string::npos) {
        lat = std::stod(mockJson.substr(latPos + 6));
        lng = std::stod(mockJson.substr(lngPos + 6));
        auto accPos = mockJson.find("\"accuracy\":");
        if (accPos != std::string::npos) {
            acc = std::stod(mockJson.substr(accPos + 11));
        }
        ok = true;
    }
    check(ok, "Successfully parsed mock Geolocation JSON response");
    check(std::abs(lat - 19.2437) < 0.0001, "Parsed lat matches 19.2437");
    check(std::abs(lng - 73.1355) < 0.0001, "Parsed lng matches 73.1355");
    check(std::abs(acc - 25000.0) < 0.1, "Parsed accuracy matches 25000.0");
}

struct SignalContext {
    bool received = false;
    double lat = 0.0;
    double lon = 0.0;
    double acc = 0.0;
};

void testPortal() {
    std::cout << "[Test 4] XDG Desktop Portal Location Provider:\n";
    BusState st;
    st.status.location.enabled = true;
    st.status.location.google.valid = true;
    st.status.location.google.latitude = 19.2437;
    st.status.location.google.longitude = 73.1355;
    st.status.location.google.accuracyMeters = 2500.0;

    int r = sd_bus_open_user(&st.user);
    if (r < 0 || !st.user) {
        std::cout << "  (Skipping portal test: no user D-Bus available in this environment)\n";
        return;
    }

    locationPortalMatches(st);
    check(st.locationPortalSlot != nullptr, "Portal vtable registered on user D-Bus");

    // Connect client connection to simulate an application querying location
    sd_bus *client = nullptr;
    r = sd_bus_open_user(&client);
    check(r >= 0 && client != nullptr, "Connected client to user D-Bus");

    const char *uniqueName = nullptr;
    sd_bus_get_unique_name(st.user, &uniqueName);
    check(uniqueName != nullptr, "Obtained unique bus name for provider: " + std::string(uniqueName ? uniqueName : ""));

    std::atomic<bool> pump{true};
    std::thread busThread([&st, &pump]() {
        while (pump) {
            while (sd_bus_process(st.user, nullptr) > 0) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    // 1. Call CreateSession
    sd_bus_message *m = nullptr;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    r = sd_bus_message_new_method_call(client, &m, uniqueName, "/org/freedesktop/portal/desktop",
                                       "org.freedesktop.portal.Location", "CreateSession");
    check(r >= 0, "Created CreateSession method call");

    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_open_container(m, 'e', "sv");
    sd_bus_message_append(m, "s", "session_handle_token");
    sd_bus_message_open_container(m, 'v', "s");
    sd_bus_message_append(m, "s", "test_token_42");
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);
    sd_bus_message_close_container(m);

    sd_bus_message *reply = nullptr;
    r = sd_bus_call(client, m, 2000000, &err, &reply);
    check(r >= 0, "CreateSession returned successfully");

    const char *sessHandle = nullptr;
    r = sd_bus_message_read(reply, "o", &sessHandle);
    check(r >= 0 && sessHandle != nullptr, "CreateSession returned session handle: " + std::string(sessHandle ? sessHandle : ""));
    check(std::string(sessHandle).find("test_token_42") != std::string::npos, "Session handle contains token");
    const std::string sessionPath = sessHandle;
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);

    // 2. Register signal handler on client for LocationUpdated
    SignalContext sigCtx;
    sd_bus_slot *signalSlot = nullptr;
    r = sd_bus_match_signal(client, &signalSlot, uniqueName, "/org/freedesktop/portal/desktop",
                            "org.freedesktop.portal.Location", "LocationUpdated",
                            [](sd_bus_message *sm, void *userdata, sd_bus_error *) -> int {
                                auto *ctx = static_cast<SignalContext *>(userdata);
                                const char *handle = nullptr;
                                if (sd_bus_message_read(sm, "o", &handle) < 0) return 0;
                                if (sd_bus_message_enter_container(sm, 'a', "{sv}") >= 0) {
                                    while (sd_bus_message_enter_container(sm, 'e', "sv") > 0) {
                                        const char *key = nullptr;
                                        if (sd_bus_message_read_basic(sm, 's', &key) >= 0 && key) {
                                            if (std::strcmp(key, "Latitude") == 0) {
                                                sd_bus_message_enter_container(sm, 'v', "d");
                                                sd_bus_message_read_basic(sm, 'd', &ctx->lat);
                                                sd_bus_message_exit_container(sm);
                                            } else if (std::strcmp(key, "Longitude") == 0) {
                                                sd_bus_message_enter_container(sm, 'v', "d");
                                                sd_bus_message_read_basic(sm, 'd', &ctx->lon);
                                                sd_bus_message_exit_container(sm);
                                            } else if (std::strcmp(key, "Accuracy") == 0) {
                                                sd_bus_message_enter_container(sm, 'v', "d");
                                                sd_bus_message_read_basic(sm, 'd', &ctx->acc);
                                                sd_bus_message_exit_container(sm);
                                            }
                                        }
                                        sd_bus_message_exit_container(sm);
                                    }
                                    sd_bus_message_exit_container(sm);
                                }
                                ctx->received = true;
                                return 0;
                            }, &sigCtx);
    check(r >= 0, "Registered LocationUpdated signal match rule");

    // 3. Call Start(sessionPath, "", {})
    m = nullptr;
    err = SD_BUS_ERROR_NULL;
    r = sd_bus_message_new_method_call(client, &m, uniqueName, "/org/freedesktop/portal/desktop",
                                       "org.freedesktop.portal.Location", "Start");
    check(r >= 0, "Created Start method call");
    sd_bus_message_append(m, "os", sessionPath.c_str(), "");
    sd_bus_message_open_container(m, 'a', "{sv}");
    sd_bus_message_close_container(m);

    reply = nullptr;
    r = sd_bus_call(client, m, 2000000, &err, &reply);
    check(r >= 0, "Start returned successfully");
    const char *reqHandle = nullptr;
    sd_bus_message_read(reply, "o", &reqHandle);
    check(reqHandle != nullptr, "Start returned request handle: " + std::string(reqHandle ? reqHandle : ""));
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);

    // 4. Wait for LocationUpdated signal
    for (int i = 0; i < 40 && !sigCtx.received; ++i) {
        while (sd_bus_process(client, nullptr) > 0) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(sigCtx.received, "Received LocationUpdated signal on client");
    check(std::abs(sigCtx.lat - 19.2437) < 0.0001, "Signal Latitude matches: " + std::to_string(sigCtx.lat));
    check(std::abs(sigCtx.lon - 73.1355) < 0.0001, "Signal Longitude matches: " + std::to_string(sigCtx.lon));
    check(std::abs(sigCtx.acc - 2500.0) < 0.1, "Signal Accuracy matches: " + std::to_string(sigCtx.acc));

    // Cleanup client resources
    sd_bus_slot_unref(signalSlot);
    pump = false;
    busThread.join();
    sd_bus_flush_close_unref(client);
}

void printBox(const std::string &title, const std::vector<std::string> &lines) {
    const size_t width = 64;
    std::cout << "┌─ " << title;
    for (size_t i = title.size() + 3; i < width + 2; ++i) std::cout << "─";
    std::cout << "┐\n";
    for (const auto &l : lines) {
        std::cout << "│  " << std::left << std::setw(width - 2) << l << "│\n";
    }
    std::cout << "└";
    for (size_t i = 0; i < width + 2; ++i) std::cout << "─";
    std::cout << "┘\n";
}

void runLiveInspection() {
    std::cout << "\n=======================================================\n";
    std::cout << "   Live Coarse Location Test (GeoClue2 & Google API)  \n";
    std::cout << "=======================================================\n";

    BusState st;
    if (sd_bus_open_system(&st.sys) < 0) {
        std::cerr << "Warning: Could not connect to system D-Bus. GeoClue may be unavailable.\n";
        st.sys = nullptr;
    }

    std::cout << "Initializing GeoClue2 and Google/BeaconDB providers...\n";
    st.status.location.enabled = true;
    locationMatches(st);

    // Pump bus messages and wait up to 4 seconds for asynchronous fixes
    std::cout << "Waiting for fixes to arrive...\n";
    for (int i = 0; i < 40; ++i) {
        if (st.sys) {
            while (sd_bus_process(st.sys, nullptr) > 0) {}
        }
        if (st.dirty & Loc) {
            st.dirty &= ~Loc;
            readLocation(st);
        }
        if (st.status.location.geoclue.valid && st.status.location.google.valid) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    const auto &gc = st.status.location.geoclue;
    const auto &gg = st.status.location.google;

    // GeoClue Card
    std::vector<std::string> gcLines;
    if (gc.valid) {
        gcLines.push_back("Status:       VALID FIX");
        gcLines.push_back("Coordinates:  " + formatCoord(gc.latitude, gc.longitude));
        gcLines.push_back("Accuracy:     " + formatAccuracy(gc.accuracyMeters));
        gcLines.push_back("Description:  " + gc.description);
        gcLines.push_back("Provider:     GeoClue2 (D-Bus)");
    } else {
        gcLines.push_back("Status:       NO FIX (Waiting / Agent authorization timeout)");
        gcLines.push_back("Hint:         Ensure geoclue.service is active");
    }
    printBox("GeoClue2 (Linux System D-Bus)", gcLines);

    // Google / BeaconDB Card
    std::vector<std::string> ggLines;
    if (gg.valid) {
        ggLines.push_back("Status:       VALID FIX");
        ggLines.push_back("Coordinates:  " + formatCoord(gg.latitude, gg.longitude));
        ggLines.push_back("Accuracy:     " + formatAccuracy(gg.accuracyMeters));
        ggLines.push_back("Description:  " + gg.description);
        ggLines.push_back("Provider:     Google Geolocation API / BeaconDB");
    } else {
        ggLines.push_back("Status:       NO FIX (" + (st.status.location.error.empty() ? "Pending" : st.status.location.error) + ")");
        ggLines.push_back("Hint:         Requires network access to googleapis.com or beacondb.net");
    }
    printBox("Google Geolocation API / BeaconDB", ggLines);

    // Agreement Delta Card
    if (gc.valid && gg.valid) {
        const double delta = haversineDistanceMeters(gc.latitude, gc.longitude, gg.latitude, gg.longitude);
        std::vector<std::string> deltaLines;
        deltaLines.push_back("Discrepancy:  " + formatDistance(delta));
        if (delta < 5000.0) {
            deltaLines.push_back("Agreement:    HIGH (Both providers locate within same 5 km vicinity)");
        } else if (delta < 50000.0) {
            deltaLines.push_back("Agreement:    COARSE (Both providers agree on metropolitan region)");
        } else {
            deltaLines.push_back("Agreement:    DIVERGENT (Possible VPN / mismatched IP geo database)");
        }
        printBox("Dual Provider Comparison / Agreement", deltaLines);
    }
}

void testMapProvider() {
    std::cout << "[Test 5] System Map Service Provider & Tile Math:\n";
    const auto &providers = stillwater::util::builtinMapProviders();
    check(providers.size() >= 4, "At least 4 built-in map providers registered");
    check(stillwater::util::findMapProvider("carto_dark").dark, "Carto Dark Matter marked as dark basemap");
    check(stillwater::util::findMapProvider("unknown_id").id == "osm", "Unknown provider falls back to OpenStreetMap");

    // London (51.5074, -0.1278) at zoom 11 -> x=1023, y=681
    const auto tile = stillwater::util::latLonToTile(51.5074, -0.1278, 11);
    check(tile.z == 11, "Tile zoom preserved");
    check(tile.x == 1023 && tile.y == 681, "London tile coordinates at z=11 match (1023, 681)");
    check(tile.fracX >= 0.0 && tile.fracX <= 1.0 && tile.fracY >= 0.0 && tile.fracY <= 1.0,
          "Fractional tile offsets within [0, 1]");

    const std::string url = stillwater::util::formatTileUrl(
        stillwater::util::findMapProvider("osm"), tile.z, tile.x, tile.y);
    check(url == "https://tile.openstreetmap.org/11/1023/681.png", "Formatted OSM tile URL: " + url);

    namespace fs = std::filesystem;
    const fs::path tmpIni = fs::temp_directory_path() / "stillwater_location_test.ini";
    std::error_code ec;
    fs::remove(tmpIni, ec);
    check(stillwater::util::loadSystemMapProvider(tmpIni.string()) == "osm", "Default provider is osm when INI missing");
    check(stillwater::util::saveSystemMapProvider("topo", tmpIni.string()), "Saved topo provider to INI");
    check(stillwater::util::loadSystemMapProvider(tmpIni.string()) == "topo", "Loaded topo provider from INI");
    fs::remove(tmpIni, ec);
}

void testGnssAndNmea() {
    std::cout << "[Test 6] GPS/GNSS Hardware Detection & NMEA Parsing:\n";
    namespace fs = std::filesystem;
    const fs::path tmpRoot = fs::temp_directory_path() / "stillwater_gnss_test";
    std::error_code ec;
    fs::remove_all(tmpRoot, ec);

    const auto missing = stillwater::svc::detectGnssSysfs((tmpRoot / "missing").string(), "");
    check(!missing.present, "Missing sysfs gnss directory reports no GPS radio");

    const fs::path sysGnss = tmpRoot / "sys_class_gnss";
    const fs::path devRoot = tmpRoot / "dev";
    fs::create_directories(sysGnss / "gnss0", ec);
    fs::create_directories(devRoot, ec);
    {
        std::ofstream tf(sysGnss / "gnss0" / "type");
        tf << "NMEA\n";
    }
    {
        std::ofstream df(devRoot / "gnss0");
        df << "";
    }
    const auto found = stillwater::svc::detectGnssSysfs(sysGnss.string(), devRoot.string());
    check(found.present && found.driver == "NMEA" && found.devNode == (devRoot / "gnss0").string(),
          "Detected mock /dev/gnss0 with NMEA driver");
    fs::remove_all(tmpRoot, ec);

    // Valid GGA sentence: 4807.038 N, 01131.000 E, fix=1, 8 sats, HDOP=0.9, alt=545.4m
    const auto gga = stillwater::svc::parseNmeaSentence(
        "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47");
    check(gga.valid && gga.hasPosition, "Parsed valid $GPGGA position");
    check(std::abs(gga.latitude - 48.1173) < 0.0002, "Parsed GGA latitude (~48.1173 N)");
    check(std::abs(gga.longitude - 11.5167) < 0.0002, "Parsed GGA longitude (~11.5167 E)");
    check(gga.hasSatellites && gga.satellites == 8, "Parsed GGA satellite count = 8");
    check(gga.hasHdop && std::abs(gga.hdop - 0.9) < 0.01, "Parsed GGA HDOP = 0.9");
    check(gga.hasAltitude && std::abs(gga.altitudeMeters - 545.4) < 0.1, "Parsed GGA altitude = 545.4 m");

    // Invalid checksum must be rejected
    const auto bad = stillwater::svc::parseNmeaSentence(
        "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*FF");
    check(!bad.valid, "Rejected NMEA sentence with bad checksum");

    // Coarse / fine command toggling
    BusState st;
    st.status.location.enabled = true;
    st.status.location.coarseEnabled = true;
    st.status.location.google.valid = true;
    locationCommand(st, {Command::LocationCoarseEnable, {}, {}, 0, false});
    check(!st.status.location.coarseEnabled && !st.status.location.google.valid,
          "LocationCoarseEnable(false) clears coarse fixes");
    locationCommand(st, {Command::LocationFineEnable, {}, {}, 0, true});
    check(!st.status.location.gps.enabled, "LocationFineEnable ignored when no GPS radio present");
}

}  // namespace

int main(int argc, char **argv) {
    bool live = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--live" || std::string(argv[i]) == "--refresh") {
            live = true;
        }
    }

    std::cout << "Running settings-location-test suite...\n";
    testHaversine();
    testFormatting();
    testJsonParsing();
    testPortal();
    testMapProvider();
    testGnssAndNmea();
    std::cout << "All unit tests passed successfully!\n";

    if (live) {
        runLiveInspection();
    } else {
        std::cout << "\nTip: Run with '--live' to test live GeoClue2 and Google/BeaconDB queries.\n";
    }

    return 0;
}
