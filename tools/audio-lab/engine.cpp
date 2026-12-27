#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace audiolab {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kPanTaps = 64;
constexpr int kTail = 1024;  // samples the reflections come in after the direct sound

float db(float v) { return std::pow(10.f, v / 20.f); }

// history: taps-1 old samples, then the block.
void convolve(const float *history, const Fir &h, float *out) {
    const int n = int(h.size());
    for (int i = 0; i < kBlock; ++i) {
        const float *x = history + (n - 1) + i;
        float sum = 0;
        for (int k = 0; k < n; ++k) sum += h[size_t(k)] * x[-k];
        out[i] = sum;
    }
}

// t0, t1: how far from one filter to the other, at the block's start and end.
void convolveTo(const std::vector<float> &history, const Fir &from, const Fir &to, float t0, float t1, float *out) {
    // Both filters may be shorter than the history: start each where its own past begins.
    auto run = [&](const Fir &h, float *o) { convolve(history.data() + (history.size() - kBlock - (h.size() - 1)), h, o); };
    run(from, out);
    if (from == to) return;
    float other[kBlock];
    run(to, other);
    for (int i = 0; i < kBlock; ++i) out[i] += (other[i] - out[i]) * (t0 + (t1 - t0) * float(i + 1) / kBlock);
}

void push(std::vector<float> &history, const float *block) {
    std::memmove(history.data(), history.data() + kBlock, (history.size() - kBlock) * sizeof(float));
    std::memcpy(history.data() + history.size() - kBlock, block, kBlock * sizeof(float));
}

// Whether the filters themselves would be others, not only where they point.
bool otherFilters(const Settings &a, const Settings &b) {
    return a.hrtf != b.hrtf || a.flat != b.flat || a.forward != b.forward || a.room != b.room || a.forwardAmount != b.forwardAmount || a.roomAmount != b.roomAmount || a.distanceCm != b.distanceCm || a.earSize != b.earSize;
}

}  // namespace

Place placeOf(float x, float y, const Settings &s) {
    Place p;
    // Where it is on the screen's plane, as an angle from the eyes. Never overhead: there ahead turns into behind.
    const float half = s.widthCm / 2, d = std::max(20.f, s.distanceCm);
    p.azimuth = std::clamp(std::atan(half * x / d) * 180 / kPi * s.wider, -80.f, 80.f);
    p.elevation = std::clamp(std::atan(half * 0.5625f * y / d) * 180 / kPi * s.taller, -35.f, 35.f);
    if (s.tone) p.toneDb = s.toneDb * std::clamp(y, -1.3f, 1.3f);
    const float outX = std::max(0.f, std::fabs(x) - 1), outY = std::max(0.f, std::fabs(y) - 1);
    const float away = std::min(3.f, std::hypot(outX, outY) / 2);  // whole screens
    if (s.distance) p.gainDb = -s.farDb * away, p.lowpass = std::max(500.f, 20000.f * std::pow(0.075f, away));
    if (s.room) p.room = s.roomAmount * (0.3f + 0.25f * std::min(away, 1.5f));
    return p;
}

Splitter::Splitter() : window_(kSize), ll_(kSize), rr_(kSize), lr_(kSize), take_(kSize), both_(kSize), a_(kSize) {
    for (auto &v : in_) v.assign(kSize, 0.f);
    for (auto &v : out_) v.assign(kSize, 0.f);
    // Before and after: its square sums to 1 over the four steps a sample is in.
    for (int i = 0; i < kSize; ++i) window_[size_t(i)] = std::sin(kPi * (float(i) + 0.5f) / kSize) / std::sqrt(2.f);
}

