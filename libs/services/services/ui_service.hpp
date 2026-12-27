// The shell's system state, read by the plugin itself (no telemetry-service
// in between), and the actions on it. Two threads:
//
//   bus     the system D-Bus (sd-bus):
//             UPower                 battery, power figures, on battery
//             power-profiles-daemon  the power mode (UPower's name, else net.hadess)
//             NetworkManager         Wi-Fi radio, link, the network list while
//                                    asked for, connecting / failed; wired links
//             BlueZ                  adapter, devices (battery, link, pending, errors)
//           the session D-Bus: MPRIS players (the media cards)
//           files: the charge limit's state (/run/myshell-charge-limit, inotify)
//           tailscaled's local API (its socket; state, peers)
//   audio   PulseAudio's API (pipewire-pulse): output and input volume and
//           mute, the device lists, per-app streams
//
// Each listens (match rules narrowed by path and arg0, so the bus daemon
// drops what isn't read; PulseAudio subscriptions), re-reads only what
// spoke, and publishes its part of one Status under a mutex, then writes an
// eventfd. The plugin watches that (Host::fdWatch): the compositor thread
// wakes only when something changed and never waits on a service.
//
// Actions (send()) are queued to the thread that owns them and done there,
// asynchronously where a service may take long (a Bluetooth connect).
//
// The threads live as long as the object: stop() (or the destructor) wakes
// and joins them, so unload() never leaves one running. Every reload starts
// new ones, which read everything afresh.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct Battery {
    bool present = false;   // a battery at all (UPower's DisplayDevice)
    int percent = 0;
    bool charging = false;  // State 1
    bool plugged = false;   // !OnBattery (charging, full, or held by a limit)
    bool full = false;      // State 4
    double watts = 0;       // EnergyRate: drawn on battery, taken while charging (0.1 W)
    double capacityWh = 0;  // EnergyFull
    int64_t toEmpty = 0, toFull = 0;  // UPower's estimates, s (whole minutes; 0 none)
    std::string profile;    // "power-saver" | "balanced" | "performance" | "" (no daemon)
    std::string profileDegraded;
    int profileHolds = 0;
    std::string profileHoldReason;
    // The MyShell repo's system/charge-limit (power/power.cpp's reading).
    bool limitAvailable = false;
    bool limitHolding = false;     // the EC idles: kept in the band
    int limitLower = 75, limitUpper = 80;
    bool fullOnce = false;         // "charge to 100 % once" asked for
    bool fullOnceReached = false;
    // org.myshell.FanControl (processor power & boost limits)
    bool fanAvailable = false;
    bool pstateAvailable = false;
    bool clampBursts = false;
    bool turboEnabled = true;
    int pl1Max = 25;
    int pl1Default = 15;
    int pl2Default = 51;
    int maxPerfPct = 100;
    double limitPowerSaver = 0;    // <= 0: no custom cap
    double limitBalanced = 0;
    double limitPerformance = 0;
    bool operator==(const Battery &) const = default;
};

struct NetIpConfig {
    std::string ipv4Method = "auto";  // "auto" | "manual" | "disabled"
    std::string ipv4Address;
    int ipv4Prefix = 24;
    std::string ipv4Gateway;
    bool dnsAuto = true;
    std::string dnsServers;           // comma-separated IPv4 addresses
    std::string dnsSearch;            // comma-separated search domains
    bool autoConnect = true;
    // Active runtime info (populated when connected)
    std::string activeIpv4;
    std::string activeGateway;
    std::string activeDns;
    bool operator==(const NetIpConfig &) const = default;
};

struct WifiNetwork {
    std::string ssid;
    std::string ap;        // the strongest access point's path (connects go to it)
    std::string connPath;  // saved Settings.Connection path when known
    int strength = 0;      // 0..100
    int frequency = 0;     // MHz
    bool secure = false;
    bool known = false;    // a saved connection has this SSID
    bool active = false;
    NetIpConfig config;
    bool operator==(const WifiNetwork &) const = default;
};

