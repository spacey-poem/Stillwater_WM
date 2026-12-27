// Someone's measured ears (HRTF): what each ear gets of a sound from a direction. Shared by stillwater-spatial and tools/audio-lab.
#pragma once

#include <complex>
#include <memory>
#include <string>
#include <vector>

namespace spatial {

constexpr const char *kUsualEars = "/usr/share/libmysofa/default.sofa";  // libmysofa's own: MIT's KEMAR head
constexpr int kFrontTaps = 384;                                          // of Ears::correction

using Fir = std::vector<float>;
struct Pair {
    Fir l, r;
};

// Someone's measured ears: a SOFA file, read by the system's libmysofa.
class Ears {
public:
    static std::shared_ptr<Ears> open(const std::string &path, std::string &error, int rate = 48000);
    ~Ears();
    // Not from two threads at once (libmysofa keeps scratch space).
    void at(float azimuth, float elevation, Pair &out, float size = 1) const;
    int taps() const { return taps_; }
    // Minimum phase: undoes what these ears do to sound from all around (`flat`), and adds `forward` times
    // what they do to sound from ahead over sound from behind.
    Fir correction(bool flat, float forward, float size = 1) const;
    // The same for a screen: sound from up to `side` degrees to either side keeps no more than `most` dB of the colour the ears
    // (and `forward`) give it. What differs between the ears, so where it comes from, stays.
    // The bass is what it was: these filters lack what the measuring loudspeaker did. 2048 long: only good multiplied with an ear's, then cut.
    Fir gentle(float forward, float most, int side) const;
    std::string name;

private:
    void *easy_ = nullptr;
    int raw_ = 0, taps_ = 0, rate_ = 48000;
    mutable Fir a_, b_;
    std::vector<float> around_, ahead_;  // log levels by frequency: everywhere's mean; ahead less behind
};

void fft(std::vector<std::complex<float>> &v, bool inverse = false);
// A filter's level in dB at a frequency.
float levelDb(const Fir &f, float hz, int rate = 48000);

}  // namespace spatial