void Splitter::block(const float *left, const float *right, float *shared, float *onlyLeft, float *onlyRight) {
    push(in_[0], left), push(in_[1], right);
    const size_t n = kSize;
    for (size_t i = 0; i < n; ++i) both_[i] = {in_[0][i] * window_[i], in_[1][i] * window_[i]};
    fft(both_);  // both sides in one: a real signal's halves mirror each other
    auto l = [&](size_t k) { return (both_[k] + std::conj(both_[(n - k) % n])) * 0.5f; };
    auto rt = [&](size_t k) { const auto d = (both_[k] - std::conj(both_[(n - k) % n])) * 0.5f; return std::complex<float>(d.imag(), -d.real()); };
    const float ease = 1 - std::exp(-float(kBlock) / (0.02f * kRate));
    for (size_t k = 0; k <= n / 2; ++k) {
        const auto a = l(k), b = rt(k);
        ll_[k] += (std::norm(a) - ll_[k]) * ease, rr_[k] += (std::norm(b) - rr_[k]) * ease;
        lr_[k] += ((a * std::conj(b)).real() - lr_[k]) * ease;
    }
    for (size_t k = 0; k <= n / 2; ++k) {  // 1: the same in both, as loud; 0: nothing in common, or on one side
        const size_t p = k ? k - 1 : k, q = std::min(n / 2, k + 1);
        const float power = ll_[p] + rr_[p] + ll_[k] + rr_[k] + ll_[q] + rr_[q], alike = 2 * (lr_[p] + lr_[k] + lr_[q]) / (power + 1e-12f);
        take_[k] = std::clamp(alike, 0.f, 1.f);
    }
    for (size_t k = 0; k <= n / 2; ++k) {
        a_[k] = (l(k) + rt(k)) * 0.5f * take_[k];
        if (k && k < n / 2) a_[n - k] = std::conj(a_[k]);
    }
    fft(a_, true);
    const float quiet[kBlock]{};
    for (auto &o : out_) push(o, quiet);
    for (size_t i = 0; i < n; ++i) {
        const float w = window_[i], c = a_[i].real() * w;
        out_[0][i] += c, out_[1][i] += in_[0][i] * w * w - c, out_[2][i] += in_[1][i] * w * w - c;
    }
    std::memcpy(shared, out_[0].data(), kBlock * sizeof(float));
    std::memcpy(onlyLeft, out_[1].data(), kBlock * sizeof(float));
    std::memcpy(onlyRight, out_[2].data(), kBlock * sizeof(float));
}

Engine::Engine() {
    static const int lengths[4] = {1433, 1601, 1867, 2053};
    for (int i = 0; i < 4; ++i) room_.line[i].assign(size_t(lengths[i]), 0.f);
}

void Engine::set(const Settings &s) { std::lock_guard g(lock_); want_ = s; }
void Engine::ears(std::shared_ptr<Ears> e) { std::lock_guard g(lock_); wantEars_ = std::move(e); }
void Engine::sound(std::shared_ptr<const std::vector<float>> s) { std::lock_guard g(lock_); wantSound_ = std::move(s), restart_ = true; }
void Engine::play(bool on) { std::lock_guard g(lock_); wantPlay_ = on; }
void Engine::place(float x, float y, bool jump) { std::lock_guard g(lock_); wantX_ = x, wantY_ = y, jump_ |= jump; }
void Engine::heard(Pair &pair, Fir &correction, Place &at) const { std::lock_guard g(lock_); pair = shown_, correction = shownFront_, at = shownAt_; }

void Engine::reflections(float azimuth, float elevation, Pair &out) const {
    out.l.clear(), out.r.clear();
    if (set_.hrtf && ears_ && set_.room) {
        // First reflections: the source mirrored in each surface, heard from where its mirror image is, later
        // and duller. They are what puts a sound outside the head. The listener's head is at 0; metres right, ahead, up.
        const float a = azimuth * kPi / 180, e = elevation * kPi / 180, d = std::max(0.2f, set_.distanceCm / 100);
        const float at[3] = {d * std::cos(e) * std::sin(a), d * std::cos(e) * std::cos(a), d * std::sin(e)};
        struct Wall {
            int axis;
            float where, keeps;
        };
        const Wall walls[] = {{2, -0.45f, 0.5f}, {2, -1.2f, 0.45f}, {2, 1.3f, 0.7f}, {0, -1.7f, 0.7f}, {0, 2.3f, 0.7f}, {1, d + 0.5f, 0.7f}, {1, -2.4f, 0.6f}};  // desk, floor, ceiling, left, right, front, back
        out.l.assign(size_t(ears_->taps() + kTail), 0.f), out.r = out.l;
        Pair one;
        for (const Wall &w : walls) {
            float m[3] = {at[0], at[1], at[2]};
            m[w.axis] = 2 * w.where - m[w.axis];
            if ((at[w.axis] - w.where) * w.where > 0) continue;  // behind that surface
            const float far = std::hypot(m[0], m[1], m[2]), late = (far - d) / 343 * kRate;
            if (late < 1 || late > float(kTail - 2)) continue;
            ears_->at(std::atan2(m[0], m[1]) * 180 / kPi, std::asin(std::clamp(m[2] / far, -1.f, 1.f)) * 180 / kPi, one, set_.earSize);
            const int whole = int(late);
            const float part = late - float(whole), gain = set_.roomAmount * w.keeps * d / far * 1.6f;
            for (int ear = 0; ear < 2; ++ear) {
                const Fir &in = ear ? one.r : one.l;
                Fir &to = ear ? out.r : out.l;
                float dull = 0;
                for (size_t i = 0; i < in.size(); ++i) {
                    dull += (in[i] - dull) * 0.6f;
                    to[i + size_t(whole)] += dull * gain * (1 - part), to[i + size_t(whole) + 1] += dull * gain * part;
                }
            }
        }
    }
    if (out.l.empty()) out.l.assign(1, 0.f), out.r = out.l;
}