struct SavedWifiNetwork {
    std::string ssid;
    std::string name;      // connection.id
    std::string connPath;  // Settings.Connection path
    bool inRange = false;
    bool active = false;
    NetIpConfig config;
    bool operator==(const SavedWifiNetwork &) const = default;
};

struct WiredDevice {
    std::string devicePath;
    std::string interface;
    std::string connPath;  // active or matching 802-3-ethernet connection path
    std::string connName;
    bool connected = false;
    bool carrier = false;
    bool usbTethered = false;
    int speedMbps = 0;
    NetIpConfig config;
    bool operator==(const WiredDevice &) const = default;
};

struct VpnConnection {
    std::string id;
    std::string uuid;
    std::string connPath;
    std::string activePath;
    std::string serviceType;
    bool active = false;
    bool connecting = false;
    NetIpConfig config;
    bool operator==(const VpnConnection &) const = default;
};

struct Network {
    bool present = false;   // NetworkManager answers
    bool wifiEnabled = false;
    bool wifiConnected = false;
    int strength = 0;       // 0..100 in steps of 10, the active access point's
    std::string ssid;
    int frequency = 0;      // MHz
    int bitrate = 0;        // Mb/s
    bool portal = false;    // Connectivity 2: sign-in needed
    bool connecting = false;  // a Wi-Fi device between prepare and activated
    std::string connectingSsid;
    std::string failedSsid, failedReason;  // the last attempt that failed (for 6 s)
    bool wired = false;     // an ethernet device activated
    std::string wiredName, wiredInterface;
    bool usbTethered = false;
    // The default route goes over the wired link (PrimaryConnectionType ethernet, or wired with
    // no Wi-Fi link): the bar shows the wired link, not Wi-Fi.
    bool wiredPrimary = false;
    // Whether the internet answers, over the default route: NetworkManager's Connectivity
    // (its own check, re-asked every minute while a link is up) or, where NetworkManager has
    // no check URI, our own probe. 0 unknown (not checked, or the check is turned off),
    // 1 none, 2 portal, 3 limited (a link, no internet), 4 full.
    int internet = 0;
    int wiredInternet = 0;  // the same for the wired link alone (its Ip4Connectivity); 0 unknown
    // While asked for (Command::WifiList): the networks in range, the
    // active one first, then saved ones, then by signal.
    bool listing = false;
    bool scanning = false;
    std::vector<WifiNetwork> networks;
    std::vector<SavedWifiNetwork> savedNetworks;
    std::vector<WiredDevice> wiredDevices;
    std::vector<VpnConnection> vpns;
    bool operator==(const Network &) const = default;
};

struct BtDevice {
    std::string path;       // its object (commands take it)
    std::string address, name, icon;  // icon: BlueZ's freedesktop name
    bool paired = false, connected = false;
    int battery = -1;       // Battery1 Percentage, -1 none
    std::string state;      // "connecting" | "disconnecting" | "pairing" | ""
    std::string error;      // the last attempt's failure (for 8 s)
    bool operator==(const BtDevice &) const = default;
};

struct BtPairingRequest {
    std::string path;       // device object path
    std::string name;       // friendly name or address
    std::string kind;       // "confirm" | "authorize" | "pin" | "passkey" | "display"
    std::string code;       // PIN / passkey code to display
    bool active = false;
    bool operator==(const BtPairingRequest &) const = default;
};

struct Bluetooth {
    bool available = false;  // an org.bluez.Adapter1
    bool powered = false;
    bool discovering = false;
    bool discoverable = false;
    std::string adapterName;
    int connected = 0;       // devices with Connected
    std::vector<BtDevice> devices;  // paired or connected (or pending)
    BtPairingRequest pairingRequest;
    bool operator==(const Bluetooth &) const = default;
};

