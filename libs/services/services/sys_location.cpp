#include "services/backends.hpp"
#include "services/gnss_util.hpp"
#include "services/sdbus.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

#ifdef MYSHELL_HAVE_CURL
#include <curl/curl.h>
#include "net/client.hpp"
#endif

namespace stillwater::svc {

namespace {

constexpr const char *kGeoClue = "org.freedesktop.GeoClue2";
constexpr const char *kManagerPath = "/org/freedesktop/GeoClue2/Manager";
constexpr const char *kManagerIface = "org.freedesktop.GeoClue2.Manager";
constexpr const char *kClientIface = "org.freedesktop.GeoClue2.Client";
constexpr const char *kLocationIface = "org.freedesktop.GeoClue2.Location";
constexpr const char *kAgentPath = "/org/freedesktop/GeoClue2/Agent";
constexpr const char *kAgentIface = "org.freedesktop.GeoClue2.Agent";

constexpr const char *kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char *kPortalIface = "org.freedesktop.portal.Location";
constexpr const char *kImplPortalIface = "org.freedesktop.impl.portal.Location";
// NOTE: Never claim "org.freedesktop.impl.portal.desktop.myshell" here.
// That well-known name belongs exclusively to myshell-files (the FileChooser portal backend).
constexpr const char *kPortalDesktopName = "org.freedesktop.impl.portal.desktop.myshell.location";

static std::atomic<uint64_t> sSessionSeq{0};

void emitPortalLocationUpdated(sd_bus *bus, const std::string &sessionHandle, double lat, double lon, double acc) {
    if (!bus || sessionHandle.empty()) return;
    for (const char *iface : {kPortalIface, kImplPortalIface}) {
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_signal(bus, &m, kPortalPath, iface, "LocationUpdated") < 0) continue;

        timespec ts{};
        clock_gettime(CLOCK_REALTIME, &ts);
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t usec = static_cast<uint64_t>(ts.tv_nsec / 1000);

        sd_bus_message_append(m, "o", sessionHandle.c_str());
        sd_bus_message_open_container(m, 'a', "{sv}");

        // Latitude
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append(m, "s", "Latitude");
        sd_bus_message_open_container(m, 'v', "d");
        sd_bus_message_append(m, "d", lat);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);

        // Longitude
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append(m, "s", "Longitude");
        sd_bus_message_open_container(m, 'v', "d");
        sd_bus_message_append(m, "d", lon);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);

        // Accuracy
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append(m, "s", "Accuracy");
        sd_bus_message_open_container(m, 'v', "d");
        sd_bus_message_append(m, "d", acc);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);

        // Timestamp (tt)
        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append(m, "s", "Timestamp");
        sd_bus_message_open_container(m, 'v', "(tt)");
        sd_bus_message_open_container(m, 'r', "tt");
        sd_bus_message_append(m, "tt", sec, usec);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);

        sd_bus_message_close_container(m);
        sd_bus_send(bus, m, nullptr);
        sd_bus_message_unref(m);
    }
}

void broadcastPortalFix(BusState &st, double lat, double lon, double acc) {
    if (!st.status.location.enabled || !st.user) return;
    for (const auto &session : st.locationPortalSessions) {
        emitPortalLocationUpdated(st.user, session, lat, lon, acc);
    }
}

// ── GeoClue Agent Vtable ──
// Whitelisted as 'geoclue-demo-agent' in /etc/geoclue/geoclue.conf on Linux systems.
int onAgentAuthorizeApp(sd_bus_message *m, void *, sd_bus_error *) {
    const char *desktopId = nullptr;
    uint32_t reqAccuracy = 0;
    if (sd_bus_message_read(m, "su", &desktopId, &reqAccuracy) < 0) return -EINVAL;
    // Always authorize for coarse city/neighborhood location
    const uint32_t allowedAccuracy = std::max(reqAccuracy, 6u);
    return sd_bus_reply_method_return(m, "bu", 1, allowedAccuracy);
}

