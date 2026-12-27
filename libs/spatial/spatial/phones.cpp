#include "phones.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spatial {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kDistance = 1.f;                      // metres to the screen
constexpr float kHalfScreen = 0.3f, kWider = 1.5f;    // of it; times the true angle: what the lab's listener could tell apart
constexpr float kForward = 0.5f;                      // of what tells ahead from behind
constexpr float kColour = 3;                           // dB, at most: it's a cue, the music stays the music
constexpr float kUsualRoom = 0.6f;
constexpr int kTaps = kFft - kFrame;                  // a filter's, for a frame and its ringing to fit

float degreesAt(float x) { return std::atan(kHalfScreen * x / kDistance) * 180 / kPi * kWider; }

// 1024 points, radix 4 (Stockham's: no reordering), real and imaginary parts apart so the inner loops are SIMD.
struct Fft {
    float wr[5][3][kFft / 4], wi[5][3][kFft / 4];
    Fft() {
        for (int stage = 0, n = kFft; n > 1; n /= 4, ++stage)
            for (int k = 0; k < 3; ++k)
                for (int p = 0; p < n / 4; ++p) {
                    const double a = -2 * 3.14159265358979323846 * p * (k + 1) / n;
                    wr[stage][k][p] = float(std::cos(a)), wi[stage][k][p] = float(std::sin(a));
                }
    }
    // In place. The way back is the same with re and im swapped (and a 1024th of it).
    void run(float *re, float *im) const {
        alignas(32) float tr[kFft], ti[kFft];
        float *xr = re, *xi = im, *yr = tr, *yi = ti;
        for (int stage = 0, n = kFft, s = 1; n > 1; n /= 4, s *= 4, ++stage) {
            const int m = n / 4;
            for (int p = 0; p < m; ++p) {
                const float r1 = wr[stage][0][p], i1 = wi[stage][0][p], r2 = wr[stage][1][p], i2 = wi[stage][1][p], r3 = wr[stage][2][p], i3 = wi[stage][2][p];
                const float *ar = xr + s * p, *ai = xi + s * p, *br = ar + s * m, *bi = ai + s * m, *cr = br + s * m, *ci = bi + s * m, *dr = cr + s * m, *di = ci + s * m;
                float *__restrict o0r = yr + s * 4 * p, *__restrict o0i = yi + s * 4 * p;
#pragma GCC ivdep
                for (int q = 0; q < s; ++q) {
                    const float pr = ar[q] + cr[q], pi = ai[q] + ci[q], mr = ar[q] - cr[q], mi = ai[q] - ci[q];
                    const float sr = br[q] + dr[q], si = bi[q] + di[q], jr = -(bi[q] - di[q]), ji = br[q] - dr[q];
                    const float ur = mr - jr, ui = mi - ji, vr = pr - sr, vi = pi - si, zr = mr + jr, zi = mi + ji;
                    o0r[q] = pr + sr, o0i[q] = pi + si;
                    o0r[q + s] = ur * r1 - ui * i1, o0i[q + s] = ur * i1 + ui * r1;
                    o0r[q + 2 * s] = vr * r2 - vi * i2, o0i[q + 2 * s] = vr * i2 + vi * r2;
                    o0r[q + 3 * s] = zr * r3 - zi * i3, o0i[q + 3 * s] = zr * i3 + zi * r3;
                }
            }
            std::swap(xr, yr), std::swap(xi, yi);
        }
        if (xr != re) std::memcpy(re, xr, sizeof tr), std::memcpy(im, xi, sizeof ti);
    }
};
const Fft &transform() {
    static const Fft f;
    return f;
}

struct Window {
    float w[kFrame];
    Window() {
        for (int i = 0; i < kFrame; ++i) w[i] = 0.25f * (1 - std::cos(2 * kPi * (float(i) + 0.5f) / kFrame));  // the four a sample is in: 1
    }
};
const Window &window() {
    static const Window w;
    return w;
}

// to += a * h
void addTimes(const Spectrum &a, const Spectrum &h, float *__restrict re, float *__restrict im) {
    for (int k = 0; k < kHalf; ++k) re[k] += a.re[k] * h.re[k] - a.im[k] * h.im[k], im[k] += a.re[k] * h.im[k] + a.im[k] * h.re[k];
}

using Long = std::vector<std::complex<float>>;
constexpr size_t kLong = 4096;