struct Player {
    std::string bus;        // "org.mpris.MediaPlayer2.chromium.instance624502"
    std::string instance;   // "chromium.instance624502" (commands take bus)
    std::string name;       // "chromium"
    std::string identity;   // the player's Identity ("Chromium")
    uint32_t pid = 0;
    std::string status;     // "Playing" | "Paused" | "Stopped"
    std::string title, artist, album, artUrl, trackId;
    int64_t lengthUs = 0;
    int64_t positionUs = 0;     // at positionStamp
    uint64_t positionStamp = 0; // CLOCK_MONOTONIC ms when positionUs was read
    double rate = 1;
    bool canPlay = false, canPause = false, canNext = false, canPrevious = false, canSeek = false;
    // What plays after the current track, from its TrackList (players that have one; at most 6).
    struct Next {
        std::string id, title, artist, artUrl;  // id: the track's object path (for GoTo)
        bool operator==(const Next &) const = default;
    };
    std::vector<Next> upNext;
    bool playing() const { return status == "Playing"; }
    // Carried forward to `nowMs` (CLOCK_MONOTONIC) while playing.
    int64_t positionAt(uint64_t nowMs) const;
    bool operator==(const Player &) const = default;
};

struct Media {
    std::vector<Player> players;
    std::string active;     // bus of the one to show: the last to start playing
    bool operator==(const Media &) const = default;
};

struct AudioDevice {
    std::string name, description;
    std::string kind;       // "speaker" | "laptop" | "headphones" | "hdmi" | "mic"
    bool bluetooth = false;
    int volume = 0;
    bool muted = false;
    bool isDefault = false;
    bool operator==(const AudioDevice &) const = default;
};

struct AudioStream {
    uint32_t index = 0;     // commands take it
    std::string app, title, icon;
    uint32_t pid = 0;
    uint32_t node = 0;      // PipeWire's number for it, 0: not known
    int channels = 0;
    std::string scope;      // the app-*.scope its process runs in (launcher::appScopeOf): one app's streams share it
    int volume = 0;
    bool muted = false, corked = false;
    bool operator==(const AudioStream &) const = default;
};

struct Audio {
    bool present = false;   // a PulseAudio server (pipewire-pulse) answers
    int outVolume = 0;      // the default sink, 0..100 (can exceed 100)
    bool outMuted = true;
    std::string outName, outKind = "speaker";
    bool outBluetooth = false;
    bool hasInput = false;
    int inVolume = 0;
    bool inMuted = true;
    std::string inName;
    std::vector<AudioDevice> sinks, sources;  // sources without monitors
    std::vector<AudioStream> streams;         // what apps play
    bool operator==(const Audio &) const = default;
};

struct TailscalePeer {
    std::string name;       // HostName (or DNSName short name)
    std::string ip;         // primary Tailscale IP (IPv4 preferred)
    std::string os;         // "linux", "android", "ios", ...
    bool online = false;
    bool exitNode = false;
    std::string lastSeen;   // ISO timestamp when offline
    bool operator==(const TailscalePeer &) const = default;
};

struct Tailscale {
    bool available = false;  // tailscaled's socket is there
    std::string state;       // BackendState: "Running" | "Stopped" | "NeedsLogin" | ...
    std::string self;        // this machine's HostName
    std::string selfIp;      // this machine's primary Tailscale IP
    std::string selfOs;      // this machine's OS
    std::string tailnet;     // CurrentTailnet.Name
    int peersOnline = 0;
    std::vector<TailscalePeer> peers;
    bool operator==(const Tailscale &) const = default;
};

// A calendar event (calendar.cpp): the enabled feeds' union, by start.
struct CalEvent {
    int feed = 0;
    std::string calendar, color, summary;  // color: the feed's "#rrggbb"
    int64_t startMs = 0, endMs = 0;        // epoch ms
    bool allDay = false;
    bool operator==(const CalEvent &) const = default;
};
struct Agenda {
    std::vector<CalEvent> events;
    bool operator==(const Agenda &) const = default;
};

