// The sound of one window, placed: stereo in, stereo for earphones out. No window, no sound server.
//
// The app's left and right are heard from the window's left and right edges, as far apart as the window is wide
// on the screen. Not as two plain sources, though: what both sides have alike (voices, bass) would then reach each
// ear twice, a moment apart, and sound hollow. So a Splitter takes that out, band by band: it is one source at the
// window's middle, and what is left of each side is one at its edge.
//
// Each side goes through the correction, a tone shelf (height), a gain and a low pass (distance); then the Splitter
// (8 ms late); then each of the three has a pair of filters, one per ear. The pair is
// all there is to a direction: measured ears (HRTF, from a SOFA file), or two gains for a plain pan. The room's
// reflections are a fourth pair, for all of it together, from the middle.
// Everything moves in blocks of kBlock samples, each crossfaded from the old filters to the new.
#pragma once

#include "spatial/ears.hpp"

#include <complex>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace audiolab {

constexpr int kRate = 48000, kBlock = 128;
using spatial::Ears, spatial::fft, spatial::Fir, spatial::levelDb, spatial::Pair;

struct Settings {
    bool hrtf = true;       // measured ears; off: a plain left/right pan
    bool flat = true;       // the ears' colour common to every direction taken out: earphones have their own
    bool forward = true;    // what tells ahead from behind, more of it
    bool tone = true;       // brighter up, duller down
    bool distance = true;   // quieter and muffled off the screen
    bool room = true;       // the desk's, walls', floor's and ceiling's reflections, and what comes after
    bool original = false;  // the app's own stereo, untouched: to compare
    float distanceCm = 100, widthCm = 60;  // the screen (16:9) and how far it is
    float wider = 1.5f, taller = 1;        // times the true angle
    float earSize = 1;      // the listener's ears to the measured ones: all they do sits that much lower
    float forwardAmount = 0.5f, roomAmount = 0.6f;
    float toneDb = 5;       // at the top edge; minus that at the bottom
    float farDb = 14;       // how much quieter one whole screen off
    float window = 0.5f;    // the window's width, of the screen's
    float stereo = 1;       // how much of that width the app's stereo takes; 0: mono
    float volume = 0.6f;
};

// Where a window is heard. x, y: its centre in half screens from the screen's, right and up; 1 is an edge.
struct Place {
    float azimuth = 0, elevation = 0;  // degrees, right and up
    float toneDb = 0, gainDb = 0, lowpass = 20000, room = 0;
};
Place placeOf(float x, float y, const Settings &s);

// Stereo in; out what both sides share, and what is left of each: left = shared + onlyLeft, and so the right.
class Splitter {
public:
    Splitter();
    void block(const float *left, const float *right, float *shared, float *onlyLeft, float *onlyRight);

private:
    static constexpr int kSize = 512;
    std::vector<float> in_[2], out_[3], window_;  // out: shared, left, right, still being summed
    std::vector<float> ll_, rr_, lr_, take_;
    std::vector<std::complex<float>> both_, a_;
};

class Engine {
public:
    Engine();
    // Any thread.
    void set(const Settings &s);
    void ears(std::shared_ptr<Ears> e);
    void sound(std::shared_ptr<const std::vector<float>> stereo);  // a loop, L R L R; from its start
    void place(float x, float y, bool jump = false);
    void play(bool on);
    void heard(Pair &pair, Fir &correction, Place &at) const;  // what is in force now, for the picture
    // The sound thread: `frames` is a multiple of kBlock.
    void render(float *out, int frames);

private:
    struct Side {
        std::vector<float> before;
        float lp1 = 0, lp2 = 0, shelf = 0;
    };
    struct Source {
        std::vector<float> history;
        Pair now, next;
        float azimuth = 1e9f, elevation = 1e9f;
    };
    struct Room {
        std::vector<float> line[4];
        size_t at[4]{};
        float damp[4]{};
    };
    void block(float *out);
    void pairFor(float azimuth, float elevation, Pair &out) const;
    void reflections(float azimuth, float elevation, Pair &out) const;

    mutable std::mutex lock_;
    // Under the lock; block() takes a copy.
    Settings want_;
    std::shared_ptr<Ears> wantEars_;
    std::shared_ptr<const std::vector<float>> wantSound_;
    float wantX_ = 0, wantY_ = 0;
    bool jump_ = true, wantPlay_ = true, restart_ = false;
    Pair shown_;
    Fir shownFront_;
    Place shownAt_;

    // The sound thread's.
    Settings set_;
    std::shared_ptr<Ears> ears_;
    std::shared_ptr<const std::vector<float>> sound_;
    size_t cursor_ = 0;
    float x_ = 0, y_ = 0, gate_ = 0, original_ = 0, volume_ = 0;
    Place at_;
    Side sides_[2];
    Splitter split_;
    enum { Shared, Left, Right, Walls };
    Source src_[4];
    float side_ = 0;  // half the stereo's width, in half screens
    Fir front_, nextFront_;
    Room room_;
    int taps_ = 0;
    static constexpr int kFade = 15;  // blocks
    int fade_ = kFade;
};

}  // namespace audiolab