int onAgentGetMaxAccuracy(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
    return sd_bus_message_append(reply, "u", 6u);  // Neighborhood level
}

static const sd_bus_vtable kAgentVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("AuthorizeApp", "su", "bu", onAgentAuthorizeApp, 0),
    SD_BUS_PROPERTY("MaxAccuracyLevel", "u", onAgentGetMaxAccuracy, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

void readLocationProperties(BusState &st, const std::string &locPath) {
    if (locPath.empty() || locPath == "/") return;
    double lat = 0.0, lon = 0.0, acc = 0.0;
    sdbus::Var vLat, vLon, vAcc, vDesc;
    if (sdbus::get(st.sys, kGeoClue, locPath.c_str(), kLocationIface, "Latitude", vLat)) lat = vLat.d;
    if (sdbus::get(st.sys, kGeoClue, locPath.c_str(), kLocationIface, "Longitude", vLon)) lon = vLon.d;
    if (sdbus::get(st.sys, kGeoClue, locPath.c_str(), kLocationIface, "Accuracy", vAcc)) acc = vAcc.d;
    std::string desc;
    if (sdbus::get(st.sys, kGeoClue, locPath.c_str(), kLocationIface, "Description", vDesc) && !vDesc.s.empty()) {
        desc = vDesc.s;
    } else {
        desc = "GeoClue2 (System Coarse Location)";
    }

    if (lat != 0.0 || lon != 0.0) {
        // Only a new fix marks it dirty: readLocation runs whenever Loc is
        // dirty, so marking an unchanged fix dirty re-read it forever (five
        // blocking bus calls a round, the bar rebuilt each time).
        const auto &old = st.status.location.geoclue;
        if (old.valid && old.latitude == lat && old.longitude == lon && old.accuracyMeters == acc && old.description == desc) return;
        st.status.location.geoclue = {
            .valid = true,
            .latitude = lat,
            .longitude = lon,
            .accuracyMeters = acc,
            .description = desc,
            .provider = "geoclue",
            .timestampMs = monoMs()
        };
        st.dirty |= Loc;
        broadcastPortalFix(st, lat, lon, acc);
    }
}

int onLocationSignal(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *member = sd_bus_message_get_member(msg);
    if (!member) return 0;
    if (!std::strcmp(member, "LocationUpdated")) {
        const char *oldLoc = nullptr, *newLoc = nullptr;
        if (sd_bus_message_read(msg, "oo", &oldLoc, &newLoc) >= 0 && newLoc) {
            readLocationProperties(*st, newLoc);
        }
    }
    return 0;
}

void initGeoClueClient(BusState &st) {
    if (!st.sys) return;
    if (!st.geoclueClient.empty()) return;

    if (!st.geoclueAgentSlot) {
        if (sd_bus_add_object_vtable(st.sys, &st.geoclueAgentSlot, kAgentPath, kAgentIface, kAgentVtable, &st) < 0) {
            // failed to register agent object
        }
    }

    sdbus::callAsync(st.sys, kGeoClue, kManagerPath, kManagerIface, "AddAgent",
                     [](sd_bus_message *m) {
                         return sd_bus_message_append(m, "s", "geoclue-demo-agent");
                     },
                     [&st](sd_bus_message *, const sd_bus_error *) {
                         sdbus::callAsync(st.sys, kGeoClue, kManagerPath, kManagerIface, "GetClient", nullptr,
                                          [&st](sd_bus_message *reply, const sd_bus_error *err) {
                                              if (err || !reply) return;
                                              const char *path = nullptr;
                                              if (sd_bus_message_read_basic(reply, 'o', &path) < 0 || !path) return;
                                              st.geoclueClient = path;

                                              // Listen for LocationUpdated
                                              const std::string rule = "type='signal',sender='org.freedesktop.GeoClue2',interface='org.freedesktop.GeoClue2.Client',member='LocationUpdated',path='" + st.geoclueClient + "'";
                                              sd_bus_add_match(st.sys, &st.geoclueClientSlot, rule.c_str(), onLocationSignal, &st);

                                              // Set DesktopId (gnome-datetime-panel is whitelisted in geoclue.conf)
                                              sd_bus_error perr = SD_BUS_ERROR_NULL;
                                              sd_bus_set_property(st.sys, kGeoClue, path, kClientIface, "DesktopId", &perr, "s", "gnome-datetime-panel");
                                              sd_bus_error_free(&perr);

                                              // Set accuracy level to 4 (City / Coarse)
                                              sd_bus_set_property(st.sys, kGeoClue, path, kClientIface, "RequestedAccuracyLevel", &perr, "u", 4);
                                              sd_bus_error_free(&perr);

                                              // Set distance threshold to 0
                                              sd_bus_set_property(st.sys, kGeoClue, path, kClientIface, "DistanceThreshold", &perr, "u", 0);
                                              sd_bus_error_free(&perr);

                                              // Start client
                                              sdbus::callAsync(st.sys, kGeoClue, path, kClientIface, "Start", nullptr,
                                                               [&st, p = std::string(path)](sd_bus_message *, const sd_bus_error *serr) {
                                                                   if (serr) return;
                                                                   // Read initial location property if already available
                                                                   sdbus::Var vLoc;
                                                                   if (sdbus::get(st.sys, kGeoClue, p.c_str(), kClientIface, "Location", vLoc) && !vLoc.s.empty()) {
                                                                       readLocationProperties(st, vLoc.s);
                                                                   }
                                                               });
                                          });
                     });
}

// ── Google / BeaconDB Geolocation Provider ──
#ifdef MYSHELL_HAVE_CURL
size_t writeCallback(void *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *str = static_cast<std::string *>(userdata);
    str->append(static_cast<char *>(ptr), size * nmemb);
    return size * nmemb;
}
#endif

#ifdef MYSHELL_HAVE_CURL
int geoProgress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool> *>(ud)->load() ? 1 : 0;  // the state is going: stop now
}
#endif

