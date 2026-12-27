// The headphones' way, measured without anybody listening and without a sound server (libs/spatial/spatial/phones.*).
#include "spatial/phones.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>

using namespace spatial;

namespace {
int failed = 0;
void check(const char *what, bool ok, const std::string &saw) { std::printf("%s %s (%s)\n", ok ? "PASS" : "FAIL", what, saw.c_str()), failed += !ok; }
template <class... A> std::string text(const char *f, A... a) {
    char s[200];
    std::snprintf(s, sizeof s, f, a...);
    return s;
}
using Mono = std::vector<float>;
struct Stereo { Mono l, r; };
double db(double a, double b) { return 20 * std::log10((a + 1e-12) / (b + 1e-12)); }
double rms(const Mono &v, size_t from = 9600) {
    double s = 0;
    for (size_t i = from; i < v.size(); ++i) s += double(v[i]) * v[i];
    return std::sqrt(s / double(v.size() - from));
}
Mono pink(size_t n, unsigned seed) {  // each octave as strong
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0, 0.02f);
    Mono v(n);
    float b[3]{};
    for (float &x : v) {
        const float w = g(rng);
        b[0] = 0.99765f * b[0] + w * 0.0990460f, b[1] = 0.963f * b[1] + w * 0.2965164f, b[2] = 0.57f * b[2] + w * 1.0526913f;
        x = b[0] + b[1] + b[2] + w * 0.1848f;
    }
    return v;
}
Mono sine(size_t n, double hz, float level = 0.3f) {
    Mono v(n);
    for (size_t i = 0; i < n; ++i) v[i] = level * float(std::sin(6.283185307 * hz * double(i) / 48000));
    return v;
}
Stereo run(const Tables &t, const Mono &l, const Mono &r, const std::function<Heard(double)> &at, int block = 1024) {
    Phones p;
    Stereo o{Mono(l.size()), Mono(l.size())};
    for (size_t i = 0; i < l.size(); i += size_t(block)) {
        const int n = int(std::min(size_t(block), l.size() - i));
        p.process(t, at(double(i) / t.rate), l.data() + i, r.data() + i, o.l.data() + i, o.r.data() + i, n);
    }
    return o;
}
auto still(float l, float r, float q = 0, float room = 0.6f) { return [=](double) { return Heard{l, r, q, room}; }; }
Mono above(const Mono &v) {  // 700 Hz: below, the ears hear a sound equally loud and tell its side by time
    Mono o(v.size());
    float low = 0, low2 = 0;
    for (size_t i = 0; i < v.size(); ++i) low += (v[i] - low) * 0.088f, low2 += (v[i] - low - low2) * 0.088f, o[i] = v[i] - low - low2;
    return o;
}
double lean(const Stereo &s) { return db(rms(above(s.r)), rms(above(s.l))); }  // to the right
double jerk(const Mono &v) {
    double most = 0;
    for (size_t i = 9600; i + 2 < v.size(); ++i) most = std::max(most, std::fabs(double(v[i]) - 2.0 * v[i + 1] + v[i + 2]));
    return most;
}
}  // namespace

