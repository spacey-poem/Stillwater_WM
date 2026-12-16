// The seek bar's frames, as the app hands them over (SetInfo's info.storyboards;
// the old player's prefetchStoryboards() / fetchTrack() and the skin's SeekPreview.qml):
//
//   grid   {url ($M = the sheet's number), w, h, cols, rows, frames, interval}: sheets of
//          frames taken evenly through the video (YouTube's), smallest level first;
//   vtt    {vtt, headers}: a WebVTT thumbnail track, each cue naming a tile of a sprite
//          (Watchlist's providers'); read here into cues.
//
// Everything is fetched when the info arrives, not when the pointer gets there (a few MB
// for hours of video, and then a frame shows at once wherever the pointer goes): by
// libcurl on a thread of its own, one at a time, with the board's headers, into
// $XDG_RUNTIME_DIR/myshell-storyboards (tmpfs). The same info again fetches nothing
// new (the owner sends it whenever anything in it changes). The sheets are files the
// controls decode when the hover reaches them.
//
// The thread writes an eventfd when something lands (Host::fdWatch); take() on the
// compositor thread says so. Without libcurl (MYSHELL_HAVE_CURL) there are no
// storyboards.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct Tile {
    int sheet = -1;  // -1: none
    int x = 0, y = 0, w = 0, h = 0;
};

struct Board {
    bool vtt = false;
    int w = 0, h = 0;                  // a frame
    std::vector<std::string> images;   // the sheets' URLs, by number
    std::map<std::string, std::string> headers;
    // grid
    int cols = 0, rows = 0, frames = 0;
    double interval = 0;
    // vtt
    struct Cue {
        double s = 0, e = 0;
        int i = 0, x = 0, y = 0, w = 0, h = 0;
    };
    std::vector<Cue> cues;             // in time order
    std::string trackUrl;              // vtt: where the cues come from
    bool ready = true;                 // false: a vtt track not read yet

    // The frame to show at `seconds`.
    Tile at(double seconds) const;
};

class Storyboards {
public:
    Storyboards() = default;
    ~Storyboards() {
        stop();
        if (!keep_) clear();
    }
    Storyboards(const Storyboards &) = delete;
    Storyboards &operator=(const Storyboards &) = delete;

    bool start();
    void stop();                     // joins the thread (the files stay)
    void keepFiles() { keep_ = true; }  // a reload: the next version finds the sheets on disk
    int fd() const { return notify_; }

    // The owner's info (JSON text): reads its storyboards, fetches what's new.
    void set(const std::string &infoJson);
    // A new stream: nothing of the last one stays.
    void clear();
    // On the compositor thread when fd() is readable: true if something new landed.
    bool take();

    // The smallest level that's sharp at `wantPx` wide (else the biggest) among those
    // that can be used now; null if none.
    std::shared_ptr<const Board> pick(double wantPx) const;
    // The sheet's file, "" while it isn't on disk.
    std::string sheetPath(const Board &b, int sheet) const;

private:
    struct Job {
        std::string url;
        bool track = false;
        size_t board = 0;
        uint64_t generation = 0;
    };
    void run();
    void poke();
    bool fetch(const std::string &url, const std::map<std::string, std::string> &headers, std::string *body, const std::string &file);
    std::string fileFor(const std::string &url) const;

    std::thread thread_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    std::vector<std::shared_ptr<Board>> boards_;
    std::vector<std::string> files_;   // on disk for the current stream
    std::string key_;                  // what the boards were made from
    std::string dir_;
    uint64_t generation_ = 0;
    std::atomic<bool> quit_{false}, landed_{false};
    bool keep_ = false;
    int notify_ = -1;
};

}  // namespace stillwater::svc
