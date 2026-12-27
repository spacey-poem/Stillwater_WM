// The system's video player (sdk/wit/player.wit): org.myshell.Player and the stream's MPRIS, served by this process. The package
// (packages/player) draws the window and its controls; everything it must not see is here: the links, the cookies and headers in
// mpv's options, the seek bar's sheets, the covers' addresses.
//
//   started   by D-Bus, when an app has something played (packages/player/data's service file); ended a few seconds after the
//             last stream closed (kIdleMs)
//   streams   one at a time, of one owner (its unique bus name). Another app's Open takes the player over; the owner's departure
//             closes it (services/player_bus.hpp)
//   picture   mpv draws into a texture as large as the window shows it, when the window paints (frame()): nothing is scaled twice
//   window    the App's (app.cpp): it says how large it is and whether it is full screen (window()), and is told what the owner or
//             the package want of it (takeWindowWish())
//
// Only for a system package with a window on the "video" layer (plugins::videoApp). Its process has the network as any program
// has: each stream goes the way its owner says (an app's own proxy, by the http-proxy option).
#pragma once

#include "plugins/draw.hpp"
#include "services/art_cache.hpp"
#include "services/player_bus.hpp"
#include "services/storyboard.hpp"
#include "stillwater/swr.h"
#include "video/player.hpp"
#include "video/thumbs.hpp"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace swapp {

class SystemPlayer {
public:
    explicit SystemPlayer(stillwater::plugins::draw::Owner &owner);
    ~SystemPlayer();
    SystemPlayer(const SystemPlayer &) = delete;
    SystemPlayer &operator=(const SystemPlayer &) = delete;

    bool start(std::string &why);  // the bus, once the package is ready for what comes
    int64_t call(uint32_t op, double a, const std::string &text, swr_out *out);

    std::array<int, 5> fds() const;  // -1 where there is none
    void dispatch(uint64_t now);
    int timeoutMs(uint64_t now) const;  // until idle() may say so

    struct Event {
        std::string key;
        bool yes = false;
    };
    std::vector<Event> takeEvents() { return std::exchange(events_, {}); }
    bool hasEvents() const { return !events_.empty(); }
    bool takeRepaint() { return std::exchange(repaint_, false); }

    bool open() const { return video_ != nullptr; }
    bool playing() const { return video_ && !video_->state().paused && !video_->state().ended; }  // the screen stays on
    // Nothing is open and nothing came for a while: the process may go. Gives the bus name up first, so that who asks
    // from then on gets a new player; false if somebody just did (it goes on).
    bool idle(uint64_t now);
    void stop(const char *reason);  // tells the owner "user" or "crashed" (nullptr: nothing)

    // The window's size in device px, and whether it is full screen, before each paint and whenever that changes.
    void window(int w, int h, float scale, bool fullscreen);
    std::optional<bool> takeFullscreenWish() { return std::exchange(wantFullscreen_, {}); }
    bool pointerShown() const { return pointer_; }
    std::pair<int, int> shape() const;  // the picture's, {0, 0} not known

private:
    struct Track {
        std::string title, subtitle, art;
    };
    struct Action {
        std::string id, icon, label;
        bool checked = false;
    };
    struct Subtitle {
        std::string id, name, lang, url;
    };
    struct Chapter {
        double start = 0;
        std::string title;
    };
    struct Details {
        std::string description, channel, published;
        uint64_t views = 0;
        bool any() const { return !description.empty() || !channel.empty() || views > 0; }
    };
    // What goes with a stream (reset at each Open and Load).
    struct Film {
        std::string url;
        std::vector<std::string> options;  // what it was opened with: the thumbnails' too
        std::string title, subtitle;
        Track current, previous, next;
        std::vector<Action> actions;
        std::vector<Subtitle> subtitles;
        std::string subtitleShown = "no";
        std::vector<Chapter> chapters;
        Details details;
    };

    bool ensure();
    void request(const stillwater::svc::PlayerRequest &r);
    void play(const stillwater::svc::PlayerRequest &r, bool load);
    void info(const std::string &json);
    void applySettings();
    void report(const stillwater::video::Player::Drained &d, uint64_t now);
    void mpris();
    void tell(const char *key, bool yes = true);
    int64_t give(const sk_sp<SkImage> &img, swr_out *out);
    sk_sp<SkImage> frame();
    sk_sp<SkImage> art(const std::string &url);
    sk_sp<SkImage> preview(double seconds);
    std::string packed() const;
    bool owned() const { return bus_ && !owner_.empty(); }

    stillwater::plugins::draw::Owner &host_;
    std::vector<Event> events_;
    bool repaint_ = false;
    uint64_t idleSince_ = 0;

    std::unique_ptr<stillwater::svc::PlayerBus> bus_;
    std::string owner_, identity_, appId_;
    bool ownMpris_ = false;  // the owner has an MPRIS of its own: none here
    std::set<std::string> given_;  // mpv's options the film's app set, taken back before the next one
    uint32_t track_ = 0;
    Film film_;
    double sentPos_ = -1, sentDur_ = -1;
    int sentPaused_ = -1;
    uint64_t sentAt_ = 0;
    struct Seen {  // what the window was last told of
        bool paused = false, loading = false, video = false, ended = false;
        double duration = 0, volume = 0, speed = 0;
        int w = 0, h = 0;
        bool operator==(const Seen &) const = default;
    } seen_;

    std::unique_ptr<stillwater::video::Player> video_;
    std::map<std::string, std::string> prefs_;
    struct Texture {
        uint32_t tex = 0, fbo = 0;
        int w = 0, h = 0;
    };
    Texture textures_[2];
    int back_ = 0;
    sk_sp<SkImage> image_;
    bool fresh_ = false;  // mpv has a newer picture than image_
    int winW_ = 0, winH_ = 0;
    float scale_ = 1;
    bool fullscreen_ = false, fill_ = false, filled_ = false, pointer_ = true;
    std::optional<bool> wantFullscreen_;
    bool ownerFullscreen_ = false;  // as its owner knows it

    int artFd_ = -1;
    std::unique_ptr<stillwater::svc::ArtCache> artFetch_;
    std::map<std::string, sk_sp<SkImage>> arts_;
    std::unique_ptr<stillwater::svc::Storyboards> boards_;
    std::map<std::string, sk_sp<SkImage>> sheets_;
    std::string previewKey_;
    sk_sp<SkImage> preview_;
    std::unique_ptr<stillwater::video::Thumbnailer> thumbs_;
    std::map<int, sk_sp<SkImage>> thumbSeen_;
    int thumbAsked_ = -1;
};

}  // namespace swapp