// The lookup's own thread: the HTTP request, its answer into st.geo* and nothing else of `st`
// (the bus thread reads and copies `status` meanwhile, and sd-bus is not thread safe). The bus
// thread joins it before `st` goes (~BusState), so `st` outlives it.
void geolocationRequest(BusState &st, std::vector<std::pair<std::string, int>> aps) {
    std::string jsonBody = "{\"considerIp\": true";
    if (!aps.empty()) {
        jsonBody += ", \"wifiAccessPoints\": [";
        for (size_t i = 0; i < aps.size(); ++i) {
            if (i > 0) jsonBody += ", ";
            jsonBody += "{\"macAddress\": \"" + aps[i].first + "\", \"signalStrength\": " + std::to_string(aps[i].second) + "}";
        }
        jsonBody += "]";
    }
    jsonBody += "}";

    const char *apiKey = std::getenv("GOOGLE_API_KEY");
    const bool hasKey = (apiKey && std::strlen(apiKey) > 0);
    const std::string url = hasKey ? ("https://www.googleapis.com/geolocation/v1/geolocate?key=" + std::string(apiKey))
                                   : "https://api.beacondb.net/v1/geolocate";
    const std::string at = stillwater::net::urlFor("location.lookup", url);

    std::string response;
#ifdef MYSHELL_HAVE_CURL
    CURL *curl = curl_easy_init();
    if (curl) {
        struct curl_slist *headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_URL, at.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jsonBody.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, geoProgress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &st.geoQuit);
        const stillwater::net::Via via(curl, "location.lookup");
        via.done(curl_easy_perform(curl));
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
    }
