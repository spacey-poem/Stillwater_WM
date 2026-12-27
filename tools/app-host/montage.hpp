// montage (sdk/wit/montage.wit; docs/plugins.md "Montage"): what an app edits video and sound with. The app gives a timeline,
// montage_graph.* makes one filter graph of it, mpv shows it in this process and ffmpeg saves it in one of its own.
//
//   sources    an open descriptor and what ffprobe says of it. Everything below gets the descriptor, never
//              a path: no name of a person's file is told to the app, and none is looked up twice.
//   strange files  only plain containers are taken (kFormats: nothing that names other files, as playlists do), and only the file
//              protocol, by ffprobe and ffmpeg; mpv may open "swfile://<n>" alone (Player::serveFiles), which refuses a list of other files
//              on the bytes it hands over, not on what ffprobe saw earlier. They run with the app's own network lock (outside.hpp).
//   workers    ffprobe, stills, peaks: a few threads, each waiting for its ffmpeg
//   preview    one mpv for timelines and sources, another (without picture) for `listen`. Frames are drawn into textures here as
//              mpv has them, and handed out once they belong to the position asked for.
//   saving     an ffmpeg and a thread that reads its progress; the file is new (O_EXCL) and goes if it fails
#pragma once

#include "folders.hpp"
#include "montage_graph.hpp"
#include "plugins/draw.hpp"
#include "stillwater/swr.h"
#include "video/player.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace swapp::montage {

class Montage {
public:
    Montage(Folders &folders, stillwater::plugins::draw::Owner &owner);
    ~Montage();

    int64_t call(uint32_t op, uint32_t id, double a, double b, swr_bytes in, swr_out *out);

    std::vector<int> fds() const;  // 3; -1 where there is none
    void dispatch();
    struct Event {
        std::string key;
        bool isBool = false;
        int64_t n = 0;
    };
    std::vector<Event> takeEvents();
    bool hasEvents() const { return !events_.empty(); }
    bool saving() const { return save_ && !save_->told; }  // the process stays for it, without a window

private:
    struct Source {
        int fd = -1;
        bool read = false;
        SourceInfo info;
        std::string why;
        explicit Source(int fd);
        ~Source();
        Source(const Source &) = delete;
        void become(int fd);  // another file in its place
        uint64_t number = 0;  // its own for mpv
        std::string url() const { return "swfile://" + std::to_string(number); }
    };
    using SourceRef = std::shared_ptr<Source>;

    struct Job {
        enum Kind { Probe, Still, Peaks } kind = Probe;
        uint32_t id = 0;  // the source's (Probe) or the ticket
        SourceRef source;
        double seconds = 0, duration = 0;
        int width = 0, height = 0, perSecond = 0;
    };
    struct Result {
        Job job;
        SourceInfo info;
        int picture = -1;       // a picture's own file, as ffmpeg and mpv are given it
        std::string data, why;  // RGBA or peaks; why not
    };
    void work();
    static Result make(const Job &j, const std::atomic<bool> &stop);
    uint32_t queue(Job j);

    // What is shown.
    struct Shown {
        bool graph = false;
        Timeline timeline;
        SourceRef source;                     // !graph
        std::map<uint32_t, SourceRef> uses;   // graph: its sources, held while it is shown
        double from = 0, to = 0;              // !graph: the part that loops
        double base = 0, end = 0;             // graph: where the loaded one starts, and the timeline's end
        int width = 0, height = 0;            // the picture's
    };
    bool startPlayer(std::string &why);
    void load(double at);
    void seekTo(double seconds);
    void seekDone();
    void play();
    void pause();
    void hide();
    void drainPreview();
    void drawFrame();
    void unlisten();
    int64_t frame(swr_out *out);
    Lookup lookup() const;
    std::string timelineOf(const stillwater::json::Value &v, Timeline &t, std::map<uint32_t, SourceRef> &uses) const;
    void tell(const std::string &key, int64_t n);
    void tellBool(const std::string &key, bool yes);

    struct Save {
        std::string folder, path;
        double total = 0;
        std::atomic<double> done{0};
        std::atomic<bool> stop{false}, over{false};
        std::string error;  // once over
        bool told = false;
        std::thread thread;
        ~Save();
    };
    int64_t save(uint32_t container, const stillwater::json::Value &v, std::string &why);

    Folders &folders_;
    stillwater::plugins::draw::Owner &owner_;
    std::map<uint32_t, SourceRef> sources_;
    uint32_t next_ = 1;
    std::map<uint32_t, Result> results_;
    std::set<uint32_t> forgotten_;

    int wake_ = -1;
    std::mutex lock_;
    std::condition_variable more_;
    std::deque<Job> jobs_;
    std::deque<Result> finished_;
    std::atomic<bool> stop_{false};
    std::vector<std::thread> workers_;

    std::unique_ptr<stillwater::video::Player> player_, listener_;
    std::unique_ptr<Shown> shown_;
    double position_ = 0, pending_ = -1;
    bool seeking_ = false, wantPlay_ = false, muted_ = false, listening_ = false;
    std::string error_;
    struct Texture {
        uint32_t tex = 0, fbo = 0;
        int w = 0, h = 0;
    } textures_[2];
    int back_ = 0;
    bool backNew_ = false;  // drawn since the load or seek, not yet shown
    sk_sp<SkImage> image_;

    std::unique_ptr<Save> save_;
    std::vector<Event> events_;
    int64_t serial_ = 0;
};

}  // namespace swapp::montage