void Engine::pairFor(float azimuth, float elevation, Pair &out) const {
    if (set_.hrtf && ears_) return ears_->at(azimuth, elevation, out, set_.earSize);
    // Equal power over the ears; as loud in the middle as the ears' filters are, corrected.
    const float t = (std::clamp(azimuth / 90, -1.f, 1.f) + 1) * kPi / 4;
    out.l.assign(kPanTaps, 0.f), out.r.assign(kPanTaps, 0.f);
    out.l[0] = std::cos(t) * 1.41421f, out.r[0] = std::sin(t) * 1.41421f;
}

void Engine::render(float *out, int frames) {
    for (int i = 0; i + kBlock <= frames; i += kBlock) block(out + 2 * i);
}

void Engine::block(float *out) {
    bool jump, play;
    float toX, toY;
    std::shared_ptr<Ears> oldEars;
    {
        std::lock_guard g(lock_);
        // Other ears, or none: a crossfade of 40 ms, and nothing else changes the filters until it's over.
        const bool other = otherFilters(set_, want_) || ears_ != wantEars_;
        const bool begin = other && fade_ >= kFade;
        const Settings had = set_;
        set_ = want_;
        if (begin) fade_ = 0;
        else if (other) {
            set_.hrtf = had.hrtf, set_.flat = had.flat, set_.forward = had.forward, set_.room = had.room;
            set_.forwardAmount = had.forwardAmount, set_.roomAmount = had.roomAmount, set_.distanceCm = had.distanceCm, set_.earSize = had.earSize;
        }
        if (begin && ears_ != wantEars_) oldEars = std::exchange(ears_, wantEars_);
        if (restart_) sound_ = wantSound_, cursor_ = 0, restart_ = false;
        jump = std::exchange(jump_, false), play = wantPlay_, toX = wantX_, toY = wantY_;
        if (begin)
            for (Source &s : src_) s.azimuth = 1e9f;
    }
    // The position glides (25 ms): the window's steps are frames, the ear hears them.
    const float glide = jump ? 1 : 1 - std::exp(-float(kBlock) / (0.025f * kRate));
    x_ += (toX - x_) * glide, y_ += (toY - y_) * glide;
    side_ += (set_.window * set_.stereo - side_) * glide;
    if (std::fabs(set_.window * set_.stereo - side_) < 1e-4f) side_ = set_.window * set_.stereo;
    if (std::fabs(toX - x_) < 1e-4f) x_ = toX;
    if (std::fabs(toY - y_) < 1e-4f) y_ = toY;
    Place to = placeOf(x_, y_, set_);
    const Place from = at_;
    if (!jump) {  // a cue switched on or off comes and goes too
        const float ease = 0.2f;
        to.toneDb = from.toneDb + (to.toneDb - from.toneDb) * ease, to.gainDb = from.gainDb + (to.gainDb - from.gainDb) * ease;
        to.lowpass = from.lowpass + (to.lowpass - from.lowpass) * ease, to.room = from.room + (to.room - from.room) * ease;
    }
    at_ = to;
    const bool fading = fade_ < kFade, starting = fade_ == 0;
    const float t0 = fading ? float(fade_) / kFade : 0, t1 = fading ? float(++fade_) / kFade : 1;
    const bool settled = fade_ >= kFade;

    const int needed = std::max({ears_ ? ears_->taps() + kTail : 0, kPanTaps, spatial::kFrontTaps, taps_});
    if (needed != taps_) {
        taps_ = needed;
        auto grow = [&](std::vector<float> &h) { h.insert(h.begin(), size_t(taps_ - 1 + kBlock) - h.size(), 0.f); };
        for (Side &s : sides_) grow(s.before);
        for (Source &s : src_) grow(s.history);
    }
    if (starting || nextFront_.empty()) {
        if (set_.hrtf && ears_ && (set_.flat || set_.forward)) nextFront_ = ears_->correction(set_.flat, set_.forward ? set_.forwardAmount : 0, set_.earSize);
        else nextFront_.assign(1, 1.f);
        std::lock_guard g(lock_);
        shownFront_ = nextFront_;
    }
    if (front_.empty()) front_ = nextFront_;

    float in[2][kBlock]{};
    const float gateTo = play && sound_ && !sound_->empty() ? 1.f : 0.f;
    for (int i = 0; i < kBlock; ++i) {
        gate_ += std::clamp(gateTo - gate_, -1.f / (0.02f * kRate), 1.f / (0.005f * kRate));
        if (!sound_ || sound_->size() < 2 || gate_ <= 0) continue;
        in[0][i] = (*sound_)[cursor_] * gate_, in[1][i] = (*sound_)[cursor_ + 1] * gate_;
        cursor_ += 2;
        if (cursor_ + 1 >= sound_->size()) cursor_ = 0;
    }

    float wet[2][kBlock]{}, placed[2][kBlock], part[4][kBlock];
    const float gain0 = db(from.gainDb), gain1 = db(to.gainDb), shelf0 = db(from.toneDb), shelf1 = db(to.toneDb);
    const float cut = 1 - std::exp(-2 * kPi * std::min(to.lowpass, 20000.f) / kRate), shelfAt = 1 - std::exp(-2 * kPi * 3500 / kRate);
    for (int c = 0; c < 2; ++c) {
        Side &s = sides_[c];
        push(s.before, in[c]);
        float b[kBlock];
        convolveTo(s.before, front_, nextFront_, t0, t1, b);
        for (int i = 0; i < kBlock; ++i) {
            const float t = float(i + 1) / kBlock;
            s.shelf += (b[i] - s.shelf) * shelfAt;  // what is under 3.5 kHz; the rest is turned up or down
            float v = s.shelf + (b[i] - s.shelf) * (shelf0 + (shelf1 - shelf0) * t);
            v *= gain0 + (gain1 - gain0) * t;
            s.lp1 += (v - s.lp1) * cut, s.lp2 += (s.lp1 - s.lp2) * cut;
            const float open = std::clamp((to.lowpass - 12000) / 8000, 0.f, 1.f);  // wide open: no filter at all
            b[i] = s.lp2 + (v - s.lp2) * open;
            placed[c][i] = b[i];
        }
    }
    split_.block(placed[0], placed[1], part[Shared], part[Left], part[Right]);
    // Side by side the edges are one source again, and what is on one side only is half of it: mono. Apart, a side
    // alone is as loud as it is over the app's own earphones.
    const float edge = 0.5f + 0.2071f * std::min(1.f, side_ / 0.2f);
    for (int i = 0; i < kBlock; ++i) part[Walls][i] = part[Shared][i] + edge * (part[Left][i] + part[Right][i]);
    for (int c = 0; c < 4; ++c) {
        Source &s = src_[c];
        push(s.history, part[c]);
        const float azimuth = c == Left || c == Right ? placeOf(x_ + (c == Left ? -side_ : side_), y_, set_).azimuth : to.azimuth;
        if ((!fading || starting) && (azimuth != s.azimuth || to.elevation != s.elevation)) {
            if (c == Walls) reflections(azimuth, to.elevation, s.next);
            else pairFor(azimuth, to.elevation, s.next);
            s.azimuth = azimuth, s.elevation = to.elevation;
            if (s.now.l.empty()) s.now = s.next;
        }
        const float level = c == Left || c == Right ? edge : 1.f;
        for (int e = 0; e < 2; ++e) {
            float ear[kBlock];
            convolveTo(s.history, e ? s.now.r : s.now.l, e ? s.next.r : s.next.l, t0, t1, ear);
            for (int i = 0; i < kBlock; ++i) wet[e][i] += ear[i] * level;
        }
        if (settled) s.now = s.next;
    }
    if (settled) front_ = nextFront_;

    for (int i = 0; i < kBlock; ++i) {
        const float t = float(i + 1) / kBlock;
        // The room (each side of the stereo in its own ear's lines: what is only width isn't lost): four delays fed back into one another, duller each time round.
        float o[4], sum = 0;
        for (int k = 0; k < 4; ++k) {
            const float v = room_.line[k][room_.at[k]];
            room_.damp[k] += (v - room_.damp[k]) * 0.45f;
            sum += o[k] = room_.damp[k];
        }
        for (int k = 0; k < 4; ++k) {
            room_.line[k][room_.at[k]] = (part[Walls][i] + (k & 1 ? -0.5f : 0.5f) * (part[Left][i] - part[Right][i])) * (from.room + (to.room - from.room) * t) + 0.6f * (o[k] - sum / 2) + 1e-18f;
            if (++room_.at[k] == room_.line[k].size()) room_.at[k] = 0;
        }
        original_ += ((set_.original ? 1.f : 0.f) - original_) * 0.002f;
        volume_ += (set_.volume - volume_) * 0.002f;
        for (int c = 0; c < 2; ++c) {
            const float out1 = wet[c][i] + (c ? o[1] + o[3] : o[0] + o[2]);
            float v = (out1 + (in[c][i] - out1) * original_) * volume_;
            const float a = std::fabs(v);
            if (a > 0.8f) v = std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), v);
            out[2 * i + c] = v;
        }
    }
    // For the picture: the window's own direction, not its two sides'.
    if (from.azimuth != to.azimuth || from.elevation != to.elevation || shown_.l.empty() || oldEars || fading) {
        Pair p;
        pairFor(to.azimuth, to.elevation, p);
        std::lock_guard g(lock_);
        std::swap(shown_, p);
    }
    std::lock_guard g(lock_);
    shownAt_ = to;
}

}  // namespace audiolab
