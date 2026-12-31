// For who writes an engine: what it does, measured without anybody listening and without a sound server.
//     stillwater-spatial --check PACKAGE_DIR
//     stillwater-spatial --render PACKAGE_DIR speakers|headphones IN.wav OUT.wav [LEFT RIGHT TOP BOTTOM [AWAY]] [minimized] [key=value ...]
#include "engine.hpp"
#include "pan.hpp"
#include "stillwater/plugin.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <random>
#include <sys/stat.h>

namespace pl = stillwater::plugins;

namespace spatial {
namespace {
int failed = 0;
void report(const char *what, bool ok, const std::string &saw) { std::printf("%s %s (%s)\n", ok ? "PASS" : "FAIL", what, saw.c_str()), failed += !ok; }
void note(const char *what, const std::string &saw) { std::printf("     %s: %s\n", what, saw.c_str()); }
template <class... A> std::string text(const char *f, A... a) {
    char s[200];
    std::snprintf(s, sizeof s, f, a...);
    return s;
}
using Mono = std::vector<float>;
struct Stereo { Mono l, r; };
using At = std::function<swr_spatial_place(double)>;
constexpr int kRate = 48000;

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
    for (size_t i = 0; i < n; ++i) v[i] = level * float(std::sin(6.283185307 * hz * double(i) / kRate));
    return v;
}
At still(float l, float r, float t = 1, float b = -1, float away = 0) { return [=](double) { return swr_spatial_place{l, r, t, b, away, 0.6f, 0}; }; }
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

// The most a sound's place moves in 10 ms, for a tone in the app's left ear alone.
double step(const Stereo &s) {
    double most = 0, had = 9;
    for (size_t i = 4800; i + 480 <= s.l.size(); i += 480) {
        double l = 0, r = 0;
        for (size_t k = i; k < i + 480; ++k) l += double(s.l[k]) * s.l[k], r += double(s.r[k]) * s.r[k];
        l = std::sqrt(l), r = std::sqrt(r);
        const double at = (r - l) / std::max(1e-6, r + l);
        if (had < 9) most = std::max(most, std::fabs(at - had));
        had = at;
    }
    return most;
}

struct Bench {
    Engine::From from;
    std::unique_ptr<Engine> e;
    std::string gone;