// `taps` of f, times `front` (a spectrum of kLong), its end faded out.
Fir shaped(const Fir &f, const Long &front, size_t taps) {
    Long v(kLong);
    for (size_t i = 0; i < f.size() && i < kLong; ++i) v[i] = f[i];
    fft(v);
    for (size_t i = 0; i < kLong; ++i) v[i] *= front[i];
    fft(v, true);
    Fir out(taps);
    const size_t fade = 64;
    for (size_t i = 0; i < taps; ++i) out[i] = v[i].real() * (i + fade < taps ? 1.f : 0.5f + 0.5f * std::cos(kPi * (float(i + fade - taps) + 1) / float(fade)));
    return out;
}

void spectrumOf(const float *taps, size_t n, Spectrum &out) {
    alignas(32) float re[kFft]{}, im[kFft]{};
    std::memcpy(re, taps, n * sizeof(float));
    transform().run(re, im);
    std::memcpy(out.re, re, sizeof out.re), std::memcpy(out.im, im, sizeof out.im);
}

// The lowest octaves: too slow for a filter this long, and nothing ears change. As strong and as late as just above.
void deepen(Spectrum &s, int rate) {
    const int at = int(140.f * kFft / float(rate)) + 1;
    const float level = std::hypot(s.re[at], s.im[at]), phase = std::atan2(s.im[at], s.re[at]) / float(at);
    for (int k = 0; k < at; ++k) s.re[k] = level * std::cos(phase * float(k)), s.im[k] = level * std::sin(phase * float(k));
}

// First reflections: the source mirrored in each surface, heard from where its mirror image is, later and duller. The listener's
// head is at 0; metres right, ahead, up.
Pair reflections(const Ears &ears, float azimuth, int rate) {
    const float a = azimuth * kPi / 180, d = kDistance, at[3] = {d * std::sin(a), d * std::cos(a), 0};
    struct Wall {
        int axis;
        float where, keeps;
    };
    const Wall walls[] = {{2, -0.45f, 0.5f}, {2, -1.2f, 0.45f}, {2, 1.3f, 0.7f}, {0, -1.7f, 0.7f}, {0, 2.3f, 0.7f}, {1, d + 0.5f, 0.7f}, {1, -2.4f, 0.6f}};  // desk, floor, ceiling, left, right, front, back
    Pair out, one;
    out.l.assign(size_t(kTaps * Tables::kParts), 0.f), out.r = out.l;
    for (const Wall &w : walls) {
        float m[3] = {at[0], at[1], at[2]};
        m[w.axis] = 2 * w.where - m[w.axis];
        const float far = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), late = (far - d) / 343 * float(rate);
        ears.at(std::atan2(m[0], m[1]) * 180 / kPi, std::asin(std::clamp(m[2] / far, -1.f, 1.f)) * 180 / kPi, one);
        const size_t whole = size_t(late);
        const float part = late - float(whole), gain = w.keeps * d / far * 1.6f;
        for (int ear = 0; ear < 2; ++ear) {
            const Fir &in = ear ? one.r : one.l;
            Fir &to = ear ? out.r : out.l;
            float dull = 0;
            for (size_t i = 0; i < in.size() && i + whole + 1 < to.size(); ++i) {
                dull += (in[i] - dull) * 0.6f;
                to[i + whole] += dull * gain * (1 - part), to[i + whole + 1] += dull * gain * part;
            }
        }
    }
    return out;
}

}  // namespace