#endif

    double lat = 0.0, lng = 0.0, acc = 25000.0;
    bool ok = false;
    if (!response.empty()) {
        // Simple robust JSON field search without heavy parser
        auto latPos = response.find("\"lat\":");
        auto lngPos = response.find("\"lng\":");
        if (latPos != std::string::npos && lngPos != std::string::npos) {
            try {
                lat = std::stod(response.substr(latPos + 6));
                lng = std::stod(response.substr(lngPos + 6));
                auto accPos = response.find("\"accuracy\":");
                if (accPos != std::string::npos) {
                    acc = std::stod(response.substr(accPos + 11));
                }
                ok = true;
            } catch (...) {}
        }
    }
    st.geoOk = ok;
    st.geoWithKey = hasKey;
    st.geoAps = aps.size();
    st.geoLat = lat, st.geoLng = lng, st.geoAcc = acc;
    st.geoDone = true;  // seq_cst: the fields above are visible to whoever sees it
    if (st.wake >= 0) {
        const uint64_t one = 1;
        (void)!write(st.wake, &one, sizeof one);
    }
}

void queryGoogleGeolocation(BusState &st) {
    if (st.locationUpdating) return;
    st.locationUpdating = true;
    st.status.location.updating = true;

    // Collect Wi-Fi access points if available
    std::vector<std::pair<std::string, int>> apList;
    for (const auto &apPath : st.aps) {
        sdbus::Var vHw, vStrength;
        if (sdbus::get(st.sys, "org.freedesktop.NetworkManager", apPath.c_str(), "org.freedesktop.NetworkManager.AccessPoint", "HwAddress", vHw) && !vHw.s.empty() &&
            sdbus::get(st.sys, "org.freedesktop.NetworkManager", apPath.c_str(), "org.freedesktop.NetworkManager.AccessPoint", "Strength", vStrength)) {
            const int dBm = (static_cast<int>(vStrength.i) / 2) - 100;
            apList.emplace_back(vHw.s, dBm);
            if (apList.size() >= 10) break;
        }
    }

    // The last one has finished (its result taken, or locationUpdating would still be set).
    if (st.geoThread.joinable()) st.geoThread.join();
    st.geoThread = std::thread([&st, aps = std::move(apList)]() mutable {
        pthread_setname_np(pthread_self(), "ui_geolocate");
        geolocationRequest(st, std::move(aps));
    });
}

int onPortalCreateSession(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    if (!st->status.location.enabled) {
        return sd_bus_reply_method_errorf(m, "org.freedesktop.portal.Error.Denied", "Location services disabled");
    }

    std::string token;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key = nullptr;
            if (sd_bus_message_read_basic(m, 's', &key) >= 0 && key) {
                if (!std::strcmp(key, "session_handle_token")) {
                    const char *val = nullptr;
                    if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                        sd_bus_message_read_basic(m, 's', &val);
                        if (val) token = val;
                        sd_bus_message_exit_container(m);
                    }
                }
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }

    if (token.empty()) token = "loc_" + std::to_string(++sSessionSeq);

    const std::string sessionPath = std::string(kPortalPath) + "/session/myshell/" + token;
    if (std::find(st->locationPortalSessions.begin(), st->locationPortalSessions.end(), sessionPath) == st->locationPortalSessions.end()) {
        st->locationPortalSessions.push_back(sessionPath);
    }

    return sd_bus_reply_method_return(m, "o", sessionPath.c_str());
}