    bool open(const std::string &dir) {
        std::string s, why;
        if (!pl::readFile(dir + "/manifest.json", s)) return std::printf("FAIL there is no %s/manifest.json\n", dir.c_str()), false;
        pl::Package &p = from.package;
        p.dir = dir;
        if (!pl::parseManifest(s, p.manifest, why)) return std::printf("FAIL manifest.json: %s\n", why.c_str()), false;
        for (const std::string &w : p.manifest.warnings) note("manifest.json", w);
        if (!pl::hasSpatial(p.manifest)) return std::printf("FAIL manifest.json has no parts.spatial\n"), false;
        if (why = pl::classConflict(p.manifest); !why.empty()) return std::printf("FAIL it would be refused: %s\n", why.c_str()), false;
        from.settings = std::make_shared<Live>();
        Values v;
        for (const auto &d : p.manifest.settings) v.of[d.key] = d.def;
        from.settings->put(std::move(v));
        return true;
    }
    bool set(const std::string &key, const std::string &to) {
        Values v = *from.settings->now.load();
        const pl::SettingDecl *d = from.package.manifest.setting(key);
        if (!d) return false;
        pl::Value &x = v.of[key];
        if (d->type == pl::Value::Boolean) x.b = to == "true" || to == "1";
        else if (d->type == pl::Value::Integer) x.i = std::atoll(to.c_str());
        else if (d->type == pl::Value::Number) x.n = std::atof(to.c_str());
        else x.s = to;
        from.settings->put(std::move(v));
        return true;
    }
    bool start(int rate, bool phones, std::string &why) { return e = nullptr, (e = Engine::start(from, rate, phones, why)) != nullptr; }
    Stereo run(const Mono &l, const Mono &r, const At &at, uint32_t block = kMostAtOnce) {
        e->reset();
        Stereo o{Mono(l.size()), Mono(l.size())};
        for (size_t i = 0; i < l.size(); i += block) {
            const uint32_t n = uint32_t(std::min<size_t>(block, l.size() - i));
            if (e->process(at(double(i) / e->rate), l.data() + i, r.data() + i, o.l.data() + i, o.r.data() + i, n)) continue;
            if (gone.empty()) gone = e->why();
            break;
        }
        return o;
    }
};

double apart(const Mono &a, const Mono &b, size_t from = 0) {
    double most = 0;
    for (size_t i = from; i < a.size() && i < b.size(); ++i) most = std::max(most, std::fabs(double(a[i]) - b[i]));
    return most;
}

void measure(Bench &b, bool phones) {
    std::printf("%s\n", phones ? "headphones" : "speakers");
    std::string why;
    auto t0 = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    if (!b.start(kRate, phones, why)) return report("it starts", false, why);
    t0 = std::chrono::steady_clock::now();
    if (!b.start(kRate, phones, why)) return report("it starts again", false, why);
    report("it is started in time", since() < 3, text("%.0f ms", since() * 1000));
    const uint32_t late = b.e->late;
    const size_t n = kRate * 2;
    const Mono a = pink(n, 1), c = pink(n, 2), none(n);

    if (!phones) {  // what is most of the time
        const Stereo full = b.run(a, c, still(-1, 1));
        const double off = late ? 1 : std::max(apart(full.l, a), apart(full.r, c));
        report("a window filling the screen is as the app made it, to the bit", off == 0, late ? "it is late" : text("%.7f apart", off));
    }
    std::string leans;
    double last = -99;
    bool order = true;
    for (float x : {-0.75f, -0.4f, 0.f, 0.4f, 0.75f}) {
        const double v = lean(b.run(a, a, still(x - .25f, x + .25f)));
        order &= v > last + 0.5, last = v, leans += text("%+.1f ", v);
    }
    report("further right is heard further right", order && last > 3, leans + "dB");
    const double mid = lean(b.run(a, a, still(-.5f, .5f)));
    report("the middle is the middle", std::fabs(mid) < 1, text("%+.1f dB", mid));
    std::string sides;
    bool side = true;
    for (float x : {-.5f, 0.f, .5f}) {
        const double l = lean(b.run(a, none, still(x - .5f, x + .5f))), r = lean(b.run(none, a, still(x - .5f, x + .5f)));
        side &= r > l + 3, sides += text("%+.1f %+.1f  ", std::max(l, -99.), std::min(r, 99.));
    }
    report("the app's left stays left of its right wherever the window is", side, sides + "dB");

    std::string levels;
    bool even = true;
    auto loud = [&](const char *name, const Mono &l, const Mono &r, const At &at, double by) {
        const Stereo o = b.run(l, r, at);
        const double v = db(std::hypot(rms(o.l), rms(o.r)), std::hypot(rms(l), rms(r)));
        even &= std::fabs(v) < by, levels += text("%s %+.1f, ", name, v);
    };
    const double side_ = 1.2;  // (one of two speakers is less than both, and must not be made up for: it would be over full scale)
    loud("the same in both", a, a, still(-1, 1), 2), loud("nothing in common", a, c, still(-1, 1), 2.5), loud("only left", a, none, still(-1, 1), 3), loud("half a screen", a, a, still(-1, 0), 2 + side_);
    loud("at the top", a, a, still(-1, 1, 1, .5f), 2.5), loud("at the bottom", a, a, still(-1, 1, -.5f, -1), 2.5);
    report("as loud as the app by itself", even, levels + "dB");
    double low = 99, high = -99;
    for (double hz = 45; hz < 9000; hz *= 1.26) {
        double in = 0, out = 0;
        for (double f : {hz * .93, hz, hz * 1.07}) {
            const Mono s = sine(kRate, f);
            const Stereo o = b.run(s, s, still(-.5f, .5f));
            in += std::pow(rms(s), 2), out += (std::pow(rms(o.l), 2) + std::pow(rms(o.r), 2)) / 2;
        }
        const double v = 10 * std::log10(out / in);
        low = std::min(low, v), high = std::max(high, v);
    }
    report("no part of the range is lost or shouts", low > -7 && high < 7, text("%.1f to %+.1f dB", low, high));

    // Up and down: what differs from the middle, band by band. An engine may do it another way, or not at all.
    std::string heights;
    for (auto [name, t, bt] : {std::tuple{"top", 1.f, .5f}, std::tuple{"bottom", -.5f, -1.f}}) {
        heights += std::string(name) + ":";
        for (double hz : {250., 500., 1000., 2500., 5000., 8000.}) {
            double in = 0, out = 0;
            for (double f : {hz * .95, hz, hz * 1.05}) {
                const Mono s = sine(kRate, f);
                const Stereo m = b.run(s, s, still(-.5f, .5f)), o = b.run(s, s, still(-.5f, .5f, t, bt));
                in += std::pow(rms(m.l), 2) + std::pow(rms(m.r), 2), out += std::pow(rms(o.l), 2) + std::pow(rms(o.r), 2);
            }
            heights += text(" %+.1f", 10 * std::log10(out / in));
        }
        heights += "  ";
    }
    note("up and down, at 250 500 1000 2500 5000 8000 Hz", heights + "dB");

    // Late by what it says: the page of where windows are is read that far ahead.
    Mono tick(kRate);
    tick[20000] = 0.5f;
    const Stereo o = b.run(tick, tick, still(-.4f, .4f));
    size_t first = 0;
    for (size_t i = 0; i < o.l.size(); ++i)
        if (std::fabs(o.l[i]) > std::fabs(o.l[first])) first = i;
    report("as late as it says", std::fabs(double(first) - 20000 - late) < 120, text("%.1f ms, says %.1f", (double(first) - 20000) / 48, late / 48.));

    const Mono tone = sine(kRate * 3, 400);
    const double calm = std::max(jerk(b.run(tone, tone, still(-1, 0)).l), jerk(b.run(tone, tone, still(0, 1)).l)) + 1e-5;
    const double moving = jerk(b.run(tone, tone, [](double s) { const float x = float(std::sin(s * 9)) * .5f, y = float(std::cos(s * 7)) * .5f; return swr_spatial_place{x - .5f, x + .5f, y + .5f, y - .5f, float(1 + std::sin(s * 5)), .6f, 0}; }).l);
    report("moving makes no clicks", moving < calm * 2.5, text("%.5f, still %.5f", moving, calm));
    const double jumping = jerk(b.run(tone, tone, [](double s) { const bool on = int(s * 5) % 2; const float x = on ? -.5f : .5f; return swr_spatial_place{x - .5f, x + .5f, on ? 1.f : 0.f, on ? 0.f : -1.f, 0, .6f, int(s * 3) % 3 == 2}; }).l);
    report("nor does a jump across the screen, or minimizing", jumping < calm * 3, text("%.5f, still %.5f", jumping, calm));
    if (!phones) {  // carried to and fro, drawn in frames of which some are late: no more in steps than by the plain way
        const uint32_t block = 1024;
        const Mono one = sine(block * 190, 400), none(one.size());
        const auto x = [](double s) { const double at = double(int(s * 60) / 3 * 3) / 60; return float(.65 * std::sin(6.2832 * at / 1.7)); };
        auto place = [&](double s) {  // as main.cpp says it: a piece of a block is that part of the way
            const double b = block / double(kRate), from = std::floor(s / b + 1e-6) * b, part = (s - from + kMostAtOnce / double(kRate)) / b;
            const float c = float(x(from) + (x(from + b) - x(from)) * part);
            return swr_spatial_place{c - .3f, c + .3f, -.36f, -.96f, 0, .6f, 0};
        };
        Stereo plain{Mono(one.size()), Mono(one.size())};
        float now = -1;
        for (size_t i = 0; i + block <= one.size(); i += block) {
            const float was = now;
            now += (x(double(i + block) / kRate) - .3f - now) * (1 - std::exp(-float(block) / 288));
            const Gains a = gainsFor(was, was, 0), g = gainsFor(now, now, 0);
            for (uint32_t k = 0; k < block; ++k) {
                const float t = float(k + 1) / block;
                plain.l[i + k] = one[i + k] * (a.ll + (g.ll - a.ll) * t), plain.r[i + k] = one[i + k] * (a.lr + (g.lr - a.lr) * t);
            }
        }
        const double its = step(b.run(one, none, place)), ours = step(plain);
        report("carried about in uneven frames: no more in steps than without an engine", its < ours * 1.15 + .01, text("%.3f of half a screen in 10 ms, without %.3f", its, ours));
    }
    double most = 0;
    for (float t : {1.f, 0.f}) {
        const Stereo full = b.run(sine(kRate, 2500, 1), sine(kRate, 2500, 1), still(-.5f, .5f, t, t - 1));
        for (float v : full.l) most = std::max(most, double(std::fabs(v)));
        const Mono steady(full.l.begin() + 24000, full.l.end());
        if (jerk(steady) > std::pow(6.2832 * 2500 / kRate, 2) * 1.1) most = 9;
    }
    report("full scale isn't cut off", most <= 1.0001, text("up to %.2f", most));
    note("one screen away", text("%.1f dB", db(rms(b.run(a, a, still(1, 1.5f, 1, -1, 1)).r), rms(b.run(a, a, still(.5f, 1)).r))));
    const Stereo small = b.run(a, c, [](double) { return swr_spatial_place{-1, 1, 1, -1, 0, .6f, 1}; });
    note("minimized", text("%.1f dB, over 700 Hz %.1f", db(rms(small.l), rms(a)), db(rms(above(small.l)), rms(above(a)))));
    const Stereo x = b.run(a, c, still(-1, 0)), y = b.run(a, c, still(-1, 0), 111);
    const double off = apart(x.l, y.l, 9600);
    report("the same in blocks of any size", off < 1e-3, text("%.6f apart", off));

    const Mono l10 = pink(kRate * 10, 3), r10 = pink(kRate * 10, 4);
    t0 = std::chrono::steady_clock::now();
    b.run(l10, r10, still(-1, 0));
    const double rest = since() / 10 * 100;
    t0 = std::chrono::steady_clock::now();
    b.run(l10, r10, [](double s) { const float v = float(std::sin(s)) * .5f; return swr_spatial_place{v - .5f, v + .5f, v + .5f, v - .5f, 0, .6f, 0}; });
    const double moves = since() / 10 * 100;
    report("cheap", moves < 5, text("%.2f%% of a core at rest, %.2f%% always moving", rest, moves));
    const double at48 = lean(b.run(a, a, still(.5f, 1)));
    if (!b.start(44100, phones, why)) return report("at 44100 Hz too", false, why);
    const double at44 = lean(b.run(a, a, still(.5f, 1)));
    report("at 44100 Hz too", std::fabs(at44 - at48) < 1.5, text("%+.1f, at 48000 %+.1f dB", at44, at48));
    report("it never failed", b.gone.empty(), b.gone.empty() ? "no" : b.gone);
}

// ---------- sound files: RIFF, 16 bit or float, one or two channels ----------

bool readWav(const char *path, Stereo &to, int &rate) {
    std::string s;
    if (!pl::readFile(path, s, size_t(1) << 30) || s.size() < 44 || s.compare(0, 4, "RIFF") || s.compare(8, 4, "WAVE")) return false;
    auto u16 = [&](size_t i) { uint16_t v; return std::memcpy(&v, s.data() + i, 2), v; };
    auto u32 = [&](size_t i) { uint32_t v; return std::memcpy(&v, s.data() + i, 4), v; };
    int kind = 0, channels = 0, bits = 0;
    for (size_t i = 12; i + 8 <= s.size();) {
        const size_t size = u32(i + 4), at = i + 8;
        if (!s.compare(i, 4, "fmt ") && at + 16 <= s.size()) kind = u16(at), channels = u16(at + 2), rate = int(u32(at + 4)), bits = u16(at + 14);
        if (!s.compare(i, 4, "data")) {
            if ((channels != 1 && channels != 2) || !((bits == 16 && kind != 3) || (bits == 32 && kind != 1))) return false;
            const size_t each = size_t(channels * bits / 8), n = std::min(size, s.size() - at) / each;
            auto get = [&](size_t k) {
                if (bits == 16) return float(int16_t(u16(at + k * 2))) / 32768.f;
                float v;
                return std::memcpy(&v, s.data() + at + k * 4, 4), v;
            };
            for (size_t k = 0; k < n; ++k) to.l.push_back(get(k * size_t(channels))), to.r.push_back(get(k * size_t(channels) + size_t(channels - 1)));
            return n > 0;
        }
        i = at + size + (size & 1);
    }
    return false;
}

bool writeWav(const char *path, const Stereo &s, int rate) {
    FILE *f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t bytes = uint32_t(s.l.size() * 8), r = uint32_t(rate);
    std::string h = "RIFF";
    auto put = [&](uint32_t v, int n) { h.append(reinterpret_cast<const char *>(&v), size_t(n)); };
    put(36 + bytes, 4), h += "WAVEfmt ", put(16, 4), put(3, 2), put(2, 2), put(r, 4), put(r * 8, 4), put(8, 2), put(32, 2), h += "data", put(bytes, 4);
    std::fwrite(h.data(), 1, h.size(), f);
    for (size_t i = 0; i < s.l.size(); ++i) std::fwrite(&s.l[i], 4, 1, f), std::fwrite(&s.r[i], 4, 1, f);
    return std::fclose(f) == 0;
}
}  // namespace