std::unique_ptr<Tables> Tables::make(int rate, std::string &error, const std::string &path) {
    if (rate < 16000 || rate > 200000) return error = "no sound at " + std::to_string(rate) + " Hz", nullptr;
    const auto ears = Ears::open(path, error, rate);
    if (!ears) return nullptr;
    auto t = std::make_unique<Tables>();
    t->rate = rate;
    Long front(kLong);
    const Fir correction = ears->gentle(kForward, kColour, 27);
    std::copy(correction.begin(), correction.end(), front.begin());
    fft(front);
    t->direct.resize(size_t(2 * kSide + 1)), t->walls.resize(size_t(kSide + 1));
    Pair p;
    for (int az = -kSide; az <= kSide; ++az) {
        ears->at(float(az), 0, p);
        for (int ear = 0; ear < 2; ++ear) {
            Spectrum &to = t->direct[size_t(az + kSide)][size_t(ear)];
            spectrumOf(shaped(ear ? p.r : p.l, front, size_t(kTaps)).data(), size_t(kTaps), to), deepen(to, rate);
        }
        if ((az + kSide) % 2) continue;
        p = reflections(*ears, float(az), rate);
        for (int ear = 0; ear < 2; ++ear) {
            const Fir f = shaped(ear ? p.r : p.l, front, size_t(kTaps * kParts));
            for (int part = 0; part < kParts; ++part) spectrumOf(f.data() + part * kTaps, size_t(kTaps), t->walls[size_t((az + kSide) / 2)][size_t(part)][size_t(ear)]);
        }
    }
    // As loud as the app over the headphones by itself: straight ahead, each octave counting the same.
    double power = 0, weight = 0;
    for (int k = 1; k < kHalf; ++k) {
        const double hz = double(k) * rate / kFft;
        if (hz < 40 || hz > 10000) continue;
        for (int ear = 0; ear < 2; ++ear) {
            const Spectrum &h = t->direct[kSide][size_t(ear)];
            power += (h.re[k] * h.re[k] + h.im[k] * h.im[k]) / hz / 2;
            for (const Both &w : t->walls[kSide / 2]) power += kUsualRoom * kUsualRoom * (w[size_t(ear)].re[k] * w[size_t(ear)].re[k] + w[size_t(ear)].im[k] * w[size_t(ear)].im[k]) / hz / 2;
        }
        weight += 1 / hz;
    }
    const float level = float(std::sqrt(weight / power));
    auto scale = [&](Spectrum &s) { for (int k = 0; k < kHalf; ++k) s.re[k] *= level, s.im[k] *= level; };
    for (Both &b : t->direct) scale(b[0]), scale(b[1]);
    for (auto &w : t->walls)
        for (Both &b : w) scale(b[0]), scale(b[1]);
    return t;
}

Phones::Phones() {
    static const int lengths[4] = {1433, 1601, 1867, 2053};
    for (int i = 0; i < 4; ++i) line_[i].assign(size_t(lengths[i]), 0.f);
    transform(), window();  // made here, not on the sound thread
}

void Phones::reset() {
    std::memset(in_, 0, sizeof in_), std::memset(next_, 0, sizeof next_), std::memset(out_, 0, sizeof out_), std::memset(sum_, 0, sizeof sum_);
    std::memset(ll_, 0, sizeof ll_), std::memset(rr_, 0, sizeof rr_), std::memset(lr_, 0, sizeof lr_), std::memset(damp_, 0, sizeof damp_);
    for (Spectrum &s : past_) s = {};
    for (auto &l : line_) std::fill(l.begin(), l.end(), 0.f);
    fill_ = silent_ = 0, jump_ = true, limit_ = 1;
}

// The spectra for where it is now: between the two nearest directions, with the loudness and the dullness of being away.
void Phones::aim(const Tables &t) {
    if (aimedWith_ == &t && at_.left == aimedAt_.left && at_.right == aimedAt_.right && at_.quieter == aimedAt_.quieter && at_.room == aimedAt_.room) return;
    aimedWith_ = &t, aimedAt_ = at_;
    const float gain = std::pow(10.f, -at_.quieter / 20);
    // Away, a little duller too: a low pass, 10 kHz at 6 dB.
    alignas(32) float gr[kHalf], gi[kHalf];
    const float a = at_.quieter > 0.01f ? 1 - std::exp(-2 * kPi * std::min(60000 / at_.quieter / float(t.rate), 4.f)) : 1;
    cut_ = a;
    for (int k = 0; k < kHalf; ++k) {
        const float w = 2 * kPi * float(k) / kFft, dr = 1 - (1 - a) * std::cos(w), di = (1 - a) * std::sin(w), n = dr * dr + di * di;
        gr[k] = gain * a * dr / n, gi[k] = -gain * a * di / n;
    }
    auto between = [&](const Spectrum &p, const Spectrum &q, float f, float level, Spectrum &__restrict o) {
        for (int k = 0; k < kHalf; ++k) {
            const float re = (p.re[k] + (q.re[k] - p.re[k]) * f) * level, im = (p.im[k] + (q.im[k] - p.im[k]) * f) * level;
            o.re[k] = re * gr[k] - im * gi[k], o.im[k] = re * gi[k] + im * gr[k];
        }
    };
    const float mid = (at_.left + at_.right) / 2, side = (at_.right - at_.left) / 2;
    // A side alone is as loud as it was over the app's own headphones; side by side they are one source again, and it is half of that.
    const float edge = 0.5f + 0.2071f * std::clamp(side / 0.2f, 0.f, 1.f);
    const float x[3] = {mid, at_.left, at_.right};
    for (int s = 0; s < 3; ++s) {
        const float d = std::clamp(degreesAt(x[s]), -float(Tables::kSide), float(Tables::kSide)) + Tables::kSide;
        const size_t i = std::min(size_t(d), size_t(2 * Tables::kSide - 1));
        for (size_t ear = 0; ear < 2; ++ear) between(t.direct[i][ear], t.direct[i + 1][ear], d - float(i), s == Shared ? 1.f : edge, ears_[s][ear]);
    }
    const float d = (std::clamp(degreesAt(mid), -float(Tables::kSide), float(Tables::kSide)) + Tables::kSide) / 2;
    const size_t i = std::min(size_t(d), size_t(Tables::kSide - 1));
    for (size_t part = 0; part < Tables::kParts; ++part)
        for (size_t ear = 0; ear < 2; ++ear) between(t.walls[i][part][ear], t.walls[i + 1][part][ear], d - float(i), at_.room, walls_[part][ear]);
}