int onPortalStart(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    if (!st->status.location.enabled) {
        return sd_bus_reply_method_errorf(m, "org.freedesktop.portal.Error.Denied", "Location services disabled");
    }

    const char *sessHandle = nullptr, *parentWindow = nullptr;
    if (sd_bus_message_read(m, "os", &sessHandle, &parentWindow) < 0) return -EINVAL;

    std::string handleToken;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *key = nullptr;
            if (sd_bus_message_read_basic(m, 's', &key) >= 0 && key) {
                if (!std::strcmp(key, "handle_token")) {
                    const char *val = nullptr;
                    if (sd_bus_message_enter_container(m, 'v', "s") >= 0) {
                        sd_bus_message_read_basic(m, 's', &val);
                        if (val) handleToken = val;
                        sd_bus_message_exit_container(m);
                    }
                }
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }

    if (handleToken.empty()) handleToken = "req_" + std::to_string(++sSessionSeq);

    const std::string requestPath = std::string(kPortalPath) + "/request/myshell/" + handleToken;
    const std::string sessionPath = sessHandle ? sessHandle : "";

    if (!sessionPath.empty() && std::find(st->locationPortalSessions.begin(), st->locationPortalSessions.end(), sessionPath) == st->locationPortalSessions.end()) {
        st->locationPortalSessions.push_back(sessionPath);
    }

    // Reply with the request handle
    sd_bus_reply_method_return(m, "o", requestPath.c_str());

    // If we already have a valid fix, emit LocationUpdated immediately
    double lat = 0.0, lon = 0.0, acc = 0.0;
    bool hasFix = false;
    if (st->status.location.gps.enabled && st->status.location.gps.hasFix && st->status.location.gps.fix.valid) {
        lat = st->status.location.gps.fix.latitude;
        lon = st->status.location.gps.fix.longitude;
        acc = st->status.location.gps.fix.accuracyMeters;
        hasFix = true;
    } else if (st->status.location.coarseEnabled && st->status.location.google.valid) {
        lat = st->status.location.google.latitude;
        lon = st->status.location.google.longitude;
        acc = st->status.location.google.accuracyMeters;
        hasFix = true;
    } else if (st->status.location.coarseEnabled && st->status.location.geoclue.valid) {
        lat = st->status.location.geoclue.latitude;
        lon = st->status.location.geoclue.longitude;
        acc = st->status.location.geoclue.accuracyMeters;
        hasFix = true;
    }

    if (hasFix && st->user && !sessionPath.empty()) {
        emitPortalLocationUpdated(st->user, sessionPath, lat, lon, acc);
    } else if (st->status.location.coarseEnabled) {
        queryGoogleGeolocation(*st);
    }

    return 0;
}

int onPortalGetVersion(sd_bus *, const char *, const char *, const char *, sd_bus_message *reply, void *, sd_bus_error *) {
    return sd_bus_message_append(reply, "u", 1u);
}

