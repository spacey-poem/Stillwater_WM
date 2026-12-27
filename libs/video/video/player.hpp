// The video engine: one libmpv instance rendering into its program's GL context
// (mpv's render API, vo=libmpv): the system's video player and an app's previews
// (tools/app-host), Files' pages and viewer.
//
// Threads: mpv calls the two callbacks below on its own threads; they only
// write an eventfd (eventFd(), polled by the program), so every other call here
// is on the window's thread. drain() reads mpv's events.
#pragma once

#include "video/mpv_api.hpp"

#ifdef MYSHELL_HAVE_MPV
#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::video {

struct State {
    double position = 0, duration = 0, volume = 100, speed = 1.0;
    bool paused = false, loading = false, hasVideo = false, ended = false;
    int videoW = 0, videoH = 0;  // the picture's size (aspect ratio of the window)
    std::string title;
    std::string sid;
};

class Player {
public:
    Player() = default;
    ~Player();
    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    // False (and why()) if libmpv is missing or won't start.
    bool start(const std::vector<std::string> &extraOptions = {});
    // The render context, with the window's GL context current.
    // Before the first load(): vo=libmpv waits for it.
    bool initRender() { return mpv_ && createRender(); }
    bool running() const { return mpv_ != nullptr; }
    const std::string &why() const { return why_; }
    int eventFd() const { return fd_; }

    // Commands (mpv's own: the file is loaded at `start` seconds).
    // `audioUrl`: a second stream played with it (YouTube's audio comes apart from its video). It goes in
    // loadfile's own options as audio-files-append with mpv's length-quoted value: the audio-files property is
    // a path list split at ':', which cut "https://..." into "https" and "//..." (no audio, 2026-11-10).
    void load(const std::string &url, double start, bool paused, const std::string &audioUrl = {});
    // Several files played through one filter graph (mpv's lavfi-complex, its [vo] and, with `audio`, [ao]): the first is the file
    // loaded, the rest come with it. Once it plays, drain() says `restarted` (a failed one: `failed`, `error`).
    void loadGraph(const std::vector<std::string> &urls, const std::string &filter, bool audio, bool paused);
    // To the very frame, without waiting for it: `restarted`, or `refused`.
    void seekExact(double seconds);
    void setMuted(bool muted);
    // Files by descriptor instead of by name: "swfile://<n>" plays what `open(n)` gives (a descriptor that is mpv's to close, or -1;
    // called on mpv's threads). A file that is text is refused: mpv takes a list of other files (an EDL, a cue sheet, a playlist) for
    // what it says whatever its name, and would open those. Such files may stand in an EDL of ours: load-unsafe-playlists=yes.
    bool serveFiles(int (*open)(uint64_t n));
    void setPaused(bool paused);
    void seek(double seconds, bool absolute = true);
    void setVolume(double volume);  // 0..100
    void setSpeed(double speed);
    void stop();
    // Subtitles: external files/URLs, or internal tracks by sid ("1", "2", or "no" for off).
    void addSubtitle(const std::string &url, const std::string &title = {}, const std::string &lang = {}, bool select = false);
    void setSubtitle(const std::string &sid);
    std::string subtitle() const { return st_.sid; }
    // A property/option by name ("user-agent", "audio-files", a stream's mpvOptions); false if mpv refuses it.
    bool setProperty(const std::string &name, const std::string &value);
    void clearList(const std::string &name);  // an option that is a list, back to none

    // Compositor thread: eventfd readable. Returns true if the picture may
    // have changed or the state did (read state()).
    struct Drained {
        bool redraw = false, state = false, ended = false, loaded = false, failed = false;
        bool restarted = false;  // the picture is there after a load or a seek
        bool refused = false;    // loadGraph's or seekExact's command didn't take
        std::string error;       // `failed`: why
    };
    Drained drain();
    const State &state() const { return st_; }

    // GL context current (canvas_paint): draws the frame into `fbo` (w x h,
    // row 0 at the top). Creates the render context on first use. False if it
    // couldn't.
    bool render(uint32_t fbo, int w, int h);
    // Something to show yet? (before the first frame the canvas stays black)
    bool hasFrame() const { return frames_ > 0; }

private:
    bool createRender();
    void clearCallbacks();
    void setCallbacks();

    const MpvApi *api_ = nullptr;
    mpv_handle *mpv_ = nullptr;
    mpv_render_context *render_ = nullptr;
    int fd_ = -1;
    // The GPU's DRM render node (the one the core's GL context runs on), handed
    // to mpv as MPV_RENDER_PARAM_DRM_DISPLAY_V2: without a native display mpv's
    // render API can't open a VA display, and hwdec falls back to vaapi-copy
    // (each frame decoded on the GPU, copied to RAM, uploaded again).
    int drmFd_ = -1;
    State st_;
    uint64_t frames_ = 0;
    bool needsFrame_ = true;
    std::string why_;
};

}  // namespace stillwater::video
#endif
