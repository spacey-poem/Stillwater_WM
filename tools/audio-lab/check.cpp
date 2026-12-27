// --check: what can be measured without anybody listening.
#include "engine.hpp"
#include "learn.hpp"
#include "sounds.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <unistd.h>

namespace audiolab {
namespace {

int failed = 0;
void check(bool ok, const char *what, const std::string &saw) {
    std::printf("%s  %s (%s)\n", ok ? "PASS" : "FAIL", what, saw.c_str());
    failed += !ok;
}
std::string text(const char *f, double a, double b = 0, double c = 0) {
    char s[160];
    std::snprintf(s, sizeof s, f, a, b, c);
    return s;
}

double rms(const std::vector<float> &v, int ear, double from = 0.3) {
    double sum = 0;
    size_t n = 0;
    for (size_t i = size_t(from * kRate) * 2 + size_t(ear); i < v.size(); i += 2) sum += double(v[i]) * v[i], ++n;
    return std::sqrt(sum / double(n));
}
double dbOf(double a, double b) { return 20 * std::log10((a + 1e-12) / (b + 1e-12)); }

std::vector<float> run(const std::shared_ptr<Ears> &ears, Loop loop, Settings s, double seconds, const std::function<void(Engine &, double)> &move) {
    Engine e;
    s.volume = 0.6f;
    e.set(s), e.ears(ears), e.sound(std::move(loop));
    std::vector<float> out(size_t(seconds * kRate) / kBlock * kBlock * 2);
    for (size_t i = 0; i < out.size(); i += kBlock * 2) {
        move(e, double(i / 2) / kRate);
        e.render(out.data() + i, kBlock);
    }
    return out;
}

Loop sine(double hz) {
    auto v = std::make_shared<std::vector<float>>(kRate * 2);
    for (int i = 0; i < kRate; ++i) (*v)[size_t(i) * 2] = (*v)[size_t(i) * 2 + 1] = float(0.4 * std::sin(6.283185307179586 * hz * i / kRate));
    return v;
}

// Samples by which the left ear is later than the right.
int lag(const Pair &p) {
    int best = 0;
    double most = -1;
    for (int d = -60; d <= 60; ++d) {
        double sum = 0;
        for (int i = 0; i < int(p.l.size()); ++i)
            if (i - d >= 0 && i - d < int(p.r.size())) sum += double(p.l[size_t(i)]) * p.r[size_t(i - d)];
        if (sum > most) most = sum, best = d;
    }
    return best;
}

}  // namespace

int runChecks(const std::shared_ptr<Ears> &ears) {
    Settings bare;
    bare.tone = bare.distance = bare.room = false, bare.forward = false, bare.stereo = 0, bare.wider = 1, bare.widthCm = 200;  // 45 degrees at the edge
    auto still = [](float x, float y) { return [=](Engine &e, double t) { if (t == 0) e.place(x, y, true); }; };

    Pair right, front, up, down;
    ears->at(45, 0, right), ears->at(0, 0, front), ears->at(0, 40, up), ears->at(0, -40, down);
    check(lag(right) > 8 && lag(right) < 40, "from the right the left ear hears it later", text("%.2f ms", lag(right) * 1000.0 / kRate));
    check(std::abs(lag(front)) <= 1, "from ahead both ears hear it at once", text("%.0f samples", lag(front)));

    auto noise = noiseBursts();
    auto r = run(ears, noise, bare, 2, still(1, 0)), l = run(ears, noise, bare, 2, still(-1, 0)), m = run(ears, noise, bare, 2, still(0, 0));
    auto u = run(ears, noise, bare, 2, still(0, 1)), d = run(ears, noise, bare, 2, still(0, -1));
    check(dbOf(rms(r, 1), rms(r, 0)) > 4 && dbOf(rms(l, 0), rms(l, 1)) > 4, "the near ear is the louder", text("right %.1f dB, left %.1f dB", dbOf(rms(r, 1), rms(r, 0)), dbOf(rms(l, 0), rms(l, 1))));
    check(std::fabs(dbOf(rms(u, 0), rms(u, 1))) < 1.5 && std::fabs(dbOf(rms(d, 0), rms(d, 1))) < 1.5, "up and down don't pull to a side", text("%.1f and %.1f dB", dbOf(rms(u, 0), rms(u, 1)), dbOf(rms(d, 0), rms(d, 1))));

    // What is left of height: the shape of the treble.
    double most = 0;
    std::string shape;
    for (float hz = 4000; hz < 14000; hz *= 1.06f) most = std::max(most, std::fabs(double(levelDb(up.l, hz) - levelDb(down.l, hz))));
    check(most > 6, "up and down differ in the treble", text("by up to %.1f dB between 4 and 14 kHz", most));

    // The correction is for all directions at once: their mean comes out flat.
    double worst = 0, at = 0;
    const Fir even = ears->correction(true, 0), push = ears->correction(false, 1);
    for (float hz = 200; hz < 12000; hz *= 1.12f) {
        double power = 0, weights = 0;
        Pair q;
        for (int el = -40; el <= 80; el += 20)
            for (int az = -180; az < 180; az += 20) {
                const double weight = std::cos(el * 0.0174533);
                ears->at(float(az), float(el), q);
                power += weight * (std::pow(10, levelDb(q.l, hz) / 10) + std::pow(10, levelDb(q.r, hz) / 10)) / 2, weights += weight;
            }
        const double off = std::fabs(10 * std::log10(power / weights) + levelDb(even, hz));
        if (off > worst) worst = off, at = hz;
    }
    check(worst < 2, "corrected, all directions together are flat", text("within %.1f dB, worst at %.0f Hz", worst, at));
    double least = 0, strongest = 0;
    for (float hz = 300; hz < 14000; hz *= 1.06f) least = std::min(least, double(levelDb(push, hz))), strongest = std::max(strongest, double(levelDb(push, hz)));
    check(strongest - least > 5, "the forward push has a shape", text("%.1f to %.1f dB", least, strongest));
    // The reflections: a single sample in, what comes out from 1 ms after the direct sound, to 25 ms.
    auto tick = std::make_shared<std::vector<float>>(kRate * 2 * 2);
    (*tick)[kRate] = (*tick)[kRate + 1] = 0.9f;  // half a second in
    Settings space;
    space.stereo = 0;
    auto e2 = run(ears, tick, space, 1, still(0, 0));
    space.room = false;
    auto e1 = run(ears, tick, space, 1, still(0, 0));
    double direct = 0, early = 0, wide = 0;
    for (size_t i = 0; i + 1 < e1.size(); i += 2) direct += e1[i] * e1[i], early += (e2[i] - e1[i]) * (e2[i] - e1[i]), wide += std::fabs(e2[i] - e2[i + 1]);
    check(10 * std::log10(early / direct) > -9 && 10 * std::log10(early / direct) < 3, "a room as at 1 m in one", text("%.1f dB to the direct sound", 10 * std::log10(early / direct)));
    check(wide > 0.05, "not the same in both ears, straight ahead", text("%.2f", wide));
    const Place edge = placeOf(1, 1, [] { Settings s; s.wider = 1; return s; }());
    check(std::fabs(edge.azimuth - 16.7) < 0.1 && std::fabs(edge.elevation - 9.6) < 0.1, "60 cm of screen at 100 cm", text("%.1f and %.1f degrees", edge.azimuth, edge.elevation));
    Settings pan = bare;
    pan.hrtf = false;
    auto p = run(ears, noise, pan, 2, still(0, 0));
    check(std::fabs(dbOf(rms(m, 0), rms(p, 0))) < 3, "ears and pan are as loud as one another", text("%.1f dB apart", dbOf(rms(m, 0), rms(p, 0))));

    // A steady tone while the window moves, the cues are switched, and it all stops: no clicks. A click is
    // energy far over the tone: its second difference against the still tone's.
    auto jerk = [](const std::vector<float> &v) {
        double most = 0;
        for (size_t i = size_t(0.3 * kRate) * 2; i + 4 < v.size(); ++i) most = std::max(most, std::fabs(double(v[i]) - 2.0 * v[i + 2] + v[i + 4]));
        return most;
    };
    Settings all;
    const double calm = std::max({jerk(run(ears, sine(400), all, 2, still(0, 0))), jerk(run(ears, sine(400), all, 2, still(0, 1))), jerk(run(ears, sine(400), all, 2, still(1, 0)))});
    const double moving = jerk(run(ears, sine(400), all, 4, [](Engine &e, double t) { e.place(float(std::sin(t * 9)), float(1.8 * std::sin(t * 7))); }));
    check(moving < calm * 3, "no clicks while it moves", text("%.5f moving, %.5f still", moving, calm));
    const double switched = jerk(run(ears, sine(400), all, 3, [&](Engine &e, double t) {
        Settings s = all;
        const int n = int(t * 5);
        s.hrtf = n % 2, s.flat = n % 3, s.tone = n % 4 > 1, s.original = n % 5 == 4;
        e.set(s), e.place(0.5f, 0.6f);
    }));
    check(switched < calm * 4, "no clicks when a cue is switched", text("%.5f switching, %.5f still", switched, calm));

    // Stereo: from the window's edges, whatever the window's place, and what both sides share left alone.
    auto only = [&](int ear) {
        auto v = std::make_shared<std::vector<float>>(*noise);
        for (size_t i = size_t(1 - ear); i < v->size(); i += 2) (*v)[i] = 0;
        return Loop(v);
    };
    auto lean = [&](const std::vector<float> &v) { return dbOf(rms(v, 1), rms(v, 0)); };  // to the right
    Settings st = bare;
    st.widthCm = 60, st.wider = 1.5f;
    std::string leans;
    bool order = true, near = true;
    for (float at : {-0.8f, 0.f, 0.8f}) {
        st.stereo = 1, st.window = 0.5f;
        const double left = lean(run(ears, only(0), st, 1.2, still(at, 0))), right = lean(run(ears, only(1), st, 1.2, still(at, 0)));
        st.stereo = 0;
        const double l1 = lean(run(ears, noise, st, 1.2, still(at - 0.5f, 0))), r1 = lean(run(ears, noise, st, 1.2, still(at + 0.5f, 0)));
        order &= left < right - 2, near &= std::fabs(left - l1) < 3 && std::fabs(right - r1) < 3;
        leans += text("%+.1f %+.1f ", left, right) + text("(alone %+.1f %+.1f)  ", l1, r1);
    }
    check(order, "left is left of right wherever the window is", leans + "dB to the right");
    check(near, "each side as if it stood alone at its edge", "within 3 dB of that");
    st.stereo = 1, st.window = 1;
    const auto whole = run(ears, noise, st, 1.2, still(0.3f, 0));
    st.stereo = 0;
    const auto one = run(ears, noise, st, 1.2, still(0.3f, 0));
    double off = 0;
    for (size_t i = 0; i < one.size(); ++i) off = std::max(off, std::fabs(double(one[i]) - whole[i]));
    check(off < 1e-4, "what both sides share is the same at any width", text("off by %.6f", off));
    // A knock on the left under a hum in both: each to its own place.
    auto mixed = std::make_shared<std::vector<float>>(*noise), hum = std::make_shared<std::vector<float>>(noise->size());
    for (size_t i = 0; i + 1 < mixed->size(); i += 2) {
        (*hum)[i] = (*hum)[i + 1] = float(0.1 * std::sin(6.283185307179586 * 300 * double(i / 2) / kRate));
        (*mixed)[i] += (*hum)[i], (*mixed)[i + 1] = (*hum)[i + 1];
    }
    Splitter split;
    double humC = 0, humSide = 0, noiseL = 0, noiseR = 0, back = 0;
    std::vector<float> l1(kBlock), r1(kBlock), c1(kBlock), a1(kBlock), b1(kBlock);
    for (size_t at = 0; at + kBlock * 2 <= mixed->size(); at += kBlock * 2) {
        for (size_t i = 0; i < size_t(kBlock); ++i) l1[i] = (*mixed)[at + i * 2], r1[i] = (*mixed)[at + i * 2 + 1];
        split.block(l1.data(), r1.data(), c1.data(), a1.data(), b1.data());
        for (size_t i = 0; i < size_t(kBlock); ++i) {
            const long was = long(at + i * 2) - 384 * 2;
            if (was < kRate) continue;
            back = std::max(back, std::fabs(double(c1[i]) + a1[i] - (*mixed)[size_t(was)]));
            humC += c1[i] * c1[i], humSide += b1[i] * b1[i], noiseL += a1[i] * a1[i], noiseR += b1[i] * b1[i];
        }
    }
    check(back < 1e-4, "the parts add up to the app's own", text("off by %.6f, 8 ms late", back));
    check(10 * std::log10(humC / humSide) > 8 && 10 * std::log10(noiseL / noiseR) > 8, "a noise on the left, a hum in both: told apart", text("hum in the middle by %.1f dB, noise left by %.1f dB", 10 * std::log10(humC / humSide), 10 * std::log10(noiseL / noiseR)));
    auto against = std::make_shared<std::vector<float>>(*noise);
    for (size_t i = 1; i < against->size(); i += 2) (*against)[i] *= -1;
    Settings amid;
    const double kept = dbOf(rms(run(ears, against, amid, 1.2, still(0, 0)), 0), rms(run(ears, noise, amid, 1.2, still(0, 0)), 0));
    check(kept > -20, "what is only width isn't lost", text("%.1f dB to the same sound in the middle", kept));

    // Larger ears: the notches lower by as much.
    Pair large;
    ears->at(0, 20, large, 1.2f);
    Pair usual;
    ears->at(0, 20, usual);
    double apart = 0;
    for (float hz = 1000; hz < 10000; hz *= 1.1f) apart = std::max(apart, std::fabs(double(levelDb(large.l, hz) - levelDb(usual.l, hz * 1.2f))));
    check(apart < 1.5, "ears a fifth larger do the same a fifth lower", text("within %.1f dB", apart));

    // Listeners made up, each with an own best choice, unsure as people are: what is learned from 80 answers has
    // to suit them better than what everyone starts with.
    int better = 0, worse = 0;
    double before = 0, after = 0;
    for (unsigned who = 0; who < 24; ++who) {
        std::mt19937 rng(who + 100);
        std::uniform_real_distribution<double> u(0, 1);
        Point own;
        for (double &v : own) v = u(rng);
        auto suits = [&](const Point &p) {  // the chance of hearing it right
            double d = 0;
            for (size_t i = 0; i < kDims; ++i) d += (p[i] - own[i]) * (p[i] - own[i]);
            return 0.2 + 0.65 * std::exp(-d / 0.5);
        };
        Learner learner;
        for (int i = 0; i < 80; ++i) {
            Answer a;
            a.at = learner.next(rng), a.truth = i % 5 < 2 ? 1 : i % 5 < 4 ? -1 : 0;
            const double chance = suits(a.at);
            a.height = u(rng) < chance ? a.truth : int(u(rng) * 3) - 1;
            a.front = u(rng) < chance ? 1 : u(rng) < 0.6 ? 0 : -1;
            learner.add(a);
        }
        const double was = suits(pointOf(Settings{})), now = suits(learner.best());
        before += was / 24, after += now / 24, better += now > was + 0.02, worse += now < was - 0.02;
    }
    check(after > before + 0.12 && better >= worse * 3, "made-up listeners are better off after 80 answers", text("heard right %.0f%% before, %.0f%% after; ", before * 100, after * 100) + text("%.0f better, %.0f worse of 24", better, worse));

    const std::string folder = std::filesystem::temp_directory_path() / ("audio-lab-check-" + std::to_string(getpid()));
    {
        Diary d(folder);
        Answer a;
        a.at = {0.25, 0.5, 0, 1, 0.125}, a.truth = -1, a.height = 1, a.front = -1;
        d.answer("teach", "try", 1, a, 1.5, Settings{}, "A \"sound\"", "ears"), d.answer("compare", "start", 1, a, 1.5, Settings{}, "s", "ears");
        d.answer("teach", "try", 2, a, 1.5, Settings{}, "s", "others");
        const auto back2 = Diary(folder).taught("ears");
        check(back2.size() == 1 && back2[0].at == a.at && back2[0].truth == -1 && back2[0].height == 1 && back2[0].front == -1, "what was taught is there the next time, these ears' only", text("%.0f answers", double(back2.size())));
        check(d.forget() && Diary(folder).taught("ears").empty(), "and set aside when asked", "0 answers");
    }
    std::filesystem::remove_all(folder);

    double last = 1e9;
    bool falls = true;
    std::string levels;
    for (float y : {1.f, 1.5f, 2.f, 3.f}) {
        const auto v = run(ears, noise, all, 2, still(0, y));
        const double now = rms(v, 0) + rms(v, 1);
        falls &= now < last, last = now;
        levels += text("%.1f ", dbOf(now, 1));
    }
    check(falls, "quieter the further off the screen", levels + "dB");

    auto t0 = std::chrono::steady_clock::now();
    const auto busy = run(ears, plucks(), all, 10, [](Engine &e, double t) { e.place(float(std::sin(t)), float(std::cos(t))); });
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    check(took < 2.5, "cheap enough", text("%.1f%% of a core, always moving", took * 10));
    const auto [low, high] = std::minmax_element(busy.begin(), busy.end());
    check(std::all_of(busy.begin(), busy.end(), [](float v) { return std::isfinite(v) && std::fabs(v) <= 1; }) && *high > 0.02f, "a good signal", text("%.2f to %.2f", *low, *high));
    std::printf("%s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}

}  // namespace audiolab
