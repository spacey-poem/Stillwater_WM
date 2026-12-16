// The app's queue as the system's media player (media.hpp): org.mpris.MediaPlayer2.sw_<package>,
// with MediaPlayer2, Player and TrackList on /org/mpris/MediaPlayer2. Its own user-bus connection,
// processed on the app's thread (Media::fds / dispatch), so the callbacks call Media directly.
//
//   TrackList   the current item and up to 30 that play after it (shuffle and repeat followed), as
//               /org/mpris/MediaPlayer2/Track/<uid>; GoTo plays one; not editable from outside.
//               TrackListReplaced whenever that window changes (the bar's "Up next" listens).
//   presence    the name is held only while the queue has something in it (flush takes and lets it
//               go): an app that only plays video (the system player has its own MPRIS) or hasn't
//               queued anything shows no empty player in the bar.
//   art         mpris:artUrl is a file:// picture made on the cover worker; the metadata changes
//               again once it is there.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct sd_bus;
struct sd_bus_slot;
struct sd_bus_message;

namespace swapp {

class Media;

class Mpris {
public:
    Mpris(Media &media, const std::string &busName);
    ~Mpris();

    int fd() const;
    int timeoutMs() const;
    void process();

    // What changed: emitted at the next flush.
    void statusChanged() { dirtyStatus_ = true; }
    void metadataChanged() { dirtyMetadata_ = true; }
    void volumeChanged() { dirtyVolume_ = true; }
    void trackListChanged() { dirtyTracks_ = true; }
    void seeked(int64_t us) { seekedUs_ = us; }
    void flush();

    // For the vtable callbacks.
    Media &media() { return media_; }
    static std::string trackPath(uint64_t uid);
    std::vector<uint64_t> window() const;  // the TrackList: the current item, then what follows
    int appendMetadata(sd_bus_message *m, int index);

private:
    Media &media_;
    sd_bus *bus_ = nullptr;
    sd_bus_slot *slots_[3] = {};
    std::string base_;  // org.mpris.MediaPlayer2.sw_<package>
    std::string name_;  // the one held now ("" none)
    bool nameRefused_ = false;  // neither name could be had: not asked again each loop
    bool dirtyStatus_ = false, dirtyMetadata_ = false, dirtyVolume_ = false, dirtyTracks_ = false;
    int64_t seekedUs_ = -1;
    std::string lastTracks_;  // what TrackListReplaced last said (and their pictures)
};

}  // namespace swapp