void Phones::hop(const Tables &t, const Heard &to) {
    // It glides (25 ms): the window's steps are frames, the ear hears them.
    const float glide = jump_ ? 1 : 1 - std::exp(-float(kHop) / (0.025f * float(t.rate)));
    jump_ = false;
    auto go = [glide](float &now, float want, float near) { now += (want - now) * glide; if (std::fabs(want - now) < near) now = want; };
    go(at_.left, to.left, 1e-3f), go(at_.right, to.right, 1e-3f), go(at_.quieter, to.quieter, 0.02f), go(at_.room, to.room, 1e-3f);

    float most = 0;
    for (int c = 0; c < 2; ++c) {
        std::memmove(in_[c], in_[c] + kHop, (kFrame - kHop) * sizeof(float));
        std::memcpy(in_[c] + kFrame - kHop, next_[c], sizeof next_[c]);
        for (int i = 0; i < kHop; ++i) most = std::max(most, std::fabs(next_[c][i]));
    }
    silent_ = most > 1e-6f ? 0 : silent_ + 1;
    if (silent_ > 600) {  // more than a second of nothing: the room is quiet too
        std::memset(out_, 0, sizeof out_);
        return;
    }
    aim(t);

    alignas(32) float re[kFft]{}, im[kFft]{};
    const float *w = window().w;
    for (int i = 0; i < kFrame; ++i) re[i] = in_[0][i] * w[i], im[i] = in_[1][i] * w[i];
    transform().run(re, im);  // both sides in one: a real signal's halves mirror each other
    Spectrum l, r, shared;
    for (int k = 0; k < kHalf; ++k) {
        const int m = (kFft - k) & (kFft - 1);
        l.re[k] = (re[k] + re[m]) / 2, l.im[k] = (im[k] - im[m]) / 2;
        r.re[k] = (im[k] + im[m]) / 2, r.im[k] = (re[m] - re[k]) / 2;
    }
    // What both have alike, band by band: 1: the same, as loud; 0: nothing in common, or on one side.
    const float ease = 1 - std::exp(-float(kHop) / (0.02f * float(t.rate)));
    alignas(32) float power[kHalf], alike[kHalf], take[kHalf];
    for (int k = 0; k < kHalf; ++k) {
        ll_[k] += (l.re[k] * l.re[k] + l.im[k] * l.im[k] - ll_[k]) * ease + 1e-20f;
        rr_[k] += (r.re[k] * r.re[k] + r.im[k] * r.im[k] - rr_[k]) * ease + 1e-20f;
        lr_[k] += (l.re[k] * r.re[k] + l.im[k] * r.im[k] - lr_[k]) * ease + 1e-20f;
        power[k] = ll_[k] + rr_[k], alike[k] = 2 * lr_[k];
    }
    for (int k = 0; k < kHalf; ++k) {
        float p = 1e-12f, a = 0;
        for (int i = std::max(0, k - 2); i <= std::min(kHalf - 1, k + 2); ++i) p += power[i], a += alike[i];
        take[k] = std::clamp(a / p, 0.f, 1.f);
    }
    const float side = (at_.right - at_.left) / 2, edge = 0.5f + 0.2071f * std::clamp(side / 0.2f, 0.f, 1.f);
    now_ = (now_ + 1) % kBack;
    Spectrum &all = past_[now_];  // for the room, from the middle
    for (int k = 0; k < kHalf; ++k) {
        shared.re[k] = (l.re[k] + r.re[k]) / 2 * take[k], shared.im[k] = (l.im[k] + r.im[k]) / 2 * take[k];
        l.re[k] -= shared.re[k], l.im[k] -= shared.im[k], r.re[k] -= shared.re[k], r.im[k] -= shared.im[k];
        all.re[k] = shared.re[k] + edge * (l.re[k] + r.re[k]), all.im[k] = shared.im[k] + edge * (l.im[k] + r.im[k]);
    }
    Spectrum ear[2];
    for (size_t e = 0; e < 2; ++e) {
        addTimes(shared, ears_[Shared][e], ear[e].re, ear[e].im);
        addTimes(l, ears_[Left][e], ear[e].re, ear[e].im);
        addTimes(r, ears_[Right][e], ear[e].re, ear[e].im);
        if (at_.room > 0)
            for (int part = 0; part < Tables::kParts; ++part) addTimes(past_[(now_ + kBack - part * (kFrame / kHop)) % kBack], walls_[size_t(part)][e], ear[e].re, ear[e].im);
    }
    // Both ears back in one, too.
    for (int k = 0; k < kHalf; ++k) {
        const float lr = ear[0].re[k], li = ear[0].im[k], rr = ear[1].re[k], ri = ear[1].im[k];
        re[k] = lr - ri, im[k] = li + rr;
        if (k && k < kFft / 2) re[kFft - k] = lr + ri, im[kFft - k] = rr - li;
    }
    transform().run(im, re);  // swapped: the way back
    for (int i = 0; i < kFft; ++i) sum_[0][i] += re[i] / kFft, sum_[1][i] += im[i] / kFft;

    // What comes after the first reflections: four delays fed back into one another, duller each time round.
    const float wet = 0.3f * at_.room * std::pow(10.f, -at_.quieter / 20);
    float peak = 0;
    for (int i = 0; i < kHop; ++i) {
        float o[4], sum = 0;
        for (int k = 0; k < 4; ++k) {
            damp_[k] += (line_[k][lineAt_[k]] - damp_[k]) * 0.45f;
            sum += o[k] = damp_[k];
        }
        for (int k = 0; k < 4; ++k) {
            line_[k][lineAt_[k]] = in_[k & 1][i] * wet + 0.6f * (o[k] - sum / 2) + 1e-18f;
            if (++lineAt_[k] == line_[k].size()) lineAt_[k] = 0;
        }
        sum_[0][i] += o[0] + o[2], sum_[1][i] += o[1] + o[3];
        peak = std::max({peak, std::fabs(sum_[0][i]), std::fabs(sum_[1][i])});
    }
    // Loud apps are at full scale already, and ears add: turned down for that moment, never cut off.
    const float from = limit_, want = peak * limit_ > 0.98f ? 0.98f / peak : std::min({1.f, limit_ + float(kHop) / (0.3f * float(t.rate)), 0.98f / std::max(peak, 0.98f)});
    limit_ = want;
    for (int c = 0; c < 2; ++c) {
        for (int i = 0; i < kHop; ++i) {
            const float v = sum_[c][i] * (from + (want - from) * std::min(1.f, float(i + 1) / 32));
            out_[c][i] = std::clamp(v, -1.f, 1.f);
        }
        std::memmove(sum_[c], sum_[c] + kHop, (kFft - kHop) * sizeof(float));
        std::memset(sum_[c] + kFft - kHop, 0, kHop * sizeof(float));
    }
}

void Phones::process(const Tables &t, const Heard &to, const float *l, const float *r, float *outL, float *outR, int n) {
    for (int done = 0; done < n;) {
        const int some = std::min(n - done, kHop - fill_);
        const size_t bytes = size_t(some) * sizeof(float);
        // (what goes in may be where what comes out goes)
        std::memcpy(next_[0] + fill_, l + done, bytes), std::memcpy(next_[1] + fill_, r + done, bytes);
        std::memcpy(outL + done, out_[0] + fill_, bytes), std::memcpy(outR + done, out_[1] + fill_, bytes);
        done += some, fill_ += some;
        if (fill_ == kHop) fill_ = 0, hop(t, to);
    }
}

}  // namespace spatial