struct LocationFix {
    bool valid = false;
    double latitude = 0.0;
    double longitude = 0.0;
    double accuracyMeters = 0.0;
    std::string description;       // e.g. "Kalyan, Maharashtra, India" or "City level"
    std::string provider;          // "geoclue" | "google"
    uint64_t timestampMs = 0;
    bool operator==(const LocationFix &) const = default;
};

struct GpsStatus {
    bool present = false;          // true when a GPS/GNSS radio is detected
    bool enabled = false;          // user toggle for fine positioning
    bool hasFix = false;           // true when 2D/3D satellite fix is acquired
    int satellites = 0;            // satellites in use
    int satellitesVisible = 0;     // satellites in view
    double hdop = 0.0;             // horizontal dilution of precision
    double altitudeMeters = 0.0;   // altitude MSL in meters
    double speedMps = 0.0;         // ground speed in m/s
    std::string device;            // e.g. "/dev/gnss0" or "ModemManager"
    std::string driver;            // e.g. "NMEA", "UBX", "ModemManager"
    LocationFix fix;               // fine fix coordinates & accuracy
    bool operator==(const GpsStatus &) const = default;
};

struct LocationStatus {
    bool enabled = true;
    bool coarseEnabled = true;
    bool updating = false;
    LocationFix geoclue;
    LocationFix google;
    GpsStatus gps;
    std::string error;
    bool operator==(const LocationStatus &) const = default;
};

struct Status {
    bool bus = false;      // the system bus is up
    bool session = false;  // the session bus is up (MPRIS)
    Battery battery;
    Network network;
    Bluetooth bluetooth;
    Media media;
    Audio audio;
    Tailscale tailscale;
    Agenda agenda;
    LocationStatus location;
    std::string playerNotice;
    uint64_t playerNoticeSeq = 0;
    std::string fanError;
    uint64_t fanErrorSeq = 0;
    std::string netError;
    uint64_t netErrorSeq = 0;
    bool operator==(const Status &) const = default;
};

// An action. `target`: the SSID, device path, player bus, stream index or
// device name it's for; `value`: a level or position; `on` a switch.
struct Command {
    enum Kind {
        WifiEnable,       // on
        WifiList,         // on: list networks (and scan); off: stop
        WifiConnect,      // target SSID, text a password (empty: saved or open)
        WifiDisconnect,
        WifiForget,       // target connection path
        NetSaveConfig,    // target connection path, text serialized NetIpConfig
        WiredConnect,     // target device path, text connection path (optional), on: connect/disconnect
        VpnToggle,        // target connection path, text active path (when disconnecting), on: connect/disconnect
        BtPower,          // on
        BtConnect,        // target device path
        BtDisconnect,     // target device path
        BtPair,           // target device path
        BtPairAccept,     // target device path, text
        BtPairReject,     // target device path
        BtForget,         // target device path
        BtScan,           // on: start/stop discovery
        PowerProfile,     // text
        ChargeFullOnce,   // on
        FanProfileLimit,  // target profile, value watts (<= 0 resets)
        FanClampBursts,   // on
        FanTurbo,         // on
        FanMaxPerfPct,    // value 30..100
        MediaPlayPause,   // target player bus
        MediaNext,
        MediaPrevious,
        MediaSeek,        // target, value: seconds from the start
        MediaGoTo,        // target, text: a track id from its upNext (TrackList.GoTo)
        OutVolume,        // value 0..100
        OutMute,          // on
        InVolume,
        InMute,
        StreamVolume,     // target index, value
        StreamMute,       // target index, on
        DefaultSink,      // target name
        DefaultSource,    // target name
        TailscaleUp,      // on (runs `tailscale up` / `down`)
        PlayerApply,      // notifies org.myshell.Player ApplySettings
        LocationEnable,       // on
        LocationCoarseEnable, // on
        LocationFineEnable,   // on
        LocationRefresh,      // target: "" (all) | "geoclue" | "google" | "gps"
    } kind;
    std::string target, text;
    double value = 0;
    bool on = false;
};

class UiService {
public:
    UiService() = default;
    ~UiService() { stop(); }
    UiService(const UiService &) = delete;
    UiService &operator=(const UiService &) = delete;

