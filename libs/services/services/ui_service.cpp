#include "services/ui_service.hpp"
#include "services/backends.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <poll.h>
#include <pthread.h>
#include <sstream>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

namespace stillwater::svc {

uint64_t monoMs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec) / 1000000;
}

// ---- BusState ---------------------------------------------------------------

BusState::~BusState() {
    // The connections first: their pending calls' callbacks point here.
    sd_bus_slot_unref(apSlot);
    sd_bus_slot_unref(playerApplySlot);
    sd_bus_slot_unref(btAgentSlot);
    sd_bus_slot_unref(geoclueAgentSlot);
    sd_bus_slot_unref(geoclueClientSlot);
    sd_bus_slot_unref(locationPortalSlot);
    sd_bus_slot_unref(locationImplPortalSlot);
    if (btAgentMsg) sd_bus_message_unref(btAgentMsg);
    if (sys) sd_bus_flush_close_unref(sys);
    if (user) sd_bus_flush_close_unref(user);
    if (inotify >= 0) close(inotify);
    if (prober.joinable()) prober.join();  // a probe gives up within 3 s
    geoQuit = true;                          // the lookup's transfer stops at its next progress call
    if (geoThread.joinable()) geoThread.join();
    gpsQuit = true;
    if (gpsThread.joinable()) gpsThread.join();
}

uint64_t BusState::deadline() const {
    uint64_t d = UINT64_MAX;
    if (failedUntil) d = std::min(d, failedUntil);
    for (auto &[path, e] : btErrors) d = std::min(d, e.second);
    if (btScanning && btScanUntil) d = std::min(d, btScanUntil);
    if (chargeRequestAt) d = std::min(d, chargeRequestAt + 5000);
    if (listing) d = std::min(d, listUntil);
    if (powerFallback) d = std::min(d, powerReadAt + 30000);
    if (concheckAt) d = std::min(d, concheckAt);
    return d;
}

void BusState::expire(uint64_t now) {
    if (failedUntil && now >= failedUntil) {
        failedUntil = 0;
        dirty |= Net;
    }
    if (std::erase_if(btErrors, [&](auto &kv) { return now >= kv.second.second; })) dirty |= Bt;
    if (btScanning && now >= btScanUntil) {
        bluetoothCommand(*this, {Command::BtScan, {}, {}, 0, false});
        dirty |= Bt;
    }
    if (chargeRequestAt && now >= chargeRequestAt + 5000) {
        chargeRequestAt = 0;
        readChargeLimit(*this);
    }
    if (listing && now >= listUntil) {
        listing = false;
        dirty |= Net;
    }
    if (powerFallback && now >= powerReadAt + 30000) dirty |= Power;
    if (geoDone.exchange(false)) locationTakeResult(*this);
    if (gpsDirty.exchange(false)) gpsTakeResult(*this);
    if (const int r = probeResult.exchange(0)) {
        probed = r;
        dirty |= Net;
    }
    if (concheckAt && now >= concheckAt) {
        concheckAt = now + 60000;
        networkCheck(*this);
    }
}

