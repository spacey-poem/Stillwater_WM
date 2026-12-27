#pragma once

#include "shell_ui/base/popout_frame.hpp"
#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/motion.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

class SkCanvas;
class SkImage;

namespace stillwater::ui {

class Gpu;

// A track after the current one (the player's MPRIS TrackList).
struct PopoutTrack {
    std::string id, title, artist, artUrl;  // id: for TrackList.GoTo
    bool operator==(const PopoutTrack &) const = default;
};

// One MPRIS player as its card shows it.
struct PopoutPlayer {
    std::string bus, title, artist, album, artUrl;  // artUrl: a file:// URL, or empty
    std::string appName, appGlyph;                  // the source line; "language" | "movie" | "music_note"
    uint32_t pid = 0;
    bool playing = false, canToggle = false, canPrevious = false, canNext = false, canSeek = false;
    double lengthSec = 0;
    double positionSec = 0;      // at positionStampMs (the host's clock)
    uint64_t positionStampMs = 0;
    double rate = 1;
    enum class Follow { None, Cant, Off, On } follow = Follow::None;  // whether its sound follows its window; None: no toggle
    std::string followNote;                                             // said in the source line while the toggle is pointed at
    std::vector<PopoutTrack> upNext;  // shown under the full card ("Up next"), at most 4
    bool operator==(const PopoutPlayer &) const = default;
};

// What a click did, for the plugin to carry out.
struct PopoutAction {
    std::string kind;  // "play", "next", "previous", "seek", "switch", "follow", "goto" (title = the track id); "timer": bus = verb (sync, start, update, cancel), title = its arguments
    std::string bus;
    double value = 0;  // seek: seconds from the start
    uint32_t pid = 0;  // switch
    std::string title;
};

struct MediaConfig : PopoutFrame {
    int cooldownSec = 10;     // how long a paused card stays full
    std::vector<PopoutPlayer> players;
    bool operator==(const MediaConfig &) const = default;
};

class MediaPopout {
public:
    MediaPopout(const Host &host, Gpu &gpu);
    ~MediaPopout();

    void act(const PopoutAction &a) { if (handler_) handler_(a); }
    void setHandler(std::function<void(const PopoutAction &)> h) { handler_ = std::move(h); }

    bool isOpen() const { return open_; }
    void open();
    void close();
    void toggle() { isOpen() ? close() : open(); }
    void update(const MediaConfig &cfg);
    bool timer(ms_handle t);
    bool settled(ms_handle node);
    void setLaunch(const hero::Launch &l) { launch_ = l; }
    bool closingShape(hero::Taken &t) const { return heroSheet_.shape(t); }
    void dismiss();
    ms_rect box() const;
    void setGlass(uint32_t material);

    bool contains(double x, double y) const;
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool axis(double dy, int32_t v120y, uint32_t source);
    bool key(uint32_t sym, uint32_t mods);
    void paint(const ms_canvas_target &t);
    ms_handle canvas() const { return canvas_; }

    std::string stash() const;
    void adopt(std::string_view stash);
    void release() { canvas_ = 0; }

private:
    struct Geometry {
        float w = 0, h = 0, x = 0, y = 0;  // y: the canvas's top (the config's, or off the sidebar's bar)
        float off = 0;  // the box's top in the canvas (over the bottom bar the box stands on its bottom)
    };
    struct Card {
        Anim fold{0};            // 0 compact .. 1 full
        bool warm = false;       // paused, within the cooldown (or opened by hand)
        bool wasPlaying = false;
        uint64_t warmUntil = 0;
    };

    Geometry geometry() const;
    double positionOf(const PopoutPlayer &p, uint64_t now) const;
    float cardHeight(const PopoutPlayer &p, uint64_t now) const;
    static float fullHeight(const PopoutPlayer &p);  // the full card, with its "Up next"
    void syncCards(uint64_t now, bool animate);
    void place();
    hero::Spec heroSpec() const;
    void damageAll();
    bool animating(uint64_t now) const;
    void draw(const Geometry &g);
    void drawHeader(const Geometry &g);
    void drawMedia(const kit::Box &view);
    void drawCard(int index, float x, float y, float w);
    void onEvent(const kit::Event &e);
    void destroyNode();
    float maxHeight() const;
    float contentHeight() const;
    float targetHeight() const;
    void retarget();
    float cardRadius() const;
    float elementRadius(float h) const;
    float mediaMaxScroll(uint64_t now) const;
    void seekTo(size_t index, float ratio);

    const Host &host_;
    Gpu &gpu_;
    MediaConfig cfg_;
    ms_handle canvas_ = 0;
    ms_handle closeTimer_ = 0, tickTimer_ = 0;
    bool open_ = false, placed_ = false, landed_ = false;
    uint32_t material_ = MS_MATERIAL_NONE;
    hero::Sheet heroSheet_;
    bool adoptedOpen_ = false;
    hero::Launch launch_;
    float boxH_ = 0.f;
    float texW_ = 0, texH_ = 0;
    float mediaScroll_ = 0;
    double px_ = 0, py_ = 0;
    std::map<std::string, Card> cards_;  // by player bus
    kit::Ui ui_;
    std::function<void(const PopoutAction &)> handler_;
    std::map<std::string, sk_sp<SkImage>> art_;
};

}  // namespace stillwater::ui