static const sd_bus_vtable kLocationPortalVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("CreateSession", "a{sv}", "o", onPortalCreateSession, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Start", "osa{sv}", "o", onPortalStart, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("LocationUpdated", "oa{sv}", 0),
    SD_BUS_PROPERTY("version", "u", onPortalGetVersion, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

void probeGpsHardware(BusState &st) {
    auto &gps = st.status.location.gps;
    GnssDevice dev = detectGnssSysfs();
    if (dev.present) {
        gps.present = true;
        gps.device = dev.devNode;
        gps.driver = dev.driver;
        st.gnssDevNode = dev.devNode;
        return;
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists("/run/gpsd.sock", ec) || fs::exists("/var/run/gpsd.sock", ec)) {
        gps.present = true;
        gps.device = "gpsd";
        gps.driver = "gpsd";
        st.gnssDevNode.clear();
        return;
    }
    gps.present = false;
    gps.enabled = false;
    gps.hasFix = false;
    gps.device.clear();
    gps.driver.clear();
    st.gnssDevNode.clear();
}

void stopGpsReader(BusState &st) {
    st.gpsQuit = true;
    if (st.gpsThread.joinable()) st.gpsThread.join();
    st.gpsQuit = false;
    st.status.location.gps.hasFix = false;
    st.status.location.gps.fix = {};
}

void startGpsReader(BusState &st) {
    if (!st.status.location.enabled || !st.status.location.gps.present || !st.status.location.gps.enabled) return;
    if (st.gnssDevNode.empty()) return;
    if (st.gpsThread.joinable()) return;

    st.gpsQuit = false;
    {
        std::lock_guard<std::mutex> lk(st.gpsMu);
        st.gpsPending = st.status.location.gps;
    }
    const std::string devPath = st.gnssDevNode;
    st.gpsThread = std::thread([&st, devPath]() {
        pthread_setname_np(pthread_self(), "ui_gnss");
        int fd = ::open(devPath.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) return;

        std::string buf;
        char chunk[512];
        while (!st.gpsQuit.load()) {
            pollfd pfd{fd, POLLIN, 0};
            int pr = ::poll(&pfd, 1, 500);
            if (pr <= 0) continue;
            ssize_t n = ::read(fd, chunk, sizeof(chunk));
            if (n <= 0) continue;
            buf.append(chunk, static_cast<size_t>(n));
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                NmeaFixUpdate upd = parseNmeaSentence(line);
                if (!upd.valid) continue;
                {
                    std::lock_guard<std::mutex> lk(st.gpsMu);
                    if (upd.hasSatellites) st.gpsPending.satellites = upd.satellites;
                    if (upd.hasSatellitesVisible) st.gpsPending.satellitesVisible = upd.satellitesVisible;
                    if (upd.hasHdop) st.gpsPending.hdop = upd.hdop;
                    if (upd.hasAltitude) st.gpsPending.altitudeMeters = upd.altitudeMeters;
                    if (upd.hasSpeed) st.gpsPending.speedMps = upd.speedMps;
                    if (upd.hasPosition) {
                        st.gpsPending.hasFix = true;
                        const double acc = st.gpsPending.hdop > 0.0
                                               ? std::clamp(st.gpsPending.hdop * 5.0, 2.0, 100.0)
                                               : 10.0;
                        st.gpsPending.fix = {
                            .valid = true,
                            .latitude = upd.latitude,
                            .longitude = upd.longitude,
                            .accuracyMeters = acc,
                            .description = "GPS / GNSS",
                            .provider = "gps",
                            .timestampMs = monoMs(),
                        };
                    }
                }
                st.gpsDirty = true;
                if (st.wake >= 0) {
                    const uint64_t one = 1;
                    (void)!write(st.wake, &one, sizeof one);
                }
            }
        }
        ::close(fd);
    });
}

}  // namespace

void locationPortalMatches(BusState &st) {
    if (!st.user) return;
    if (!st.locationPortalSlot) {
        sd_bus_add_object_vtable(st.user, &st.locationPortalSlot, kPortalPath, kPortalIface, kLocationPortalVtable, &st);
    }
    if (!st.locationImplPortalSlot) {
        sd_bus_add_object_vtable(st.user, &st.locationImplPortalSlot, kPortalPath, kImplPortalIface, kLocationPortalVtable, &st);
    }
    sd_bus_request_name(st.user, kPortalDesktopName, 0);
}

void locationMatches(BusState &st) {
    probeGpsHardware(st);
    if (st.status.location.enabled && st.status.location.coarseEnabled) {
        initGeoClueClient(st);
        queryGoogleGeolocation(st);
    }
    if (st.status.location.enabled && st.status.location.gps.present && st.status.location.gps.enabled) {
        startGpsReader(st);
    }
}

void locationTakeResult(BusState &st) {
    st.locationUpdating = false;
    st.status.location.updating = false;
    st.dirty |= Loc;
    if (!st.status.location.enabled || !st.status.location.coarseEnabled) return;
    if (!st.geoOk) {
        st.status.location.error = "Could not resolve network location";
        return;
    }
    std::string desc = st.geoWithKey ? "Google Geolocation API" : "BeaconDB";
    if (st.geoAps) desc += " · " + std::to_string(st.geoAps) + " APs";
    else desc += " · IP";
    st.status.location.error.clear();
    st.status.location.google = {
        .valid = true,
        .latitude = st.geoLat,
        .longitude = st.geoLng,
        .accuracyMeters = st.geoAcc,
        .description = desc,
        .provider = "google",
        .timestampMs = monoMs()
    };
    broadcastPortalFix(st, st.geoLat, st.geoLng, st.geoAcc);
}