int main() {
    std::string error;
    auto t0 = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    const auto made = Tables::make(48000, error);
    if (!made) return std::printf("SKIP no ears to measure: %s\n", error.c_str()), 0;
    const Tables &t = *made;
    check("the tables are quickly made", since() < 1.5, text("%.0f ms", since() * 1000));
    const size_t n = 48000 * 2;
    const Mono a = pink(n, 1), b = pink(n, 2), none(n);

    std::string leans;
    double last = -99;
    bool order = true;
    for (float x : {-0.75f, -0.4f, 0.f, 0.4f, 0.75f}) {
        const double v = lean(run(t, a, a, still(x - .25f, x + .25f)));
        order &= v > last + 0.5, last = v, leans += text("%+.1f ", v);
    }
    check("further right is heard further right", order && last > 3, leans + "dB");
    const double mid = lean(run(t, a, a, still(-.5f, .5f)));
    check("the middle is the middle", std::fabs(mid) < 1, text("%+.1f dB", mid));
    std::string sides;
    bool apart = true;
    for (float x : {-.5f, 0.f, .5f}) {
        const double l = lean(run(t, a, none, still(x - .5f, x + .5f))), r = lean(run(t, none, a, still(x - .5f, x + .5f)));
        apart &= r > l + 3, sides += text("%+.1f %+.1f  ", l, r);
    }
    check("the app's left stays left of its right wherever the window is", apart, sides + "dB");

    // As loud as it was: whatever is in it, wherever it is.
    std::string levels;
    bool even = true;
    auto loud = [&](const char *name, const Mono &l, const Mono &r, float x0, float x1, double by) {
        const Stereo o = run(t, l, r, still(x0, x1));
        const double v = db(std::hypot(rms(o.l), rms(o.r)), std::hypot(rms(l), rms(r)));
        even &= std::fabs(v) < by, levels += text("%s %+.1f, ", name, v);
    };
    loud("the same in both", a, a, -1, 1, 2), loud("nothing in common", a, b, -1, 1, 2.5), loud("only left", a, none, -1, 1, 3), loud("half a screen", a, a, -1, 0, 2), loud("a side, half a screen", a, none, 0, 1, 3);
    check("as loud as the app by itself", even, levels + "dB");
    // How far each third of an octave is from the others, straight ahead: the ears' own colour, a filter's faults would be much more.
    double low = 99, high = -99;
    for (double hz = 45; hz < 9000; hz *= 1.26) {
        double in = 0, out = 0;
        for (double f : {hz * .93, hz, hz * 1.07}) {
            const Mono s = sine(48000, f);
            const Stereo o = run(t, s, s, still(-.5f, .5f));
            in += std::pow(rms(s), 2), out += (std::pow(rms(o.l), 2) + std::pow(rms(o.r), 2)) / 2;
        }
        const double v = 10 * std::log10(out / in);
        low = std::min(low, v), high = std::max(high, v);
    }
    check("no part of the range is lost or shouts", low > -7 && high < 7, text("%.1f to %+.1f dB", low, high));

    // Where it comes from in time: the sound itself is 512 samples late and the ear's own delay.
    Mono tick(48000);
    tick[20000] = 0.5f;
    const Stereo dry = run(t, tick, tick, still(-.1f, .1f, 0, 0)), wet = run(t, tick, tick, still(-.1f, .1f));
    size_t first = 0;
    for (size_t i = 0; i < dry.l.size(); ++i)
        if (std::fabs(dry.l[i]) > std::fabs(dry.l[first])) first = i;
    check("late by 11 ms, not more", first > 20000 + 500 && first < 20000 + 620, text("%.1f ms", double(first - 20000) / 48));
    double early = 0, before = 0;
    for (size_t i = 0; i < wet.l.size(); ++i) early += std::pow(wet.l[i] - dry.l[i], 2), before = i < 20000 + 500 ? std::max(before, double(std::fabs(wet.l[i]))) : before;
    check("the room: reflections, and none before the sound", 10 * std::log10(early / std::pow(rms(dry.l, 0), 2) / double(dry.l.size())) > -12 && db(before, std::fabs(dry.l[first])) < -35, text("%.1f dB to the sound; before it %.0f dB", 10 * std::log10(early / std::pow(rms(dry.l, 0), 2) / double(dry.l.size())), db(before, std::fabs(dry.l[first]))));

    const Mono tone = sine(48000 * 3, 400);
    const double calm = std::max(jerk(run(t, tone, tone, still(-1, 0)).l), jerk(run(t, tone, tone, still(0, 1)).l));
    const double moving = jerk(run(t, tone, tone, [](double s) { const float x = float(std::sin(s * 9)) * .5f; return Heard{x - .5f, x + .5f, float(6 + 6 * std::sin(s * 5)), .6f}; }).l);
    check("moving makes no clicks", moving < calm * 2, text("%.5f, still %.5f", moving, calm));
    const double jumping = jerk(run(t, tone, tone, [](double s) { const float x = int(s * 5) % 2 ? -.5f : .5f; return Heard{x - .5f, x + .5f, 0, .6f}; }).l);
    check("nor does a jump across the screen", jumping < calm * 2.5, text("%.5f, still %.5f", jumping, calm));
    double most = 0;
    const Stereo full = run(t, sine(48000, 2500, 1), sine(48000, 2500, 1), still(-.5f, .5f));
    for (float v : full.l) most = std::max(most, double(std::fabs(v)));
    const Mono steady(full.l.begin() + 24000, full.l.end());
    check("full scale isn't cut off", most <= 1 && jerk(steady) < std::pow(6.2832 * 2500 / 48000, 2) * 1.1, text("up to %.2f", most));
    const double farther = db(rms(run(t, a, a, still(1, 1, 6)).r), rms(run(t, a, a, still(1, 1, 0)).r));
    check("6 dB away: that and a little duller", farther < -6 && farther > -8, text("%.1f dB", farther));
    const Stereo x = run(t, a, b, still(-1, 0), 1024), y = run(t, a, b, still(-1, 0), 333);
    double off = 0;
    for (size_t i = 0; i < x.l.size(); ++i) off = std::max(off, std::fabs(double(x.l[i]) - y.l[i]));
    check("the same in blocks of any size", off < 1e-5, text("%.7f apart", off));
    const auto other = Tables::make(44100, error);
    const double at44 = lean(run(*other, a, a, still(.5f, 1))), at48 = lean(run(t, a, a, still(.5f, 1)));
    check("at 44100 Hz too", std::fabs(at44 - at48) < 1.5, text("%+.1f, at 48000 %+.1f dB", at44, at48));

    const Mono l10 = pink(48000 * 20, 3), r10 = pink(48000 * 20, 4);
    t0 = std::chrono::steady_clock::now();
    run(t, l10, r10, still(-1, 0));
    const double rest = since() / 20 * 100;
    t0 = std::chrono::steady_clock::now();
    run(t, l10, r10, [](double s) { const float v = float(std::sin(s)) * .5f; return Heard{v - .5f, v + .5f, 0, .6f}; });
    const double moves = since() / 20 * 100;
    check("cheap", moves < 5, text("%.2f%% of a core at rest, %.2f%% always moving", rest, moves));
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