int check(const std::string &dir) {
    Bench b;
    if (!b.open(dir)) return 1;
    std::printf("%s %s\n", b.from.package.manifest.id.c_str(), b.from.package.manifest.version.c_str());
    measure(b, false), measure(b, true);
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}

int render(int argc, char **argv) {
    if (argc < 4) return std::fprintf(stderr, "stillwater-spatial --render PACKAGE_DIR speakers|headphones IN.wav OUT.wav [LEFT RIGHT TOP BOTTOM [AWAY]] [minimized] [key=value ...]\n"), 2;
    Bench b;
    if (!b.open(argv[0])) return 1;
    Stereo in;
    int rate = 0;
    if (!readWav(argv[2], in, rate)) return std::fprintf(stderr, "%s: no sound file of 16 bit or float\n", argv[2]), 1;
    float at[6] = {-1, 1, 1, -1, 0, 0.6f};
    int n = 0;
    uint32_t minimized = 0;
    for (int i = 4; i < argc; ++i) {
        const std::string a = argv[i];
        const size_t eq = a.find('=');
        if (eq != a.npos) {
            if (!b.set(a.substr(0, eq), a.substr(eq + 1))) return std::fprintf(stderr, "there is no setting %s\n", a.substr(0, eq).c_str()), 1;
        } else if (a == "minimized") minimized = 1;
        else if (n < 5) at[n++] = float(std::atof(a.c_str()));
    }
    std::string why;
    if (!b.start(rate, !std::strcmp(argv[1], "headphones"), why)) return std::fprintf(stderr, "it can't be started: %s\n", why.c_str()), 1;
    const Stereo out = b.run(in.l, in.r, [&](double) { return swr_spatial_place{at[0], at[1], at[2], at[3], at[4], at[5], minimized}; });
    if (!b.gone.empty()) return std::fprintf(stderr, "%s\n", b.gone.c_str()), 1;
    if (!writeWav(argv[3], out, rate)) return std::fprintf(stderr, "can't write %s\n", argv[3]), 1;
    return 0;
}

}  // namespace spatial
