// The video player's controls, drawn with Skia over the picture (replaces
// shell/UI/music/VideoWindow.qml). One canvas node exactly over the video's:
// the same rect and radius, so the scrims follow the picture's rounded corners.
//
//   shown    while the pointer moves over it, and while paused or loading;
//            they fade (kit "fade" curve) after kHideMs of stillness
//   top      the title, close
//   centre   a big play button (the rounded play/pause morph, kit/glyphs) while paused
//   bottom   the seek bar (hover shows a thumbnail card with the time: Thumb asks the owner for
//            the frame, addThumb() brings it; the nearest one cached shows meanwhile), previous, play/pause (the morph), next,
//            the time, volume, fullscreen. Compact (< 520 px wide): no previous/next/volume
//   surface  a click pauses or resumes, a double click goes fullscreen; a drag moves the
//            box, a drag from its edge (within kEdge px) resizes it keeping the shape
//            (never while fullscreen); the owner clamps and remembers it (Rect, Settled)
//   pointer  hidden with the controls (HideCursor) while it rests over the picture
//
// It draws and reports (Action); the owner (ui/video_glue.cpp) drives mpv.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "services/art_cache.hpp"
#include "services/storyboard.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <map>
#include <string>

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include "ui/video_action.hpp"

namespace stillwater::ui {

class Gpu;

struct VideoView {
    double position = 0, duration = 0, speed = 1.0;
    float volume = 100;
    bool paused = false, loading = false, fullscreen = false, fill = false, hasPrevious = false, hasNext = false;
    bool hasVideo = true;                      // false: audio only (the controls draw the art as a poster)
    std::string title;
    std::string subtitle;                      // Secondary heading / episode line
    std::string thumb;                         // Current track artwork / poster
    std::vector<VideoActionItem> actions;      // Dynamic custom action buttons
    std::vector<VideoSubtitleChoice> subtitles; // Subtitle options
    std::string activeSubtitleId;              // Active subtitle choice ID or "no"
    bool hasSubtitles = false;
    bool subtitlesOn = false;

    VideoTrackCard currentTrack;
    VideoTrackCard previousTrack;
    VideoTrackCard nextTrack;

    std::vector<VideoChapter> chapters;
    VideoInfoDetails infoDetails;
    bool hasChapters = false;
    bool hasInfo = false;
};

struct VideoAction {
    enum Kind {
        TogglePause, Seek, Volume, Previous, Next, Fullscreen, Close,
        Rect, Settled, HideCursor, Thumb, Fill,
        AppAction,
        CycleSubtitles,
        SelectSubtitle,
        SetSpeed
    } kind = TogglePause;
    float value = 0;  // Seek: 0..1 of the duration; Volume: 0..100; HideCursor: 1 hide, 0 show; Thumb: the second wanted
    ms_rect rect{};   // Rect: where the box should be now (screen px, unclamped); Settled: the drag ended
    std::string actionId;
    std::string actionArg;
};

class VideoControls {
public:
    static constexpr uint64_t kHideMs = 2500;
    static constexpr float kEdge = 8;  // px from the border that start a resize

    VideoControls(const Host &host, Gpu &gpu);
    ~VideoControls();
    VideoControls(const VideoControls &) = delete;
    VideoControls &operator=(const VideoControls &) = delete;

    void setHandler(std::function<void(const VideoAction &)> h) { handler_ = std::move(h); }
    void setTheme(const Theme &t) { theme_ = t; damage(); }
    void setView(const VideoView &v);
    // A frame the owner got for a Thumb: "rgb0" pixels, w * 4 stride, at `seconds`.
    void addThumb(double seconds, int w, int h, const uint8_t *rgb0);
    void resetThumbs();  // a new stream
    // The app's storyboards (services/storyboard.hpp): the frame under the hover comes from them;
    // the thumbnailer's frames (addThumb) only where the app gave none. The owner outlives this.
    void setStoryboards(svc::Storyboards *s) { boards_ = s; }
    void setArtCache(svc::ArtCache *cache) { artFetcher_ = cache; }
    void refresh() const { damage(); }  // something landed: draw again

    // Over the video's rect (screen logical px); radius 0 while fullscreen.
    void place(ms_rect rect, double scale, float z, float radius, float opacity = 1.f);
    ms_handle canvas() const { return node_; }
    bool contains(double x, double y) const;

    // Screen coordinates. button() is true when it took the click.
    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool timer(ms_handle t);

    void paint(const ms_canvas_target &t);

private:
    void damage() const;
    void activity();
    void handle(const kit::Event &e);
    void draw();
    uint32_t edgesAt(double x, double y) const;
    double thumbStep() const;
    int thumbBucket(double seconds) const;
    void grabMove(double x, double y);
    sk_sp<SkImage> loadArt(const std::string &path);
    void emit(VideoAction::Kind k, float v = 0, ms_rect r = {}, const std::string &id = {}, const std::string &arg = {}) const {
        if (handler_) handler_({k, v, r, id, arg});
    }

    const Host &host_;
    Gpu &gpu_;
    kit::Ui ui_;
    Theme theme_;
    VideoView view_;
    std::function<void(const VideoAction &)> handler_;
    ms_handle node_ = 0, hideTimer_ = 0;
    ms_rect rect_{};
    double scale_ = 1;
    float radius_ = 12;
    bool inside_ = false;
    uint64_t lastActivity_ = 0, lastClick_ = 0, lastRestartClick_ = 0;
    float seekDrag_ = -1;
    double px_ = 0, py_ = 0;  // the pointer, screen px
    bool cursorHidden_ = false;
    bool speedMenuOpen_ = false;
    bool subtitleCardOpen_ = false;
    bool infoPanelOpen_ = false;
    std::string infoPanelTab_ = "chapters";
    svc::Storyboards *boards_ = nullptr;
    svc::ArtCache *artFetcher_ = nullptr;
    std::map<std::string, sk_sp<SkImage>> sheets_;  // decoded sheets by file, a few at a time
    std::map<std::string, sk_sp<SkImage>> artCache_;  // album art / posters
    sk_sp<SkImage> lastSheet_;                      // while the wanted sheet is coming, the last frame stays up
    SkRect lastSrc_{};
    std::map<int, sk_sp<SkImage>> thumbs_;  // by bucket (a hundred or so a stream)
    int thumbAsked_ = -1;
    struct Grab {
        enum Kind { None, Pending, Move, Resize } kind = None;
        uint32_t edges = 0;  // pip.cpp's: top 1, bottom 2, left 4, right 8
        double x = 0, y = 0;
        ms_rect from{};
        bool active = false;
    } grab_;
};

}  // namespace stillwater::ui