namespace {

constexpr const char *kSystemNames[] = {"org.freedesktop.UPower", "org.freedesktop.UPower.PowerProfiles", "net.hadess.PowerProfiles",
                                        "org.myshell.FanControl", "org.freedesktop.NetworkManager", "org.bluez",
                                        "org.freedesktop.GeoClue2"};

// A system service (re)appearing or going: read it again.
int onOwner(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *name = nullptr;
    if (sd_bus_message_read_basic(msg, 's', &name) < 0 || !name) return 0;
    if (!std::strncmp(name, "org.freedesktop.UPower", 22) || !std::strcmp(name, "net.hadess.PowerProfiles") ||
        !std::strcmp(name, "org.myshell.FanControl")) st->dirty |= Power;
    else if (!std::strcmp(name, "org.freedesktop.NetworkManager")) st->dirty |= Net;
    else if (!std::strcmp(name, "org.bluez")) st->dirty |= Bt;
    else if (!std::strcmp(name, "org.freedesktop.GeoClue2")) st->dirty |= Loc;
    return 0;
}

int busTimeoutMs(sd_bus *bus, uint64_t nowUs) {
    uint64_t usec = UINT64_MAX;
    if (!bus || sd_bus_get_timeout(bus, &usec) < 0 || usec == UINT64_MAX) return -1;
    return usec <= nowUs ? 0 : int(std::min<uint64_t>((usec - nowUs + 999) / 1000, 60000));
}

// Waits on the wake fd, both buses and the inotify fd, up to `ms` (-1:
// the buses' own timeouts, the state's deadline, else forever). Returns
// whether the inotify fd is readable.
bool wait(BusState &st, int wake, int ms) {
    pollfd p[4] = {{wake, POLLIN, 0}, {-1, 0, 0}, {-1, 0, 0}, {st.inotify, POLLIN, 0}};
    if (st.sys) p[1] = {sd_bus_get_fd(st.sys), short(sd_bus_get_events(st.sys)), 0};
    if (st.user) p[2] = {sd_bus_get_fd(st.user), short(sd_bus_get_events(st.user)), 0};
    if (ms < 0) {
        const uint64_t nowMs = monoMs();
        auto shortest = [&](int t) {
            if (t >= 0 && (ms < 0 || t < ms)) ms = t;
        };
        shortest(busTimeoutMs(st.sys, nowMs * 1000));
        shortest(busTimeoutMs(st.user, nowMs * 1000));
        if (const uint64_t d = st.deadline(); d != UINT64_MAX) shortest(d <= nowMs ? 0 : int(std::min<uint64_t>(d - nowMs, 60000)));
    }
    while (poll(p, 4, ms) < 0 && errno == EINTR) {}
    if (p[0].revents & POLLIN) {
        uint64_t n;
        while (read(wake, &n, sizeof n) > 0) {}
    }
    return st.inotify >= 0 && (p[3].revents & POLLIN);
}

void publishAll(UiService &svc, const BusState &st) {
    svc.publish(&Status::bus, st.status.bus);
    svc.publish(&Status::session, st.status.session);
    svc.publish(&Status::battery, st.status.battery);
    svc.publish(&Status::network, st.status.network);
    svc.publish(&Status::bluetooth, st.status.bluetooth);
    svc.publish(&Status::media, st.status.media);
    svc.publish(&Status::tailscale, st.status.tailscale);
    svc.publish(&Status::location, st.status.location);
    svc.publish(&Status::playerNotice, st.status.playerNotice);
    svc.publish(&Status::playerNoticeSeq, st.status.playerNoticeSeq);
    svc.publish(&Status::fanError, st.status.fanError);
    svc.publish(&Status::fanErrorSeq, st.status.fanErrorSeq);
    svc.publish(&Status::netError, st.status.netError);
    svc.publish(&Status::netErrorSeq, st.status.netErrorSeq);
}

int onPlayerApply(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    st->playerApplySlot = sd_bus_slot_unref(st->playerApplySlot);
    if (sd_bus_message_is_method_error(m, nullptr)) {
        const sd_bus_error *err = sd_bus_message_get_error(m);
        const bool absent = err && err->name &&
            (!std::strcmp(err->name, "org.freedesktop.DBus.Error.ServiceUnknown") ||
             !std::strcmp(err->name, "org.freedesktop.DBus.Error.NameHasNoOwner"));
        st->status.playerNotice = absent
            ? "Saved. The next video plays this way."
            : "Saved. The player didn't answer; the next video plays this way.";
        ++st->status.playerNoticeSeq;
        return 0;
    }
    std::vector<std::string> later;
    if (sd_bus_message_enter_container(m, 'a', "s") >= 0) {
        const char *label = nullptr;
        while (sd_bus_message_read_basic(m, 's', &label) > 0 && label) later.emplace_back(label);
        sd_bus_message_exit_container(m);
    }
    if (later.empty()) {
        st->status.playerNotice = "Saved and active; applied to any playing video.";
    } else {
        std::string joined;
        for (size_t i = 0; i < later.size(); ++i) {
            if (i > 0) joined += ", ";
            joined += later[i];
        }
        st->status.playerNotice = "Saved. " + joined + (later.size() == 1 ? " takes" : " take") + " effect from the next video; the rest applied now.";
    }
    ++st->status.playerNoticeSeq;
    return 0;
}

void command(BusState &st, const Command &c) {
    switch (c.kind) {
    case Command::WifiEnable:
    case Command::WifiList:
    case Command::WifiConnect:
    case Command::WifiDisconnect:
    case Command::WifiForget:
    case Command::NetSaveConfig:
    case Command::WiredConnect:
    case Command::VpnToggle:
        if (st.sys) networkCommand(st, c);
        break;
    case Command::BtPower:
    case Command::BtConnect:
    case Command::BtDisconnect:
    case Command::BtPair:
    case Command::BtPairAccept:
    case Command::BtPairReject:
    case Command::BtForget:
    case Command::BtScan:
        if (st.sys) bluetoothCommand(st, c);
        break;
    case Command::PowerProfile:
    case Command::ChargeFullOnce:
    case Command::FanProfileLimit:
    case Command::FanClampBursts:
    case Command::FanTurbo:
    case Command::FanMaxPerfPct:
        if (st.sys || c.kind == Command::ChargeFullOnce) powerCommand(st, c);
        break;
    case Command::MediaPlayPause:
    case Command::MediaNext:
    case Command::MediaPrevious:
    case Command::MediaSeek:
    case Command::MediaGoTo:
        mprisCommand(st, c);
        break;
    case Command::TailscaleUp:
        tailscaleCommand(st, c);
        break;
    case Command::LocationEnable:
    case Command::LocationRefresh:
        locationCommand(st, c);
        break;
    case Command::PlayerApply: {
        st.playerApplySlot = sd_bus_slot_unref(st.playerApplySlot);
        // Only a player that is there (one that starts reads them itself).
        sd_bus_message *ask = nullptr;
        if (st.user) sd_bus_message_new_method_call(st.user, &ask, "org.myshell.Player", "/org/myshell/Player", "org.myshell.Player", "ApplySettings");
        if (ask) sd_bus_message_set_auto_start(ask, 0);
        const bool asked = ask && sd_bus_call_async(st.user, &st.playerApplySlot, ask, onPlayerApply, &st, 0) >= 0;
        sd_bus_message_unref(ask);
        if (!asked) {
            st.status.playerNotice = "Saved. The next video plays this way.";
            ++st.status.playerNoticeSeq;
        }
        break;
    }
    default:
        break;
    }
}

void runBus(UiService &svc) {
    while (!svc.quitting()) {
        BusState st;
        st.wake = svc.busWake();  // before the readers start: the probe and the location lookup poke it
        if (sd_bus_open_system(&st.sys) < 0) st.sys = nullptr;
        // The person on screen's bus (a connection the switch helper made as them), else ours.
        uint64_t userGen = 0;
        bool viaFd = false;  // the person's bus (a handed connection), not ours
        if (const int ufd = svc.takeUserBus(userGen); ufd == -1) {
            if (sd_bus_open_user(&st.user) < 0) st.user = nullptr;
        } else if (ufd >= 0) {
            int r = sd_bus_new(&st.user);
            if (r >= 0) r = sd_bus_set_fd(st.user, ufd, ufd);
            if (r >= 0) r = sd_bus_set_bus_client(st.user, 1);
            if (r >= 0) r = sd_bus_negotiate_fds(st.user, 1);
            if (r >= 0) r = sd_bus_start(st.user);
            // Authenticated and said Hello: a unique name (the call waits for the handshake).
            const char *unique = nullptr;
            if (r >= 0) r = sd_bus_get_unique_name(st.user, &unique);
            std::fprintf(stderr, "ui_service: the person's session bus: %s%s\n", r >= 0 ? "connected as " : "failed: ",
                         r >= 0 ? (unique ? unique : "?") : std::strerror(-r));
            if (r < 0) {
                if (st.user) st.user = sd_bus_flush_close_unref(st.user);
                else ::close(ufd);
                svc.userBusLost();
            } else {
                viaFd = true;
            }
        } else {
            std::fprintf(stderr, "ui_service: waiting for a new connection to the person's session bus\n");
        }
        st.status.bus = st.sys != nullptr;
        st.status.session = st.user != nullptr;
        if (st.sys) {
            sd_bus_set_method_call_timeout(st.sys, 2000000);
            powerMatches(st);
            networkMatches(st);
            bluetoothMatches(st);
            locationMatches(st);
            // Each service coming or going (one rule per name: without arg0
            // every client joining the system bus would wake us).
            for (const char *name : kSystemNames)
                sd_bus_add_match(st.sys, nullptr,
                                 (std::string("type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                                              "member='NameOwnerChanged',arg0='") +
                                  name + "'")
                                     .c_str(),
                                 onOwner, &st);
        }
        if (st.user) {
            sd_bus_set_method_call_timeout(st.user, 2000000);
            mprisMatches(st);
            mprisDiscover(st);
            locationPortalMatches(st);
        }
        watchFiles(st);
        st.art = std::make_unique<ArtCache>([&st, &svc] {
            st.artReady = true;
            const uint64_t one = 1;
            (void)!write(svc.busWake(), &one, sizeof one);
        });
        st.dirty = All;
        bool broken = false, switched = false;
        while (!svc.quitting() && !broken) {
            for (sd_bus *b : {st.sys, st.user}) {
                if (!b) continue;
                int r;
                while ((r = sd_bus_process(b, nullptr)) > 0) {}
                if (r < 0) {
                    broken = true;  // a bus went away: connect again
                    if (b == st.user) {
                        std::fprintf(stderr, "ui_service: the session bus connection broke: %s\n", std::strerror(-r));
                        if (viaFd) svc.userBusLost();  // the plugin hands a new one
                    }
                }
            }
            if (svc.userBusGen() != userGen) broken = switched = true;  // another account on screen: its bus
            if (broken) break;
            if (st.artReady.exchange(false)) {
                // A download landed: the players' metadata again, now resolved.
                st.dirty |= Players;
                for (auto &[bus, mp] : st.players) st.playersDirty.insert(bus);
            }
            for (const Command &c : svc.takeCommands(false)) command(st, c);
            st.expire(monoMs());
            if (st.dirty) {
                // A burst (NetworkManager sends a dozen while it connects):
                // let it settle for 50 ms, up to 250 in all, then read once.
                for (int i = 0; i < 5 && !svc.quitting(); ++i) {
                    wait(st, -1, 50);  // the wake stays for the wait below: taken here, a stop() or a command would wait for the next change
                    int got = 0;
                    for (sd_bus *b : {st.sys, st.user})
                        if (b) while (sd_bus_process(b, nullptr) > 0) ++got;
                    if (!got) break;
                }
                const unsigned d = st.dirty;
                st.dirty = 0;
                if (d & Power) readPower(st);  // sysfs without the system bus
                if (st.sys) {
                    if (d & Net) readNetwork(st);
                    else if (d & WifiScan) readNetworkList(st);
                    if ((d & ApSignal) && !(d & Net)) readApSignal(st);
                    if (d & Bt) readBluetooth(st);
                }
                if (d & (Ts | Net)) readTailscale(st);
                if (d & Loc) readLocation(st);
                if (st.user && (d & Players)) {
                    st.audioFocus = svc.audioFocus();
                    readMedia(st);
                }
            }
            publishAll(svc, st);
            if (st.dirty) continue;  // the reads may have queued signals
            if (wait(st, svc.busWake(), -1)) readInotify(st);
        }
        if (switched) continue;  // a planned change of session bus: straight back, nothing blanked
        st.status = Status{};
        publishAll(svc, st);
        if (!svc.quitting()) {
            pollfd p{svc.busWake(), POLLIN, 0};
            poll(&p, 1, 2000);
        }
    }
}

}  // namespace

// ---- UiService --------------------------------------------------------------

bool UiService::start() {
    if (busThread_.joinable()) return true;
    quit_ = false;
    notify_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    busWake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    calWake_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (notify_ < 0 || busWake_ < 0 || calWake_ < 0) {
        stop();
        return false;
    }
    busThread_ = std::thread([this] {
        pthread_setname_np(pthread_self(), "ui_service");
        runBus(*this);
    });
    calThread_ = std::thread([this] {
        pthread_setname_np(pthread_self(), "ui_calendar");
        calendarMain(*this, quit_, calWake_);
    });
#ifdef MYSHELL_HAVE_PULSE
    audioLoop_ = audioLoopNew();
    if (audioLoop_)
        audioThread_ = std::thread([this] {
            pthread_setname_np(pthread_self(), "ui_audio");
            runAudio(*this, audioLoop_);
        });
#endif
    return true;
}

void UiService::stop() {
    quit_ = true;
    if (busThread_.joinable()) {
        const uint64_t one = 1;
        (void)!write(busWake_, &one, sizeof one);
        busThread_.join();
    }
    if (calThread_.joinable()) {
        const uint64_t one = 1;
        (void)!write(calWake_, &one, sizeof one);
        calThread_.join();
    }
    if (audioThread_.joinable()) {
#ifdef MYSHELL_HAVE_PULSE
        audioLoopWake(audioLoop_);
#endif
        audioThread_.join();
    }
#ifdef MYSHELL_HAVE_PULSE
    audioLoopFree(audioLoop_);
#endif
    audioLoop_ = nullptr;
    if (notify_ >= 0) close(notify_);
    if (busWake_ >= 0) close(busWake_);
    if (calWake_ >= 0) close(calWake_);
    notify_ = busWake_ = calWake_ = -1;
}

void UiService::poke() {
    const uint64_t one = 1;
    (void)!write(notify_, &one, sizeof one);
}

bool UiService::take(Status &out) {
    uint64_t n;
    while (read(notify_, &n, sizeof n) > 0) {}
    std::lock_guard lock(mu_);
    if (version_ == taken_) return false;
    taken_ = version_;
    out = shared_;
    return true;
}

Status UiService::peek() {
    std::lock_guard lock(mu_);
    return shared_;
}

void UiService::setUserBus(int fd) {
    {
        std::lock_guard lock(userBusMu_);
        if (userBusFd_ >= 0) ::close(userBusFd_);
        userBusFd_ = fd;
        userBusOwn_ = fd < 0;
        ++userBusGen_;
    }
    if (busWake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(busWake_, &one, sizeof one);
    }
}

int UiService::takeUserBus(uint64_t &gen) {
    std::lock_guard lock(userBusMu_);
    gen = userBusGen_.load();
    if (userBusOwn_) return -1;
    const int fd = userBusFd_;
    userBusFd_ = -1;
    return fd >= 0 ? fd : -2;
}

void UiService::send(Command c) {
    const bool audio = c.kind >= Command::OutVolume && c.kind <= Command::DefaultSource;
    {
        std::lock_guard lock(cmdMu_);
        (audio ? audioCmds_ : busCmds_).push_back(std::move(c));
    }
    if (audio) {
#ifdef MYSHELL_HAVE_PULSE
        audioLoopWake(audioLoop_);
#endif
    } else if (busWake_ >= 0) {
        const uint64_t one = 1;
        (void)!write(busWake_, &one, sizeof one);
    }
}

std::vector<Command> UiService::takeCommands(bool audio) {
    std::lock_guard lock(cmdMu_);
    std::vector<Command> out;
    out.swap(audio ? audioCmds_ : busCmds_);
    return out;
}

// ---- names and dumps ----------------------------------------------------------

bool commandKind(const std::string &name, Command::Kind &out) {
    static const std::pair<const char *, Command::Kind> kinds[] = {
        {"WifiEnable", Command::WifiEnable},     {"WifiList", Command::WifiList},
        {"WifiConnect", Command::WifiConnect},   {"WifiDisconnect", Command::WifiDisconnect},
        {"WifiForget", Command::WifiForget},     {"NetSaveConfig", Command::NetSaveConfig},
        {"WiredConnect", Command::WiredConnect}, {"VpnToggle", Command::VpnToggle},
        {"BtPower", Command::BtPower},           {"BtConnect", Command::BtConnect},
        {"BtDisconnect", Command::BtDisconnect}, {"BtPair", Command::BtPair},
        {"BtPairAccept", Command::BtPairAccept}, {"BtPairReject", Command::BtPairReject},
        {"BtForget", Command::BtForget},         {"BtScan", Command::BtScan},
        {"PowerProfile", Command::PowerProfile},
        {"ChargeFullOnce", Command::ChargeFullOnce}, {"MediaPlayPause", Command::MediaPlayPause},
        {"MediaNext", Command::MediaNext},       {"MediaPrevious", Command::MediaPrevious},
        {"MediaSeek", Command::MediaSeek},       {"MediaGoTo", Command::MediaGoTo},
        {"OutVolume", Command::OutVolume},
        {"OutMute", Command::OutMute},           {"InVolume", Command::InVolume},
        {"InMute", Command::InMute},             {"StreamVolume", Command::StreamVolume},
        {"StreamMute", Command::StreamMute},     {"DefaultSink", Command::DefaultSink},
        {"DefaultSource", Command::DefaultSource}, {"TailscaleUp", Command::TailscaleUp},
        {"LocationEnable", Command::LocationEnable}, {"LocationRefresh", Command::LocationRefresh},
    };
    for (auto &[n, k] : kinds)
        if (name == n) {
            out = k;
            return true;
        }
    return false;
}

std::string describe(const Status &s) {
    if (!s.bus && !s.session) return "no bus";
    std::string o;
    const Battery &b = s.battery;
    o += b.present ? "battery " + std::to_string(b.percent) + "%" + (b.charging ? " charging" : b.full ? " full" : b.plugged ? " plugged" : "")
                   : std::string("no battery");
    if (!b.profile.empty()) o += " (" + b.profile + ")";
    const Network &n = s.network;
    o += "; ";
    if (!n.present) o += "no NetworkManager";
    else if (!n.wifiEnabled) o += "wifi off";
    else if (n.wifiConnected) o += "wifi '" + n.ssid + "' " + std::to_string(n.strength) + "%" + (n.portal ? " portal" : "");
    else o += n.connecting ? "wifi connecting" : "wifi not connected";
    if (n.wired) o += std::string(", wired") + (n.usbTethered ? " (usb)" : "") + (n.wiredPrimary ? " primary" : "");
    if (n.present) {
        static const char *const kNet[] = {"unknown", "none", "portal", "limited", "full"};
        o += ", internet " + std::string(n.internet >= 0 && n.internet <= 4 ? kNet[n.internet] : "?");
    }
    const Bluetooth &t = s.bluetooth;
    o += "; ";
    o += !t.available ? "no bluetooth" : !t.powered ? "bluetooth off" : "bluetooth on, " + std::to_string(t.connected) + " connected";
    o += "; " + std::to_string(s.media.players.size()) + " players";
    o += s.audio.present ? "; out " + std::to_string(s.audio.outVolume) + "%" + (s.audio.outMuted ? " muted" : "") : "; no audio";
    if (s.tailscale.available) o += "; tailscale " + s.tailscale.state;
    o += "; agenda " + std::to_string(s.agenda.events.size());
    const LocationStatus &l = s.location;
    o += !l.enabled ? "; location off" : l.updating ? "; location updating" : "; location";
    if (l.google.valid) o += ", network fix (" + l.google.description + ")";
    if (l.geoclue.valid) o += ", geoclue fix";
    if (!l.error.empty()) o += ", " + l.error;
    return o;
}

std::string dump(const Status &s) {
    std::ostringstream o;
    const Battery &b = s.battery;
    o << "bus " << s.bus << " session " << s.session << '\n';
    o << "battery present=" << b.present << " " << b.percent << "% charging=" << b.charging << " plugged=" << b.plugged
      << " full=" << b.full << " " << b.watts << " W cap=" << b.capacityWh << " Wh toEmpty=" << b.toEmpty << "s toFull=" << b.toFull
      << "s profile=" << b.profile << '\n';
    o << "  limit available=" << b.limitAvailable << " holding=" << b.limitHolding << " band=" << b.limitLower << "-" << b.limitUpper
      << " fullOnce=" << b.fullOnce << " reached=" << b.fullOnceReached << '\n';
    const Network &n = s.network;
    o << "network present=" << n.present << " wifi=" << n.wifiEnabled << " connected=" << n.wifiConnected << " '" << n.ssid << "' "
      << n.strength << "% " << n.frequency << " MHz " << n.bitrate << " Mb/s portal=" << n.portal << " connecting=" << n.connecting
      << " '" << n.connectingSsid << "'";
    if (!n.failedSsid.empty()) o << " failed '" << n.failedSsid << "': " << n.failedReason;
    o << '\n';
    if (n.wired) o << "  wired " << n.wiredName << " (" << n.wiredInterface << ")" << (n.usbTethered ? " usb" : "") << '\n';
    if (n.listing) {
        o << "  networks" << (n.scanning ? " (scanning)" : "") << ":\n";
        for (const WifiNetwork &w : n.networks)
            o << "    " << w.ssid << " " << w.strength << "% " << w.frequency << " MHz" << (w.secure ? " secure" : "")
              << (w.known ? " known" : "") << (w.active ? " active" : "") << '\n';
    }
    const Bluetooth &t = s.bluetooth;
    o << "bluetooth available=" << t.available << " powered=" << t.powered << " discovering=" << t.discovering
      << " connected=" << t.connected << '\n';
    for (const BtDevice &d : t.devices)
        o << "  " << d.name << " [" << d.icon << "] " << d.address << (d.paired ? " paired" : "") << (d.connected ? " connected" : "")
          << (d.battery >= 0 ? " battery " + std::to_string(d.battery) + "%" : "") << (d.state.empty() ? "" : " " + d.state)
          << (d.error.empty() ? "" : " error: " + d.error) << '\n';
    const uint64_t now = monoMs();
    o << "media active=" << s.media.active << '\n';
    for (const Player &p : s.media.players)
        o << "  " << p.instance << " (" << p.identity << ", pid " << p.pid << ") " << p.status << " '" << p.title << "' by '" << p.artist
          << "' " << p.positionAt(now) / 1000000 << "/" << p.lengthUs / 1000000 << " s" << (p.canNext ? " next" : "")
          << (p.canPrevious ? " prev" : "") << (p.canSeek ? " seek" : "") << " art=" << p.artUrl << '\n';
    const Audio &a = s.audio;
    o << "audio present=" << a.present << " out " << a.outVolume << "%" << (a.outMuted ? " muted" : "") << " '" << a.outName << "' ("
      << a.outKind << ") in " << a.inVolume << "%" << (a.inMuted ? " muted" : "") << " '" << a.inName << "'\n";
    for (const AudioDevice &d : a.sinks) o << "  sink " << d.description << " (" << d.kind << ")" << (d.isDefault ? " *" : "") << '\n';
    for (const AudioDevice &d : a.sources) o << "  source " << d.description << (d.isDefault ? " *" : "") << '\n';
    for (const AudioStream &st : a.streams)
        o << "  stream #" << st.index << " " << st.app << " '" << st.title << "' " << st.volume << "%" << (st.muted ? " muted" : "")
          << (st.corked ? " corked" : "") << '\n';
    const Tailscale &ts = s.tailscale;
    o << "tailscale available=" << ts.available << " state=" << ts.state << " self=" << ts.self
      << " selfIp=" << ts.selfIp << " tailnet=" << ts.tailnet << " peersOnline=" << ts.peersOnline << '\n';
    for (const TailscalePeer &p : ts.peers)
        o << "  " << p.name << " " << p.ip << " [" << p.os << "]" << (p.online ? " online" : " offline")
          << (p.exitNode ? " exit" : "") << '\n';
    return o.str();
}

}  // namespace stillwater::svc