    // Starts the threads; false if it couldn't (no eventfd). fd() is then
    // the handoff: readable when take() has something new.
    bool start();
    void stop();
    // Before start(): what was last known (a version before this one read it), in the place of
    // "nothing there" until each part's first reading. Otherwise the audio thread's first news
    // would come with an empty battery, network and so on.
    void seed(const Status &last) { std::lock_guard lock(mu_); shared_ = last; }
    int fd() const { return notify_; }

    // On the compositor thread, when fd() is readable: drains it and copies
    // the latest snapshot; false if it hasn't changed since the last take.
    bool take(Status &out);
    // The latest snapshot (the command, tests).
    Status peek();
    // Queues an action to the thread that owns it.
    void send(Command c);

    // For the threads (services/*.cpp): a part of the snapshot replaced
    // (published if it differs), and the commands queued for them.
    template <class T>
    void publish(T Status::*part, const T &value) {
        {
            std::lock_guard lock(mu_);
            if (shared_.*part == value) return;
            shared_.*part = value;
            ++version_;
        }
        poke();
    }
    std::vector<Command> takeCommands(bool audio);
    bool quitting() const { return quit_.load(); }
    // Whose session bus MPRIS (and the rest of the session-bus parts) read: a connection to the
    // person on screen's (the switch helper's USERBUS; this takes it), or -1 for this process's
    // own. The bus thread drops the bus it has and connects again.
    void setUserBus(int fd);
    // Audio focus: when enabled (by the compositor plugin), a newly playing
    // MPRIS player pauses the other playing players if PlayerManager.conf allows.
    void setAudioFocus(bool on) { audioFocus_.store(on); }
    bool audioFocus() const { return audioFocus_.load(); }
    // For the bus thread: the connection to use now (-1: its own bus) and its generation; it
    // takes the fd (closed by its sd_bus), so a second take of the same generation gets -2.
    int takeUserBus(uint64_t &gen);
    uint64_t userBusGen() const { return userBusGen_.load(); }
    // The person's connection broke (their bus restarted, the socket closed): the bus thread
    // says so and waits; the compositor thread takes the flag and hands a new one.
    void userBusLost() { userBusLost_ = true; poke(); }
    bool takeUserBusLost() { return userBusLost_.exchange(false); }
    int busWake() const { return busWake_; }

private:
    void poke();

    std::thread busThread_, audioThread_, calThread_;
    std::mutex mu_;
    Status shared_;
    uint64_t version_ = 0, taken_ = 0;
    std::mutex cmdMu_;
    std::vector<Command> busCmds_, audioCmds_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> audioFocus_{false};
    std::mutex userBusMu_;
    int userBusFd_ = -1;  // pending: not yet taken by the bus thread
    bool userBusOwn_ = true;
    std::atomic<uint64_t> userBusGen_{0};
    std::atomic<bool> userBusLost_{false};
    int notify_ = -1;    // threads -> compositor: something new
    int busWake_ = -1;   // compositor -> bus thread: a command, or stop
    int calWake_ = -1;   // ...and to the calendar thread: stop
    void *audioLoop_ = nullptr;  // the audio thread's pa_mainloop (woken for commands, stop)
};

// A dump of a snapshot: one line (short) or everything (the command, the log).
std::string describe(const Status &s);
std::string dump(const Status &s);
// "WifiEnable" -> the kind; false if no such.
bool commandKind(const std::string &name, Command::Kind &out);
// CLOCK_MONOTONIC in ms.
uint64_t monoMs();

// Network IP/DNS configuration serialization, parsing, and validation.
std::string serializeNetConfig(const NetIpConfig &cfg, const std::string &devicePath = {});
bool parseNetConfig(const std::string &text, NetIpConfig &cfg, std::string *devicePath = nullptr);
bool validateNetIpConfig(const NetIpConfig &cfg, std::string &errorOut);

}  // namespace stillwater::svc
