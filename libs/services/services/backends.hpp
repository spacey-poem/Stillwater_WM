// The ui_service's threads, inside (services/ui_service.cpp runs them):
// the bus thread's state and each service's reader and actions.
#pragma once

#include "services/art_cache.hpp"
#include <atomic>
#include <memory>
#include <thread>

#include "services/ui_service.hpp"

#include <systemd/sd-bus.h>

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace stillwater::svc {

class UiService;
// calendar.cpp: the calendar thread (feeds fetched, events parsed).
void calendarMain(UiService &svc, const std::atomic<bool> &quit, int wake);

// What needs reading again (signals mark it, the loop reads and clears).
enum Dirty : unsigned {
    Power = 1,
    Net = 2,
    Bt = 4,
    Players = 8,
    Ts = 16,
    Loc = 32,
    All = 63,
    ApSignal = 64,  // only the link's access point's Strength (one call)
    WifiScan = 128, // the network list (while listing)
};

struct SavedWifi {
    std::string path, id;
    NetIpConfig config;
};

struct SavedWired {
    std::string path, id, interface;
    NetIpConfig config;
};

struct SavedVpn {
    std::string path, id, uuid, serviceType;
    NetIpConfig config;
};

struct MprisPlayer {
    std::string unique;  // its connection (":1.42"): signals come from it
    Player p;
    bool fresh = true;   // identity and pid not read yet
    bool tracks = false; // it has a TrackList (HasTrackList)
};

// The bus thread's state: the connections, what signals marked, and what
// the readers keep between reads.
struct BusState {
    sd_bus *sys = nullptr, *user = nullptr;
    unsigned dirty = All;
    Status status;  // the thread's working copy (published part by part)

    // NetworkManager
    std::string wifiDevice;           // the Wi-Fi device's path
    std::string activeAp, apMatched;  // the link's AP, and the AP apSlot's rule is for
    sd_bus_slot *apSlot = nullptr, *playerApplySlot = nullptr;
    std::vector<std::string> aps;     // the Wi-Fi device's AccessPoints
    bool listing = false;
    uint64_t listUntil = 0;           // listing stops by itself then
    bool scanRequested = false;
    std::map<std::string, SavedWifi> saved;  // by SSID
    std::vector<SavedWired> savedWired;
    std::vector<SavedVpn> savedVpns;
    bool savedValid = false;
    std::string lastConnecting;       // the SSID last seen (or asked to be) connecting
    std::string failedSsid, failedReason;
    uint64_t failedUntil = 0;
    // Internet checks (sys_network.cpp): NetworkManager's when it has a check URI and it is on,
    // else our own probe on a thread of its own.
    bool concheckNm = false;          // NetworkManager checks
    bool concheckOff = false;         // it could, but the person turned checks off: no probe either
    uint64_t concheckAt = 0;          // the next check (0: none, no link)
    std::string linkKey;              // the links last read: a change checks again soon
    int probed = 0;                   // our probe's verdict: 0 not yet, 1 none, 4 full
    std::atomic<int> probeResult{0};  // set by the probe thread, taken by expire()
    std::atomic<bool> probing{false};
    std::thread prober;
    int wake = -1;                    // the loop's wake fd (the probe pokes it when done)

    // BlueZ
    std::string adapter;
    std::map<std::string, std::string> btPending;  // path -> "connecting" | "disconnecting" | "pairing"
    std::map<std::string, std::pair<std::string, uint64_t>> btErrors;  // path -> (reason, until)
    sd_bus_slot *btAgentSlot = nullptr;
    sd_bus_message *btAgentMsg = nullptr;
    bool btScanning = false;
    uint64_t btScanUntil = 0;

    // GeoClue2 and Google Geolocation
    std::string geoclueClient;
    sd_bus_slot *geoclueAgentSlot = nullptr;
    sd_bus_slot *geoclueClientSlot = nullptr;
    bool locationUpdating = false;
    // The network geolocation request runs on a thread of its own: it touches only these
    // (geo* written before geoDone, read by the bus thread after it), never `status` or a bus.
    std::thread geoThread;
    std::atomic<bool> geoQuit{false};  // the state is going: stop the request
    std::atomic<bool> geoDone{false};  // a result is waiting: taken by expire()
    bool geoOk = false, geoWithKey = false;
    size_t geoAps = 0;
    double geoLat = 0, geoLng = 0, geoAcc = 0;

    // Location portal
    sd_bus_slot *locationPortalSlot = nullptr;
    sd_bus_slot *locationImplPortalSlot = nullptr;
    std::vector<std::string> locationPortalSessions;

    // GPS / GNSS fine positioning
    std::string gnssDevNode;
    std::thread gpsThread;
    std::atomic<bool> gpsQuit{false};
    std::atomic<bool> gpsDirty{false};
    std::mutex gpsMu;
    GpsStatus gpsPending;

    // the battery without UPower (sysfs, re-read every 30 s)
    bool powerFallback = false;
    uint64_t powerReadAt = 0;
    // the charge limit
    uint64_t chargeRequestAt = 0;
    int inotify = -1;
    int wdCharge = -1, wdChargeRequest = -1, wdTailscale = -1;
    std::vector<int> children;  // `tailscale up/down` not reaped yet

    // MPRIS, by bus name
    std::map<std::string, MprisPlayer> players;
    std::set<std::string> playersDirty;
    std::unique_ptr<ArtCache> art;  // http(s) album art, as files
    std::atomic<bool> artReady{false};  // a download landed (set by the art thread)
    std::string lastActive;
    bool audioFocus = false;
    bool mprisDiscovering = false;

    // The next time something expires (a failure shown, a pending
    // confirmation, the list): the loop wakes then.
    uint64_t deadline() const;
    void expire(uint64_t now);  // marks what expired dirty

    ~BusState();
};

// system bus readers: matches added once per connection, reads, actions
void powerMatches(BusState &st);
void readPower(BusState &st);
void readChargeLimit(BusState &st);
void powerCommand(BusState &st, const Command &c);

void networkMatches(BusState &st);
void readNetwork(BusState &st);
void readNetworkList(BusState &st);  // the list alone (a scan finished)
void readApSignal(BusState &st);
void networkCommand(BusState &st, const Command &c);
void networkCheck(BusState &st);  // ask again whether the internet answers (concheckAt came)

void bluetoothMatches(BusState &st);
void readBluetooth(BusState &st);
void bluetoothCommand(BusState &st, const Command &c);

void locationMatches(BusState &st);
void locationPortalMatches(BusState &st);
void readLocation(BusState &st);
void locationTakeResult(BusState &st);  // on the bus thread: a finished network lookup into the status
void gpsTakeResult(BusState &st);       // on the bus thread: a GPS/NMEA update into the status
void locationCommand(BusState &st, const Command &c);

// session bus
void mprisMatches(BusState &st);
void mprisDiscover(BusState &st);
void readMedia(BusState &st);
void mprisCommand(BusState &st, const Command &c);

// tailscaled (its local API) and the inotify watches
void readTailscale(BusState &st);
void tailscaleCommand(BusState &st, const Command &c);
void watchFiles(BusState &st);
void readInotify(BusState &st);

// The audio thread (PulseAudio's mainloop); returns when svc.quitting().
void runAudio(UiService &svc, void *mainloop);
void *audioLoopNew();
void audioLoopWake(void *mainloop);
void audioLoopFree(void *mainloop);

}  // namespace stillwater::svc
