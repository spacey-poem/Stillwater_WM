// org.myshell.Player, the system's video player, as its process serves it (sd-bus):
// stillwater-app running packages/player (tools/app-host/player.*), started by D-Bus
// when an app opens a video. The apps'
// client (stillwater::VideoPlayer, sdk/src/videoplayer.cpp) is unchanged: the
// same object (/org/myshell/Player), the same methods and signals.
//
// Only the bus side lives here, as services/notify_daemon.hpp: a thread with
// its own session-bus connection claims the name, answers every method at
// once (they all return nothing) and queues what it was asked for as a
// PlayerRequest; the thread writes an eventfd, the player's loop watches it
// and calls take(). What the player tells its owner goes the
// other way through the emit functions: signals carrying the owner's unique
// name, which the other apps ignore.
//
// The thread also (a) pauses every other MPRIS player that is playing when a
// stream opens (the old player's pauseOthers, asynchronously so a stuck
// player can't stall the bus) and (b) watches the owner: when its bus name
// goes, an OwnerGone request closes the stream.
//
// (c) It is also the system's media player for the stream (MPRIS, org.mpris.MediaPlayer2.stillwater_video):
// the player hands it a snapshot (setMpris) whenever the stream changes; properties are
// read from that snapshot (the position moves on from it while playing), and the media controls
// come back as requests marked `mpris` (Play/Pause/Seek/Volume/Stop/Next/Previous). The name is held
// only while a stream is open whose owner has no MPRIS of its own (Open's mprisName empty).
//
// stop() (or the destructor) wakes and joins the thread; the bus name goes with
// the connection. A process that wants to end gives the name up first (leave()).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

// Open / Load's a{sv} (what the SDK's streamOptions and Owner carry).
struct PlayerOptions {
    std::string videoUrl, audioUrl, userAgent, title, subtitle, thumb;
    std::string appId, identity, qml, mprisName;  // Open only: who it is for, and its skin (unused: the skin is the player's)
    double start = 0, volume = 100;
    bool paused = false, fullscreen = false;
    bool detached = false;  // caller doesn't own the stream (closing/disconnecting caller keeps it playing)
    std::vector<std::string> mpvOptions;  // "name=value"
};

struct PlayerRequest {
    enum Kind { Open, Load, SetPaused, Seek, SetVolume, SetFullscreen, SetNeighbours, SetInfo, Close, SetHidden, ApplySettings, OwnerGone,
                Next, Previous } kind = Open;  // Next, Previous: the media controls only
    std::string sender;  // the caller's unique name: the stream's owner (OwnerGone: the one that left)
    PlayerOptions opts;  // Open, Load
    double number = 0;   // Seek (s), SetVolume
    bool flag = false;   // SetPaused, SetFullscreen, SetHidden
    std::string a, b, c; // SetNeighbours: previous, next, current (JSON); SetInfo: a; SetHidden: appId in a
    bool mpris = false;  // from the media controls (MPRIS), not the owner: steers the open stream whoever owns it
};

// What the MPRIS player shows (PlayerBus::setMpris).
struct PlayerMpris {
    bool active = false;  // a stream is open and its owner has no MPRIS of its own: the name is held
    std::string identity, desktop, title, subtitle, art;
    uint64_t track = 0;  // a new number for each stream (its MPRIS track id)
    double position = 0, duration = 0, volume = 100;  // seconds; volume 0..100
    bool paused = false, stopped = false, canNext = false, canPrevious = false;
};

class PlayerBus {
public:
    PlayerBus() = default;
    ~PlayerBus() { stop(); }
    PlayerBus(const PlayerBus &) = delete;
    PlayerBus &operator=(const PlayerBus &) = delete;

    bool start();
    void stop();
    int fd() const { return notify_; }
    // True once this process owns org.myshell.Player (another may hold it: asked again every 5 s).
    bool registered() const { return registered_; }
    // When fd() is readable.
    std::vector<PlayerRequest> take();
    // Gives the name up, to end: who calls from then on has D-Bus start another player. False (the name is
    // kept) if something came in meanwhile: take() has it.
    bool leave();

    // Whose stream is open (its unique name; "" none): the owner's departure closes it.
    void setOwner(const std::string &owner);
    // Whether an internal stream is playing and the preference snapshot it started with.
    void setStreaming(bool active, const std::map<std::string, std::string> &activePrefs);

    // Signals, all for `owner`.
    void position(const std::string &owner, double seconds);
    void duration(const std::string &owner, double seconds);
    void paused(const std::string &owner, bool paused);
    void fullscreen(const std::string &owner, bool fullscreen);
    void loaded(const std::string &owner);
    void ended(const std::string &owner);
    void failed(const std::string &owner);
    void closed(const std::string &owner, const std::string &reason);  // "user" | "taken" | "crashed"
    void nextRequested(const std::string &owner);
    void previousRequested(const std::string &owner);
    void action(const std::string &owner, const std::string &name, const std::string &argument);

    // The MPRIS player's state, from the player's thread (cheap when nothing but the position moved).
    void setMpris(const PlayerMpris &m);

    // Pauses every playing MPRIS player except `mprisName`, the caller's own and the stream's own.
    void pauseOthers(const std::string &mprisName, const std::string &callerBus);

private:
    struct Out {
        enum Kind { Position, Duration, Paused, Fullscreen, Loaded, Ended, Failed, Closed, Next, Previous, Action, PauseOthers, Leave } kind = Position;
        std::string owner, s1, s2;
        double d = 0;
        bool b = false;
    };
    void run();
    void wake();
    void poke();
    void post(Out o);
    friend struct PlayerBusImpl;

    std::thread thread_;
    std::mutex mu_;
    std::vector<PlayerRequest> in_;  // bus thread -> player
    std::vector<Out> out_;           // player -> bus thread
    std::string owner_;
    bool streaming_ = false;
    std::map<std::string, std::string> activePrefs_;
    PlayerMpris mpris_;           // under mu_
    uint64_t mprisAtMs_ = 0;      // when mpris_.position was true (steady clock)
    bool mprisActiveDirty_ = false, mprisPropsDirty_ = false, mprisRootDirty_ = false;
    double mprisSeeked_ = -1;     // a jump to tell (Seeked), seconds
    double mprisPositionNow() const;  // under mu_
    std::atomic<bool> quit_{false}, registered_{false};
    int notify_ = -1, wake_ = -1;
    std::condition_variable left_;
    int leaving_ = 0;  // under mu_: 1 asked, 2 gone, 3 kept
};

}  // namespace stillwater::svc
