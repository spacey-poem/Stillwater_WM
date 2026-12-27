#include "ears.hpp"

#include <algorithm>
#include <cmath>
#include <dlfcn.h>

namespace spatial {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr size_t kBins = 4096;

// libmysofa's few calls (its headers are a package of their own). The handle is never looked into.
struct Sofa {
    void *(*open)(const char *, float rate, int *taps, int *err) = nullptr;
    void (*filter)(void *, float x, float y, float z, float *l, float *r, float *delayL, float *delayR) = nullptr;
    void (*close)(void *) = nullptr;
    bool ok = false;
};
const Sofa &sofa() {
    static const Sofa s = [] {
        Sofa f;
        if (void *lib = dlopen("libmysofa.so.1", RTLD_NOW | RTLD_LOCAL)) {
            f.open = reinterpret_cast<decltype(f.open)>(dlsym(lib, "mysofa_open"));
            f.filter = reinterpret_cast<decltype(f.filter)>(dlsym(lib, "mysofa_getfilter_float"));
            f.close = reinterpret_cast<decltype(f.close)>(dlsym(lib, "mysofa_close"));
            f.ok = f.open && f.filter && f.close;
        }
        return f;
    }();
    return s;
}

float db(float v) { return std::pow(10.f, v / 20.f); }

// A pair's power by frequency (both ears' mean).
std::vector<float> powerOf(const Pair &pair, int rate, float lowest = 150) {
    std::vector<std::complex<float>> l(kBins), r(kBins);
    for (size_t i = 0; i < pair.l.size() && i < kBins; ++i) l[i] = pair.l[i], r[i] = pair.r[i];
    fft(l), fft(r);
    std::vector<float> power(kBins / 2 + 1);
    for (size_t i = 0; i < power.size(); ++i) power[i] = (std::norm(l[i]) + std::norm(r[i])) / 2;
    // Below 150 Hz the measuring loudspeaker gives out, not the ears.
    const size_t low = size_t(lowest * kBins / float(rate)) + 1;
    for (size_t i = 0; i < low; ++i) power[i] = power[low];
    return power;
}

// Its natural log level, smoothed over `width` (a frequency ratio) each way.
std::vector<float> smoothLog(const std::vector<float> &power, float width) {
    std::vector<float> out(power.size());
    for (size_t i = 0; i < power.size(); ++i) {
        const size_t a = size_t(float(i) / width), b = std::min(power.size() - 1, size_t(float(i) * width) + 1);
        float sum = 0;
        for (size_t k = a; k <= b; ++k) sum += power[k];
        out[i] = 0.5f * std::log(sum / float(b - a + 1) + 1e-12f);
    }
    return out;
}

// The minimum-phase filter with these log levels: fold the cepstrum onto positive time.
Fir minimumPhase(const std::vector<float> &want, int taps = kFrontTaps) {
    std::vector<std::complex<float>> c(kBins);
    for (size_t i = 0; i < kBins; ++i) c[i] = want[i <= kBins / 2 ? i : kBins - i];
    fft(c, true);
    for (size_t i = 1; i < kBins / 2; ++i) c[i] *= 2.f, c[kBins - i] = 0;
    fft(c);
    for (auto &v : c) v = std::exp(v);
    fft(c, true);
    Fir out(size_t(taps), 0.f);
    for (int i = 0; i < taps; ++i) {
        const int tail = i - taps * 3 / 4;
        out[size_t(i)] = c[size_t(i)].real() * (tail > 0 ? 0.5f + 0.5f * std::cos(kPi * float(tail) / float(taps / 4)) : 1.f);
    }
    return out;
}

}  // namespace

