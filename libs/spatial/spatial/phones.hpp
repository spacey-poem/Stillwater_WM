// A window's sound for headphones, cheap enough to run all day: stereo in, stereo out, 512 samples (11 ms) later.
//
// What tools/audio-lab tried out, without height: the app's left and right come from the window's left and right edges, what both
// have alike from its middle, on a screen 100 cm away in a room. The lab does it with long filters, sample by sample; here
// all of it is done in one go on the spectrum of short overlapping frames:
//
//     512 samples, faded in and out -> FFT (1024) -> split band by band -> times the ears' spectra -> FFT back, added up
//
// A frame a hop of 128. As frames overlap, a window that moves only means that the next frame has other spectra: they
// fade into one another by themselves. The room's first reflections come later than a frame is long, so they are cut in parts, each
// multiplied with the frame of that long ago; what comes after them is four delays fed back into one another.
//
// Nothing here allocates or waits once made: process() is for the sound thread. Tables is made elsewhere, once a rate.
#pragma once

#include "ears.hpp"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace spatial {

constexpr int kHop = 128, kFrame = 512, kFft = 1024, kHalf = kFft / 2 + 1;

struct Spectrum {
    alignas(32) float re[kHalf]{}, im[kHalf]{};
};

// What the ears and the room do to a sound from each direction a screen has.
class Tables {
public:
    // Reads the ears with the system's libmysofa. Takes a moment (a tenth of a second): not on the sound thread.
    static std::unique_ptr<Tables> make(int rate, std::string &error, const std::string &ears = kUsualEars);
    static constexpr int kSide = 30, kParts = 3;  // degrees to each side, a spectrum each; of the reflections every other
    using Both = std::array<Spectrum, 2>;         // left ear, right ear
    std::vector<Both> direct;                     // [degrees + kSide]
    std::vector<std::array<Both, kParts>> walls;  // [(degrees + kSide) / 2]
    int rate = 48000;
};

struct Heard {
    float left = -1, right = 1, quieter = 0;  // the window's edges (-1, 1: the screen's), dB
    float room = 0.6f;                        // 0..1
};

class Phones {
public:
    Phones();
    void reset();  // as if nothing had been played, and at its place at once
    void process(const Tables &t, const Heard &to, const float *l, const float *r, float *outL, float *outR, int n);
    static constexpr int kLate = kFrame;  // samples

private:
    static constexpr int kBack = (Tables::kParts - 1) * (kFrame / kHop) + 1;  // frames kept for the reflections
    void hop(const Tables &t, const Heard &to);
    void aim(const Tables &t);

    float in_[2][kFrame]{}, next_[2][kHop]{}, out_[2][kHop]{};
    float sum_[2][kFft]{};
    int fill_ = 0, silent_ = 0;
    bool jump_ = true;
    Heard at_;
    const Tables *aimedWith_ = nullptr;
    Heard aimedAt_;
    float cut_ = 1;
    enum { Shared, Left, Right };
    Tables::Both ears_[3];
    std::array<Tables::Both, Tables::kParts> walls_;
    Spectrum past_[kBack];
    int now_ = 0;
    float ll_[kHalf]{}, rr_[kHalf]{}, lr_[kHalf]{};
    std::vector<float> line_[4];
    size_t lineAt_[4]{};
    float damp_[4]{}, limit_ = 1;
};

}  // namespace spatial
