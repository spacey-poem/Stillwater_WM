// The media interface (sdk/wit/media.wit, docs/plugins.md "Access"): an app's playback, the tags of
// its audio files, and the system's media player under its name (MPRIS).
//
//   tags      media_tags.cpp: libavformat reads a file through its fd (custom AVIO, so it never
//             opens a path itself); pictures embedded, else the folder's cover.jpg and the like,
//             scaled with Skia
//   scan      a worker thread walks a granted folder from its fd (openat with O_NOFOLLOW below it:
//             never out of it), reads the files that are new or changed, hands results in batches
//   covers    a second worker: pictures for the app (cover-take) and for MPRIS (files in
//             $XDG_RUNTIME_DIR/stillwater/art/<package>/, removed at exit)
//   player    libmpv, audio only. The queue is ours; mpv holds the current item and the next one
//             (gapless), each opened beneath its folder by Folders and handed over as fdclose://N
//   MPRIS     mpris.cpp: org.mpris.MediaPlayer2.sw_<package> with Player and TrackList (the current
//             item and what plays after it), on the main thread's own bus connection
//
// Everything but the two workers runs on the app's thread; the workers only see fds and their own
// queues. Changes reach the app as events (takeEvents: "media:status", "media:queue", "media:scan",
// "media:cover") and MPRIS as property changes (flush).
#pragma once

#include "folders.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace swapp {

class Outside;

struct Tags {
    std::string path, title, artist, album, albumArtist, genre, composer, codec;
    uint32_t year = 0, track = 0, disc = 0, durationMs = 0, bitrate = 0, sampleRate = 0;
    uint64_t size = 0;
    int64_t modified = 0;
    bool hasCover = false;
};

// ---- media_tags.cpp ----
// A file name with an audio extension (mp3, flac, ogg, oga, opus, m4a, m4b, aac, wav, aif(f), wma, ape, wv, mka).
bool isAudioName(const std::string &name);
// Tags of the file open on `fd` (not closed; read with pread, its offset untouched).
bool readTags(int fd, Tags &t, std::string &err);
// The picture of the file on `fd`: its own, else one in its folder `dirFd` (-1: none looked for).
bool readCover(int fd, int dirFd, std::string &bytes, std::string &err);
// Whether folder `dirFd` holds a cover picture (cover.jpg, folder.png, front.jpg...).
bool folderHasCover(int dirFd);
// A folder that holds one disc of an album ("CD1", "Disc 2", "disk_3", "CD 01"): its cover and its
// album are its parent's.
bool isDiscFolder(const std::string &name);
// `bytes` (PNG, JPEG, WebP) scaled to fit `size` px, as JPEG; the bytes unchanged when they fit
// already (or size is 0); "" when they aren't a picture.
std::string scaleCover(const std::string &bytes, uint32_t size);

class Mpris;

class Media {
public:
    struct Hooks {
        std::function<void()> raise;  // MPRIS Raise: show the app (activate again)
        std::function<void()> quit;   // MPRIS Quit
    };
    Media(Folders &folders, const stillwater::plugins::Manifest &m, Outside &outside, Hooks hooks);
    ~Media();

    // One media call (swr_media_op).
    int32_t call(const swr_media_call &c, swr_out *out, swr_out *err);

    // The fds to poll (the workers' and mpv's wakeups, the bus) and how long until the bus wants a
    // call anyway (ms, -1 none); then dispatch() once poll returns, whatever woke it.
    std::vector<int> fds() const;
    int timeoutMs() const;
    void dispatch();
    // MPRIS property changes and signals for what changed since the last flush (once per loop).
    void flush();

    bool playing() const;  // playing now (not paused, not stopped)
    bool active() const;   // something is loaded (playing or paused)

    struct Events {
        bool status = false, queue = false;
        uint32_t statusSerial = 0, queueSerial = 0;
        std::vector<uint32_t> scans, covers, needUrl;
        bool any() const { return status || queue || !scans.empty() || !covers.empty() || !needUrl.empty(); }
    };
    Events takeEvents();
    bool hasEvents() const;

    // For mpris.cpp.
    struct Item {
        std::string folder, path, title, artist, album;
        uint32_t durationMs = 0;
        uint64_t uid = 0;  // stable while it is queued (MPRIS track ids)
        bool isStream = false;
        std::string url, artUrl, cookies;
        std::vector<std::pair<std::string, std::string>> headers;
    };
    const std::vector<Item> &items() const { return items_; }
    int currentIndex() const;                 // -1 none
    std::vector<int> upcoming(size_t n) const; // the indexes that play after the current one, in order
    int indexOf(uint64_t uid) const;
    std::string artUrl(uint64_t uid);          // file:// of its picture once made ("" until then; asks for it)
    int64_t positionUs() const;
    double volume() const { return volume_; }
    bool shuffle() const { return shuffle_; }
    int repeat() const { return repeat_; }     // 0 off, 1 all, 2 one
    const std::string &identity() const { return identity_; }
    const std::string &desktopEntry() const { return desktop_; }
    void play();
    void pause();
    void toggle();
    void stop();
    void next();
    void previous();
    void jump(int index);
    void seekMs(int64_t ms);
    void setVolume(double v);
    void setShuffle(bool on);
    void setRepeat(int mode);
    void raise() { if (hooks_.raise) hooks_.raise(); }
    void quit() { if (hooks_.quit) hooks_.quit(); }

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    Folders &folders_;
    Outside &outside_;  // where streams may come from, and mpv's way there
    Hooks hooks_;
    std::string identity_, desktop_;
    std::vector<Item> items_;
    double volume_ = 1;
    bool shuffle_ = false;
    int repeat_ = 0;

    friend struct Impl;
};

}  // namespace swapp