void fft(std::vector<std::complex<float>> &v, bool inverse) {
    const size_t n = v.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(v[i], v[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = (inverse ? 2 : -2) * 3.14159265358979323846 / double(len);
        for (size_t k = 0; k < len / 2; ++k) {
            const std::complex<float> w(float(std::cos(angle * double(k))), float(std::sin(angle * double(k))));
            for (size_t i = k; i < n; i += len) {
                const auto a = v[i], b = v[i + len / 2] * w;
                v[i] = a + b, v[i + len / 2] = a - b;
            }
        }
    }
    if (inverse)
        for (auto &x : v) x /= float(n);
}

float levelDb(const Fir &f, float hz, int rate) {
    double re = 0, im = 0;
    for (size_t i = 0; i < f.size(); ++i) {
        const double a = 2 * 3.14159265358979323846 * double(hz) / rate * double(i);
        re += f[i] * std::cos(a), im -= f[i] * std::sin(a);
    }
    return float(10 * std::log10(re * re + im * im + 1e-12));
}

std::shared_ptr<Ears> Ears::open(const std::string &path, std::string &error, int rate) {
    if (!sofa().ok) return error = "libmysofa.so.1 isn't installed", nullptr;
    int err = 0;
    auto e = std::make_shared<Ears>();
    e->rate_ = rate;
    e->easy_ = sofa().open(path.c_str(), float(rate), &e->raw_, &err);
    if (!e->easy_ || e->raw_ < 8 || e->raw_ > 8192) return error = path + ": not a SOFA file of ears (libmysofa says " + std::to_string(err) + ")", nullptr;
    e->taps_ = e->raw_ * 5 / 4 + 100;  // room for a delay between the ears that the file keeps apart
    e->a_.resize(size_t(e->raw_)), e->b_.resize(size_t(e->raw_));
    const size_t slash = path.rfind('/'), from = slash == std::string::npos ? 0 : slash + 1;
    e->name = path.substr(from, path.rfind(".sofa") > from ? path.rfind(".sofa") - from : std::string::npos);
    Pair p;
    std::vector<float> mean(kBins / 2 + 1);
    float weights = 0;
    for (int el = -40; el <= 80; el += 20)
        for (int az = -180; az < 180; az += 20) {
            const float weight = std::cos(float(el) * kPi / 180);
            e->at(float(az), float(el), p);
            const auto power = powerOf(p, rate);
            for (size_t i = 0; i < mean.size(); ++i) mean[i] += power[i] * weight;
            weights += weight;
        }
    for (float &v : mean) v /= weights;
    e->around_ = smoothLog(mean, 1.06f);
    e->at(0, 0, p);
    e->ahead_ = smoothLog(powerOf(p, rate), 1.12f);
    e->at(180, 0, p);
    const auto behind = smoothLog(powerOf(p, rate), 1.12f);
    // Its shape only: more of it must not be louder, or louder would pass for in front.
    double level = 0, count = 0;
    for (size_t i = 0; i < behind.size(); ++i) {
        e->ahead_[i] -= behind[i];
        const float hz = float(i) * float(rate) / kBins;
        if (hz > 200 && hz < 12000) level += e->ahead_[i] / hz, count += 1 / hz;
    }
    for (float &v : e->ahead_) v -= float(level / count);
    return e;
}

Ears::~Ears() {
    if (easy_) sofa().close(easy_);
}

Fir Ears::correction(bool flat, float forward, float size) const {
    std::vector<float> want(around_.size());
    for (size_t i = 0; i < want.size(); ++i) {
        const size_t from = std::min(want.size() - 1, size_t(std::lround(float(i) * size)));
        want[i] = std::clamp((flat ? -around_[from] : 0.f) + forward * ahead_[from], std::log(db(-15)), std::log(db(15)));
    }
    return minimumPhase(want);
}

Fir Ears::gentle(float forward, float most, int side) const {
    std::vector<float> mean(around_.size());
    Pair p;
    int count = 0;
    for (int az = -side; az <= side; az += 3, ++count) {
        at(float(az), 0, p);
        const auto power = powerOf(p, rate_, 45);
        for (size_t i = 0; i < mean.size(); ++i) mean[i] += power[i];
    }
    for (float &v : mean) v /= float(count);
    std::vector<float> want = smoothLog(mean, 1.04f);
    const float m = std::log(db(most));
    for (size_t i = 0; i < want.size(); ++i) {
        const float much = std::clamp(float(i) * float(rate_) / float(kBins) / 400 - 0.5f, 0.f, 1.f);  // none to the bass: ears do nothing there
        want[i] = std::clamp(much * std::clamp(want[i] - around_[i] + forward * ahead_[i], -m, m) - want[i], std::log(db(-18)), std::log(db(24)));
    }
    return minimumPhase(want, int(kBins / 2));
}

void Ears::at(float azimuth, float elevation, Pair &out, float size) const {
    const float a = azimuth * kPi / 180, e = elevation * kPi / 180, far = 1.4f;
    float delay[2]{};
    // SOFA's axes: ahead, left, up.
    sofa().filter(easy_, far * std::cos(e) * std::cos(a), -far * std::cos(e) * std::sin(a), far * std::sin(e), a_.data(), b_.data(), &delay[0], &delay[1]);
    auto put = [&](const Fir &in, float seconds, Fir &to) {
        to.assign(size_t(taps_), 0.f);
        const float d = std::clamp(seconds * float(rate_), 0.f, 94.f);
        const int whole = int(d);
        const float part = d - float(whole);
        if (size != 1) {  // larger ears: the same, slower. Between samples by a cubic
            auto x = [&](int i) { return i >= 0 && i < raw_ ? in[size_t(i)] : 0.f; };
            for (int i = 0; i + whole + 1 < taps_; ++i) {
                const float p = float(i) / size, t = p - std::floor(p);
                const int k = int(p);
                if (k > raw_) break;
                const float a = x(k - 1), b = x(k), c = x(k + 1), d2 = x(k + 2);
                const float v = (b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d2 + t * (3 * (b - c) + d2 - a)))) / size;
                to[size_t(i + whole)] += v * (1 - part), to[size_t(i + whole + 1)] += v * part;
            }
            return;
        }
        for (int i = 0; i < raw_; ++i) to[size_t(i + whole)] += in[size_t(i)] * (1 - part), to[size_t(i + whole + 1)] += in[size_t(i)] * part;
    };
    put(a_, delay[0], out.l), put(b_, delay[1], out.r);
}

}  // namespace spatial