void gpsTakeResult(BusState &st) {
    GpsStatus next;
    {
        std::lock_guard<std::mutex> lk(st.gpsMu);
        next = st.gpsPending;
    }
    next.present = st.status.location.gps.present;
    next.enabled = st.status.location.gps.enabled;
    next.device = st.status.location.gps.device;
    next.driver = st.status.location.gps.driver;
    if (!st.status.location.enabled || !next.enabled) {
        next.hasFix = false;
        next.fix = {};
    }
    st.status.location.gps = next;
    st.dirty |= Loc;
    if (next.enabled && next.hasFix && next.fix.valid) {
        broadcastPortalFix(st, next.fix.latitude, next.fix.longitude, next.fix.accuracyMeters);
    }
}

void readLocation(BusState &st) {
    if (!st.status.location.enabled) return;
    probeGpsHardware(st);
    if (st.status.location.coarseEnabled) {
        initGeoClueClient(st);
        if (!st.geoclueClient.empty()) {
            sdbus::Var vLoc;
            if (sdbus::get(st.sys, kGeoClue, st.geoclueClient.c_str(), kClientIface, "Location", vLoc) && !vLoc.s.empty()) {
                readLocationProperties(st, vLoc.s);
            }
        }
    }
}

void locationCommand(BusState &st, const Command &c) {
    if (c.kind == Command::LocationEnable) {
        st.status.location.enabled = c.on;
        if (c.on) {
            probeGpsHardware(st);
            if (st.status.location.coarseEnabled) {
                initGeoClueClient(st);
                queryGoogleGeolocation(st);
            }
            if (st.status.location.gps.present && st.status.location.gps.enabled) {
                startGpsReader(st);
            }
        } else {
            if (!st.geoclueClient.empty()) {
                sdbus::callAsync(st.sys, kGeoClue, st.geoclueClient.c_str(), kClientIface, "Stop", nullptr, nullptr);
            }
            stopGpsReader(st);
            st.status.location.geoclue.valid = false;
            st.status.location.google.valid = false;
        }
        st.dirty |= Loc;
    } else if (c.kind == Command::LocationCoarseEnable) {
        st.status.location.coarseEnabled = c.on;
        if (c.on && st.status.location.enabled) {
            initGeoClueClient(st);
            queryGoogleGeolocation(st);
        } else {
            if (!st.geoclueClient.empty()) {
                sdbus::callAsync(st.sys, kGeoClue, st.geoclueClient.c_str(), kClientIface, "Stop", nullptr, nullptr);
            }
            st.status.location.geoclue.valid = false;
            st.status.location.google.valid = false;
        }
        st.dirty |= Loc;
    } else if (c.kind == Command::LocationFineEnable) {
        if (!st.status.location.gps.present) return;
        st.status.location.gps.enabled = c.on;
        if (c.on && st.status.location.enabled) {
            startGpsReader(st);
        } else {
            stopGpsReader(st);
        }
        st.dirty |= Loc;
    } else if (c.kind == Command::LocationRefresh) {
        if (!st.status.location.enabled) return;
        probeGpsHardware(st);
        if (st.status.location.coarseEnabled) {
            if (c.target.empty() || c.target == "geoclue") {
                if (!st.geoclueClient.empty()) {
                    sdbus::callAsync(st.sys, kGeoClue, st.geoclueClient.c_str(), kClientIface, "Start", nullptr,
                                     [&st](sd_bus_message *, const sd_bus_error *) {
                                         sdbus::Var vLoc;
                                         if (sdbus::get(st.sys, kGeoClue, st.geoclueClient.c_str(), kClientIface, "Location", vLoc) && !vLoc.s.empty()) {
                                             readLocationProperties(st, vLoc.s);
                                         }
                                     });
                } else {
                    initGeoClueClient(st);
                }
            }
            if (c.target.empty() || c.target == "google") {
                queryGoogleGeolocation(st);
            }
        }
        if (st.status.location.gps.present && st.status.location.gps.enabled) {
            startGpsReader(st);
        }
        st.dirty |= Loc;
    }
}

}  // namespace stillwater::svc
