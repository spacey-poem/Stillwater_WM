// stillwater-audio-lab: a window's sound heard where the window is, sideways and up and down, on
// earphones. Which cues it takes, how strong, and whether it's worth it, before any of it goes into the shell.
//
// Left, the screen with a window that plays. Drag it, or scroll: the strip goes to the next workspace
// and the window goes off the screen, up and down or sideways (R). Right, the cues, each with its
// switch and strength, and what the two ears' filters are at the moment.
//
// Two tests, twelve goes each, on the cues that are on:
//   Listen (T): the picture is hidden; was it up, in the middle or down?
//   Watch (W): the window slides up or down in view, and the sound goes with it or stays in the
//   middle: which? Eyes pull a sound to what moves, so this is the one that says what the session needs:
//   if you can't tell, the picture alone does the work.
//
// Teaching (L): a hidden sound; say where it was heard, up or down and in front, in the head or behind, with one
// click (or Q W E / A S D / Z X C, or the number pad). Each answer changes the ears it is made with (learn.hpp), for good: "Learned"
// among the presets. Test (K): those and the ones it began with, mixed, without saying which. Every answer is
// written to ~/.local/share/stillwater-audio-lab/answers.jsonl (--data DIR: elsewhere).
//
// Keys: 1-5 the sound, Space play or pause, C hold up against the app's own stereo, H F G B D M the cues, P the presets,
// E the next ears (--sofa more than once), R the strip's way, arrows / wheel a workspace on, S stereo or mono, O moves by
// itself, 0 back to the middle, T W the tests, Esc ends one, Q quits.
//
// Without a window: --check measures the engine, --wav OUT.wav [--file SONG] renders 12 s of the window
// going up and down, then sideways, --shot OUT.png [--test listen|watch|teach] saves the picture.
#include "engine.hpp"
#include "learn.hpp"
#include "sounds.hpp"

#include "xdg-shell-client-protocol.h"

#include <linux/input-event-codes.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/encode/SkPngEncoder.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <thread>

namespace audiolab {
int runChecks(const std::shared_ptr<Ears> &ears);
}
using namespace audiolab;

namespace {

constexpr float kPanel = 380, kPad = 16;
constexpr SkColor kBg = 0xff16181d, kPanelBg = 0xff1e2128, kField = 0xff2b2f39, kText = 0xffe6e8ee, kDim = 0xff9aa1b0,
                  kAccent = 0xff8cb8ff, kWarn = 0xffffb74d, kDesk = 0xff0c0d10;

// The earphones: a thread that asks the engine for 5 ms at a time.
class Output {
public:
    std::atomic<bool> failed{false};
    explicit Output(Engine &e) : engine_(e), thread_([this] { run(); }) {}
    ~Output() {
        stop_ = true;
        thread_.join();
    }

private:
    void run() {
        const pa_sample_spec spec{PA_SAMPLE_FLOAT32NE, kRate, 2};
        const uint32_t bytes = kBlock * 2 * 2 * sizeof(float);
        const pa_buffer_attr want{uint32_t(-1), bytes * 5, uint32_t(-1), bytes, uint32_t(-1)};
        int err = 0;
        pa_simple *pa = pa_simple_new(nullptr, "Audio lab", PA_STREAM_PLAYBACK, nullptr, "Audio lab", &spec, nullptr, &want, &err);
        std::vector<float> buffer(kBlock * 2 * 2);
        while (pa && !stop_) {
            engine_.render(buffer.data(), kBlock * 2);
            if (pa_simple_write(pa, buffer.data(), bytes, &err) < 0) break;
        }
        if (!stop_) std::fprintf(stderr, "no sound: %s\n", pa_strerror(err)), failed = true;
        if (pa) pa_simple_free(pa);
    }
    Engine &engine_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

struct App {
    Engine engine;
    Settings set;
    std::vector<std::shared_ptr<Ears>> ears;
    size_t earsAt = 0;
    int preset = 0;
    std::unique_ptr<Diary> diary;
    Learner learner;
    std::string earsName() const { return ears.empty() ? "none" : ears[earsAt]->name; }
    void recall() {
        learner = Learner{};
        if (diary)
            for (const Answer &a : diary->taught(earsName())) learner.add(a);
    }
    struct Sound {
        std::string name;
        Loop loop;
    };
    std::vector<Sound> sounds;
    size_t soundAt = 0;
    bool playing = true;
    std::unique_ptr<Output> output;

    int w = 1240, h = 940, buf = 1;
    bool running = true, dirty = true, configured = false, framePending = false, moving = false;
    double px = -1, py = -1;
    sk_sp<SkTypeface> face;

    // The window, in half screens from the middle, right and up; and how far the strip has gone.
    float homeX = 0, homeY = 0;
    bool row = false, orbit = false;
    float strip = 0, stripSpeed = 0;
    int stripTo = 0;
    double wheelSum = 0, orbitAt = 0;

    struct Hit {
        SkRect r;
        std::function<void()> click;
    };
    std::vector<Hit> hits;
    struct Track {
        SkRect r;
        float *value;
        float min, max;
    };
    std::vector<Track> tracks;
    float *sliding = nullptr;
    bool dragging = false;
    float grabX = 0, grabY = 0;
    SkRect screen{};

    // A test under way.
    enum Test { None, Listen, Watch, Teach, Compare } test = None;
    bool grid() const { return test == Teach || test == Compare; }
    Settings before;           // what was set when it began
    Point trying{}, learned{};
    struct Score {
        int goes = 0, front = 0, behind = 0, height = 0;
    } scores[2];               // Compare: what it began with, what it learned
    float told = 0;            // Teach: where it really was, shown for a moment
    int toldTruth = 0;
    std::vector<int> goes;  // Listen: -1, 0, 1. Watch: bit 0 the window goes up, bit 1 the sound with it.
    size_t go = 0;
    float goTime = 0;
    int right = 0;
    std::vector<std::string> results;
    std::mt19937 rng{std::random_device{}()};

    using Clock = std::chrono::steady_clock;
    Clock::time_point last = Clock::now();

    float x() const { return homeX - (row ? 2 * strip : 0); }
    float y() const { return homeY + (row ? 0 : 2 * strip); }  // the strip goes on downwards: what was here goes up

    // ---------- what it does ----------
    void apply() { engine.set(set), dirty = true; }
    void pick(size_t i) {
        if (i >= sounds.size() || test) return;
        soundAt = i, engine.sound(sounds[i].loop), dirty = true;
    }
    void step(int by) {
        if (test) return;
        orbit = false, stripTo = std::clamp(stripTo + by, -1, 1), dirty = true;
    }
    // The same sound, three ways: a screen in a room, that without any height, and no room (as the lab began).
    static constexpr const char *kPresets[] = {"In a room", "No height", "No room", "Learned"};
    void choose(int n) {
        if (test) return;
        const Settings had = set;
        set = Settings{};
        set.hrtf = !ears.empty(), set.volume = had.volume, set.window = had.window, set.stereo = had.stereo, preset = n;
        if (n == 1) set.taller = 0, set.tone = false;
        if (n == 3) put(learner.best(), set);
        if (n == 2) set.room = set.forward = false, set.wider = 2.7f, set.taller = 3.6f;
        apply();
    }
    void centre() { homeX = homeY = 0, stripTo = 0, orbit = false, dirty = true; }
    void nextEars() {
        if (test || ears.empty()) return;
        earsAt = (earsAt + 1) % ears.size(), engine.ears(ears[earsAt]), recall(), dirty = true;
        if (preset == 3) choose(3);
    }
    std::string cues() const {
        std::string s = set.hrtf ? "ears" : "pan";
        if (set.hrtf && ears.size() > 1) s += " " + std::to_string(earsAt + 1);
        if (set.hrtf && set.forward) s += " + forward";
        if (set.hrtf && set.room) s += " + room";
        if (set.tone) s += " + tone " + std::to_string(int(std::lround(set.toneDb))) + " dB";
        return s + ", " + "height x" + std::to_string(set.taller).substr(0, 3) + ", " + sounds[soundAt].name;
    }
    void begin(Test t) {
        if (test || (t >= Teach && ears.empty()) || (t == Compare && !learner.count())) return;
        before = set;
        centre(), strip = 0, stripSpeed = 0, set.original = false, playing = true;
        apply();
        goes.clear();
        for (int i = 0; i < 12; ++i) goes.push_back(t == Listen ? i % 3 - 1 : i % 4);
        if (t == Teach) {  // up and down twice as often as the middle
            goes.clear();
            for (int i = 0; i < 40; ++i) goes.push_back(i % 5 < 2 ? 1 : i % 5 < 4 ? -1 : 0);
        }
        if (t == Compare) {  // tens: which ears; ones: the height, and one
            goes.clear(), scores[0] = scores[1] = Score{}, learned = learner.best();
            for (int i = 0; i < 24; ++i) goes.push_back(i / 12 * 10 + i % 3);
        }
        std::shuffle(goes.begin(), goes.end(), rng);
        test = t, go = 0, right = 0, goTime = 0, told = 0;
        if (grid()) ready();
        engine.play(false);
    }
    int truth() const { return test == Teach || test == Listen ? goes[go] : test == Compare ? goes[go] % 10 - 1 : 0; }
    // The ears the next go is made with; it's silent meanwhile.
    void ready() {
        set = Settings{};
        set.volume = before.volume, set.window = before.window, set.stereo = before.stereo;
        if (test == Teach) trying = learner.next(rng);
        else trying = goes[go] >= 10 ? learned : pointOf(Settings{});
        put(trying, set), apply();
    }
    void heard(int height, int front) {
        if (!grid() || !answerable()) return;
        const Answer a{trying, truth(), height, front};
        const double took = goTime - gap();
        if (test == Teach) {
            if (diary) diary->answer("teach", "try", go + 1, a, took, set, sounds[soundAt].name, earsName());
            learner.add(a), told = 0.9f, toldTruth = a.truth;
            if (diary) {
                Settings s = set;
                put(learner.best(), s), diary->model(s, learner.count(), earsName());
            }
        } else {
            const bool mine = goes[go] >= 10;
            if (diary) diary->answer("compare", mine ? "learned" : "start", go + 1, a, took, set, sounds[soundAt].name, earsName());
            Score &s = scores[mine];
            ++s.goes, s.front += front == 1, s.behind += front == -1, s.height += height == a.truth;
        }
        goTime = 0, engine.play(false), dirty = true;
        if (++go == goes.size()) end(true);
        else ready();
    }
    void forget() {
        if (test || !diary || !learner.count() || !diary->forget()) return;
        recall();
        results.clear();
        if (preset == 3) choose(0);
        dirty = true;
    }
    void end(bool whole) {
        if (grid()) {
            const bool taught = test == Teach && go > 0, compared = test == Compare && whole;
            const int was = preset;
            if (compared) {
                char s[200];
                std::snprintf(s, sizeof s, "Learned %d in front, %d right height: Started with %d in front, %d right height (of 12 each)", scores[1].front, scores[1].height, scores[0].front, scores[0].height);
                results.insert(results.begin(), s);
                if (results.size() > 5) results.pop_back();
                std::snprintf(s, sizeof s, "\"learned\":{\"front\":%d,\"behind\":%d,\"height\":%d},\"start\":{\"front\":%d,\"behind\":%d,\"height\":%d},\"of\":12", scores[1].front, scores[1].behind, scores[1].height,
                              scores[0].front, scores[0].behind, scores[0].height);
                if (diary) diary->note("result", s);
            }
            test = None, set = before, homeX = homeY = 0, told = 0;
            if (taught || (compared && was == 3)) choose(3);
            else apply();
            engine.place(0, 0, true), engine.play(playing), dirty = true;
            return;
        }
        if (whole) {
            // 8 of 12 with three answers, 10 of 12 with two: under 2 in 100 by luck.
            const int need = test == Listen ? 8 : 10;
            results.insert(results.begin(), std::string(test == Listen ? "Listen " : "Watch ") + std::to_string(right) + "/12 " +
                                                (right >= need ? "heard" : "not told from luck") + ": " + cues());
            if (results.size() > 5) results.pop_back();
        }
        test = None, homeX = homeY = 0;
        engine.place(0, 0, true), engine.play(playing), dirty = true;
    }
    static constexpr float kGap = 0.35f, kSlide = 1.1f;
    float gap() const { return kGap + (test == Teach ? 0.6f : 0.f); }  // Teach: time to see where it was
    bool answerable() const { return test && goTime > (test == Watch ? kGap + 0.6f + kSlide : gap() + 0.2f); }
    void answer(int a) {
        if (!answerable()) return;
        if (diary) {
            const int was = test == Listen ? goes[go] : goes[go] >> 1;
            diary->note(test == Listen ? "listen" : "watch", "\"truth\":" + std::to_string(was) + ",\"answer\":" + std::to_string(a) + ",\"cues\":\"" + cues() + "\"");
        }
        right += a == (test == Listen ? goes[go] : goes[go] >> 1);
        goTime = 0, engine.play(false), dirty = true;
        if (++go == goes.size()) end(true);
    }
    // Where the window of a Watch test is.
    float slid() const {
        const float t = std::clamp((goTime - kGap - 0.6f) / kSlide, 0.f, 1.f);
        return t * t * (3 - 2 * t) * (goes[go] & 1 ? 0.85f : -0.85f);
    }

    // One step of everything that moves; true while something does.
    bool animate(float dt) {
        if (test) {
            const float before = goTime;
            goTime += dt, told = std::max(0.f, told - dt);
            const bool starts = before < gap() && goTime >= gap();
            const float at = test != Watch ? float(truth()) * 0.85f : (goes[go] & 2 ? slid() : 0.f);
            // It jumps while it's silent, and each go begins at the sound's beginning.
            engine.place(0, at, goTime < gap() || starts);
            if (starts) engine.sound(sounds[soundAt].loop), engine.play(true);
            return true;
        }
        bool m = false;
        if (orbit) {
            orbitAt += dt;
            homeX = 0.85f * float(std::sin(orbitAt * 0.9)), homeY = 0.85f * float(std::cos(orbitAt * 0.9));
            m = true;
        }
        const float to = float(stripTo);
        for (float left = dt; left > 0; left -= 0.004f) {
            const float d = std::min(left, 0.004f);
            stripSpeed += ((to - strip) * 110 - stripSpeed * 21) * d, strip += stripSpeed * d;
        }
        if (std::fabs(to - strip) < 5e-4f && std::fabs(stripSpeed) < 5e-3f) strip = to, stripSpeed = 0;
        else m = true;
        engine.place(x(), y());
        const auto now = Clock::now();
        if (placedX != x() || placedY != y()) placedX = x(), placedY = y(), changed = now;
        return m || now - changed < std::chrono::milliseconds(150);  // the readout is the engine's: a moment behind
    }
    float placedX = 0, placedY = 0;
    Clock::time_point changed{};

    // ---------- the picture ----------
    static SkPaint fill(SkColor c) {
        SkPaint p;
        p.setColor(c);
        p.setAntiAlias(true);
        return p;
    }
    static SkPaint line(SkColor c, float w) {
        SkPaint p = fill(c);
        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(w);
        return p;
    }
    float measure(const std::string &s, float size) const { return SkFont(face, size).measureText(s.data(), s.size(), SkTextEncoding::kUTF8); }
    // align: 0 left, 1 centre, 2 right of x; y is the baseline.
    void text(SkCanvas *c, const std::string &s, float x, float y, float size, SkColor col, int align = 0) const {
        SkFont f(face, size);
        f.setSubpixel(true);
        f.setEdging(SkFont::Edging::kAntiAlias);
        c->drawSimpleText(s.data(), s.size(), SkTextEncoding::kUTF8, x - measure(s, size) * float(align) / 2.f, y, f, fill(col));
    }
    void button(SkCanvas *c, SkRect r, const std::string &label, bool on, std::function<void()> click, bool enabled = true) {
        const bool hover = enabled && r.contains(float(px), float(py));
        c->drawRoundRect(r, 8, 8, fill(on ? kAccent : hover ? 0xff3a404d : kField));
        text(c, label, r.centerX(), r.centerY() + 4.5f, measure(label, 13) > r.width() - 8 ? 11.5f : 13.f, !enabled ? 0xff626876 : on ? kDesk : kText, 1);
        if (enabled) hits.push_back({r, std::move(click)});
    }

    void window(SkCanvas *c, float ax, float ay, SkColor col, const std::string &label) const {
        const float cx = screen.centerX() + ax * screen.width() / 2, cy = screen.centerY() - ay * screen.height() / 2;
        const float f = set.window / 2;
        const SkRect r = SkRect::MakeXYWH(cx - screen.width() * f, cy - screen.height() * f, screen.width() * 2 * f, screen.height() * 2 * f);
        c->drawRoundRect(r, 7, 7, fill(col));
        for (int side = -1; side <= 1; side += 2)  // where the app's left and right are heard from
            c->drawCircle(cx + float(side) * f * set.stereo * screen.width(), cy, 4, fill(side < 0 ? kAccent : kWarn));
        text(c, label, cx, cy - 10, 13, kText, 1);
    }

    // Where was it heard? Across: behind to in front; down: up to down.
    void drawGrid(SkCanvas *c, SkRect v) {
        static const char *across[] = {"Behind me", "In my head", "In front"}, *down[] = {"Up", "Middle", "Down"}, *keys[] = {"Q", "W", "E", "A", "S", "D", "Z", "X", "C"};
        text(c, std::to_string(go + 1) + " of " + std::to_string(goes.size()) + (test == Teach ? ", " + std::to_string(learner.count()) + " answers so far" : ""), v.centerX(), v.top() + 34, 14, kDim, 1);
        text(c, "Where did you hear it?", v.centerX(), v.top() + 64, 20, kText, 1);
        const float gw = std::min(v.width() - 120, 660.f), cw = (gw - 80 - 20) / 3, ch = std::min(130.f, (v.height() - 240) / 3), x0 = v.centerX() - gw / 2 + 80, y0 = v.top() + 126;
        for (int i = 0; i < 3; ++i) {
            text(c, across[i], x0 + float(i) * (cw + 10) + cw / 2, y0 - 12, 14, kText, 1);
            text(c, down[i], x0 - 14, y0 + float(i) * (ch + 10) + ch / 2 + 5, 14, kText, 2);
        }
        for (int i = 0; i < 9; ++i) {
            const SkRect r = SkRect::MakeXYWH(x0 + float(i % 3) * (cw + 10), y0 + float(i / 3) * (ch + 10), cw, ch);
            button(c, r, keys[i], false, [this, i] { heard(1 - i / 3, i % 3 - 1); }, answerable());
            if (told > 0 && i % 3 == 2 && 1 - i / 3 == toldTruth) c->drawRoundRect(r, 8, 8, line(kAccent, 3));
        }
        const float by = y0 + 3 * (ch + 10) + 26;
        text(c, told > 0 ? "It was there" : answerable() ? "It plays on until you answer. Go by the first impression." : "Listen...", v.centerX(), by, 14, told > 0 ? kAccent : kDim, 1);
        if (diary && diary->failed) text(c, "The answers can't be written: " + diary->folder(), v.centerX(), by + 24, 13, kWarn, 1);
        else if (output && output->failed) text(c, "No sound server: nothing is playing", v.centerX(), by + 24, 13, kWarn, 1);
    }

    void drawView(SkCanvas *c, SkRect v) {
        c->save();
        c->clipRect(v);
        const bool hidden = test != None && test != Watch;
        // Room for one whole screen on either side, both ways.
        const float sw = std::min((v.width() - 20) / 3.1f, (v.height() - 90) / 3.f * 1.6f), sh = sw / 1.6f;
        const float k = test == Watch ? 1.9f : 1.f;
        screen = SkRect::MakeXYWH(v.centerX() - sw * k / 2, v.centerY() + 4 - sh * k / 2, sw * k, sh * k);
        if (!test)
            for (int i = -2; i <= 2; ++i) {  // the workspaces, going by
                const float at = float(i) - strip;
                if (std::fabs(at) > 1.01f) continue;
                c->drawRoundRect(screen.makeOffset(row ? at * sw : 0, row ? 0 : at * sh).makeInset(3, 3), 6, 6, line(0xff2b2f39, 1));
            }
        if (grid()) {
            c->restore();
            return drawGrid(c, v);
        }
        c->drawRoundRect(screen, 8, 8, fill(kDesk));
        c->drawRoundRect(screen, 8, 8, line(kDim, 1.5f));
        if (!hidden) window(c, test ? 0 : x(), test ? slid() : y(), playing || test ? 0xff3f6fb5 : 0xff4a4f5c, sounds[soundAt].name);
        c->restore();
        if (test) {
            const char *ask = test == Listen ? "Where was it?" : "Did the sound go with the window?";
            text(c, std::to_string(go + 1) + " of " + std::to_string(goes.size()), v.centerX(), v.top() + 34, 14, kDim, 1);
            text(c, ask, v.centerX(), v.top() + 64, 20, kText, 1);
            const float by = v.bottom() - 62, bw = 150, gap = 12;
            const bool on = answerable();
            if (test == Listen) {
                static const char *names[] = {"Up  (Up key)", "Middle  (Space)", "Down  (Down key)"};
                for (int i = 0; i < 3; ++i) button(c, SkRect::MakeXYWH(v.centerX() + float(i) * (bw + gap) - 1.5f * bw - gap, by, bw, 38), names[i], false, [this, i] { answer(1 - i); }, on);
            } else {
                button(c, SkRect::MakeXYWH(v.centerX() - bw - gap / 2, by, bw, 38), "Yes, with it  (Y)", false, [this] { answer(1); }, on);
                button(c, SkRect::MakeXYWH(v.centerX() + gap / 2, by, bw, 38), "No, it stayed  (N)", false, [this] { answer(0); }, on);
            }
            return;
        }
        Pair p;
        Place at;
        Fir correction;
        engine.heard(p, correction, at);
        char s[200];
        std::snprintf(s, sizeof s, "%.0f\u00b0 %s   %.0f\u00b0 %s   tone %+.1f dB   %+.1f dB   low pass %s", std::fabs(at.azimuth), at.azimuth < 0 ? "left" : "right", std::fabs(at.elevation),
                      at.elevation < 0 ? "down" : "up", at.toneDb, at.gainDb, at.lowpass > 19000 ? "off" : (std::to_string(int(at.lowpass / 100) * 100) + " Hz").c_str());
        text(c, s, v.centerX(), v.top() + 26, 13, kDim, 1);
        text(c, output && output->failed ? "No sound server: nothing is playing" : "Drag the window, or scroll. Wear earphones: on speakers the ear filters are wrong.", v.centerX(), v.bottom() - 14, 13,
             output && output->failed ? kWarn : kDim, 1);
    }

    void cue(SkCanvas *c, float x, float &y, const char *name, bool *on, const char *key, std::function<void()> click) {
        const SkRect r = SkRect::MakeXYWH(x, y, kPanel - 2 * kPad, 26), box = SkRect::MakeXYWH(x, y + 4, 32, 18);
        c->drawRoundRect(box, 9, 9, fill(*on ? kAccent : kField));
        c->drawCircle(*on ? box.right() - 9 : box.left() + 9, box.centerY(), 6, fill(*on ? kDesk : kDim));
        text(c, name, x + 42, y + 18, 13.5f, test ? kDim : kText);
        text(c, key, r.right(), y + 18, 12, kDim, 2);
        if (!test) hits.push_back({r, std::move(click)});
        y += 28;
    }
    void slider(SkCanvas *c, float x, float &y, const char *name, float *v, float min, float max, const char *unit) {
        const float right = x + kPanel - 2 * kPad;
        text(c, name, x + 42, y + 13, 12, kDim);
        if (grid()) {  // its place would say which ears these are
            y += 22;
            return;
        }
        const SkRect t = SkRect::MakeXYWH(x + 150, y + 7, right - x - 150 - (std::strlen(unit) > 5 ? 84 : 58), 4);
        const float at = t.left() + t.width() * (*v - min) / (max - min);
        c->drawRoundRect(t, 2, 2, fill(kField));
        c->drawRoundRect(SkRect::MakeLTRB(t.left(), t.top(), at, t.bottom()), 2, 2, fill(kAccent));
        c->drawCircle(at, t.centerY(), 6, fill(kAccent));
        char s[40];
        std::snprintf(s, sizeof s, max < 2 ? "%.2f%s" : max <= 5 ? "%.1f%s" : "%.0f%s", *v * (*unit == '%' ? 100 : 1), unit);
        if (*unit == '%') std::snprintf(s, sizeof s, "%.0f%%", *v * 100);
        text(c, s, right, y + 13, 12, kText, 2);
        if (!test) tracks.push_back({t.makeOutset(8, 9), v, min, max});
        y += 22;
    }

    // What each ear's filter does, 500 Hz to 16 kHz: sideways they part, up and down they change alike.
    void curves(SkCanvas *c, SkRect r) {
        c->drawRoundRect(r, 8, 8, fill(kDesk));
        if (test) return text(c, "hidden during the test", r.centerX(), r.centerY() + 4, 12, kDim, 1);
        Pair p;
        Place at;
        Fir correction;
        engine.heard(p, correction, at);
        if (p.l.empty()) return;
        auto xOf = [&](float hz) { return r.left() + r.width() * std::log2(hz / 500) / 5; };
        for (float hz : {1000.f, 2000.f, 4000.f, 8000.f}) {
            c->drawLine(xOf(hz), r.top(), xOf(hz), r.bottom() - 15, line(0xff22252d, 1));
            text(c, std::to_string(int(hz / 1000)) + " kHz", xOf(hz), r.bottom() - 4, 10, kDim, 1);
        }
        std::vector<std::complex<float>> f(2048), front(2048);
        c->save();
        c->clipRect(r);
        for (int ear = 0; ear < 2; ++ear) {
            const Fir &h = ear ? p.r : p.l;
            std::fill(f.begin(), f.end(), 0.f);
            for (size_t i = 0; i < std::min(f.size(), h.size()); ++i) f[i] = h[i];
            fft(f);
            // As heard: with the corrections that are on.
            if (ear == 0) {
                for (size_t i = 0; i < correction.size(); ++i) front[i] = correction[i];
                fft(front);
            }
            SkPathBuilder path;
            for (size_t i = 22; i < 684; ++i) {
                const float hz = float(i) * kRate / 2048, level = 10 * std::log10(std::norm(f[i] * front[i]) + 1e-9f);
                const SkPoint q{xOf(hz), r.top() + (r.height() - 15) * (0.42f - level / 70)};
                if (i == 22) path.moveTo(q);
                else path.lineTo(q);
            }
            c->drawPath(path.detach(), line(ear ? kWarn : kAccent, 1.6f));
        }
        c->restore();
        text(c, "left ear", r.left() + 8, r.top() + 15, 11, kAccent);
        text(c, "right ear", r.left() + 56, r.top() + 15, 11, kWarn);
    }

    void toggle(bool &b) {
        if (test) return;
        b = !b, apply();
    }

    void draw(SkCanvas *c) {
        hits.clear(), tracks.clear();
        c->clear(kBg);
        drawView(c, SkRect::MakeWH(float(w) - kPanel, float(h)));
        const float left = float(w) - kPanel, x = left + kPad, width = kPanel - 2 * kPad;
        c->drawRect(SkRect::MakeLTRB(left, 0, float(w), float(h)), fill(kPanelBg));
        float y = 14;
        const float bw = (width - 8) / 2, tw = (width - 16) / 3;
        for (size_t i = 0; i < sounds.size(); ++i)
            button(c, SkRect::MakeXYWH(x + float(i % 3) * (tw + 8), y + float(i / 3) * 36, tw, 30), std::to_string(i + 1) + "  " + sounds[i].name, i == soundAt, [this, i] { pick(i); }, !test);
        y += float((sounds.size() + 2) / 3) * 36 + 2;
        button(c, SkRect::MakeXYWH(x, y, bw, 30), playing ? "Pause  (Space)" : "Play  (Space)", false, [this] { key(XKB_KEY_space); }, !test);
        button(c, SkRect::MakeXYWH(x + bw + 8, y, bw, 30), "The app's own  (C)", set.original, [this] { toggle(set.original); }, !test);
        y += 42;
        for (int i = 0; i < 4; ++i) {
            const float pw = (width - 24) / 4;
            button(c, SkRect::MakeXYWH(x + float(i) * (pw + 8), y, pw, 28), kPresets[i], preset == i, [this, i] { choose(i); }, !test && (i < 3 || learner.count()));
        }
        y += 36;
        cue(c, x, y, "Ear filters (off: plain pan)", &set.hrtf, "H", [this] { toggle(set.hrtf); });
        slider(c, x, y, "Screen away", &set.distanceCm, 30, 300, " cm");
        slider(c, x, y, "Screen width", &set.widthCm, 25, 150, " cm");
        slider(c, x, y, "Sideways", &set.wider, 0, 4, " x");
        slider(c, x, y, "Height", &set.taller, 0, 4, " x");
        slider(c, x, y, "Window width", &set.window, 0.1f, 1, "%");
        slider(c, x, y, "Ear size", &set.earSize, 0.8f, 1.25f, " x");
        slider(c, x, y, "Stereo width", &set.stereo, 0, 3, " x window");
        cue(c, x, y, "The room around the screen", &set.room, "M", [this] { toggle(set.room); });
        slider(c, x, y, "How much", &set.roomAmount, 0, 1, "%");
        cue(c, x, y, "Pushed forward", &set.forward, "G", [this] { toggle(set.forward); });
        slider(c, x, y, "How much", &set.forwardAmount, 0, 2, "%");
        cue(c, x, y, "Ears' own colour out", &set.flat, "F", [this] { toggle(set.flat); });
        cue(c, x, y, "Brighter up, duller down", &set.tone, "B", [this] { toggle(set.tone); });
        slider(c, x, y, "At the edge", &set.toneDb, 0, 12, " dB");
        cue(c, x, y, "Fades off the screen", &set.distance, "D", [this] { toggle(set.distance); });
        slider(c, x, y, "A screen away", &set.farDb, 0, 40, " dB");
        slider(c, x, y, "Volume", &set.volume, 0, 1, "%");
        y += 6;
        button(c, SkRect::MakeXYWH(x, y, bw, 30), row ? "Strip: sideways  (R)" : "Strip: up, down  (R)", false, [this] { key(XKB_KEY_r); }, !test);
        button(c, SkRect::MakeXYWH(x + bw + 8, y, bw, 30), "Move by itself  (O)", orbit, [this] { key(XKB_KEY_o); }, !test);
        y += 38;
        const std::string whose = ears.empty() ? "no ears" : "Ears: " + ears[earsAt]->name;
        if (ears.size() > 1) button(c, SkRect::MakeXYWH(x, y, width, 28), whose + (ears.size() > 1 ? "  (E: next)" : ""), false, [this] { nextEars(); }, !test && ears.size() > 1), y += 36;
        curves(c, SkRect::MakeXYWH(x, y, width, 64));
        y += 72;
        button(c, SkRect::MakeXYWH(x, y, bw, 30), test ? "End  (Esc)" : "Teach it  (L)", test != None, [this] { test ? end(false) : begin(Teach); }, test || !ears.empty());
        button(c, SkRect::MakeXYWH(x + bw + 8, y, bw, 30), "Test what it learned  (K)", false, [this] { begin(Compare); }, !test && learner.count());
        y += 36;
        button(c, SkRect::MakeXYWH(x, y, tw, 26), "Listen  (T)", false, [this] { begin(Listen); }, !test);
        button(c, SkRect::MakeXYWH(x + tw + 8, y, tw, 26), "Watch  (W)", false, [this] { begin(Watch); }, !test);
        button(c, SkRect::MakeXYWH(x + 2 * (tw + 8), y, tw, 26), "Forget all", false, [this] { forget(); }, !test && learner.count());
        y += 44;
        if (results.empty() && !test) text(c, learner.count() ? std::to_string(learner.count()) + " answers have taught it" : "Nothing taught yet", y + 4 > float(h) ? 16 : x, y + 4 > float(h) ? 60 : y, 12, kDim);
        // No room under the buttons on a short screen: over the picture's corner.
        const bool low = y + 34 * float(results.size()) > float(h);
        const float rx = low ? 16 : x;
        if (low) y = 60;
        for (const std::string &r : results) {
            const size_t cut = r.find(": ");
            text(c, r.substr(0, cut), rx, y, 12.5f, kText);
            text(c, r.substr(cut + 2), rx, y + 15, 11, kDim);
            y += 34;
        }
    }

    // ---------- input ----------
    void slide() {
        for (const Track &t : tracks)
            if (t.value == sliding) {
                *sliding = t.min + (t.max - t.min) * std::clamp((float(px) - t.r.left() - 8) / (t.r.width() - 16), 0.f, 1.f);
                return apply();
            }
    }
    void motion() {
        dirty = true;
        if (sliding) slide();
        if (dragging) {
            homeX = std::clamp((float(px) - screen.centerX()) / screen.width() * 2 - grabX, -3.f, 3.f);
            homeY = std::clamp((screen.centerY() - float(py)) / screen.height() * 2 - grabY, -3.f, 3.f);
        }
    }
    void press(uint32_t button) {
        dirty = true;
        if (button != BTN_LEFT) return;
        const float fx = float(px), fy = float(py);
        for (const Track &t : tracks)
            if (t.r.contains(fx, fy)) return sliding = t.value, slide();
        for (const Hit &hit : hits)
            if (hit.r.contains(fx, fy)) return std::function<void()>(hit.click)();
        if (test || fx > float(w) - kPanel) return;
        // The strip's way is taken into the window's own place, so what is under the pointer stays there.
        const float nx = (fx - screen.centerX()) / screen.width() * 2, ny = (screen.centerY() - fy) / screen.height() * 2, wx = x(), wy = y();
        const bool on = std::fabs(nx - wx) < set.window && std::fabs(ny - wy) < set.window;
        orbit = false, strip = stripSpeed = 0, stripTo = 0;
        homeX = on ? wx : nx, homeY = on ? wy : ny, grabX = nx - homeX, grabY = ny - homeY, dragging = true;
    }
    void release(uint32_t) { sliding = nullptr, dragging = false, dirty = true; }
    void wheel(bool, double v) {
        wheelSum += v;
        if (std::fabs(wheelSum) >= 10) step(wheelSum > 0 ? 1 : -1), wheelSum = 0;
    }
    void key(xkb_keysym_t sym) {
        dirty = true;
        if (sym == XKB_KEY_q && !grid()) return void(running = false);
        if (test) {
            if (grid()) {
                static const xkb_keysym_t keys[3][9] = {{XKB_KEY_q, XKB_KEY_w, XKB_KEY_e, XKB_KEY_a, XKB_KEY_s, XKB_KEY_d, XKB_KEY_z, XKB_KEY_x, XKB_KEY_c},
                                                        {XKB_KEY_KP_7, XKB_KEY_KP_8, XKB_KEY_KP_9, XKB_KEY_KP_4, XKB_KEY_KP_5, XKB_KEY_KP_6, XKB_KEY_KP_1, XKB_KEY_KP_2, XKB_KEY_KP_3},
                                                        {XKB_KEY_KP_Home, XKB_KEY_KP_Up, XKB_KEY_KP_Prior, XKB_KEY_KP_Left, XKB_KEY_KP_Begin, XKB_KEY_KP_Right, XKB_KEY_KP_End, XKB_KEY_KP_Down, XKB_KEY_KP_Next}};
                for (const auto &row : keys)
                    for (int i = 0; i < 9; ++i)
                        if (sym == row[i]) return heard(1 - i / 3, i % 3 - 1);
            }
            if (sym == XKB_KEY_Escape) return end(false);
            if (test == Listen) {
                if (sym == XKB_KEY_Up) answer(1);
                if (sym == XKB_KEY_space) answer(0);
                if (sym == XKB_KEY_Down) answer(-1);
            } else {
                if (sym == XKB_KEY_y) answer(1);
                if (sym == XKB_KEY_n) answer(0);
            }
            return;
        }
        switch (sym) {
        case XKB_KEY_1: case XKB_KEY_2: case XKB_KEY_3: case XKB_KEY_4: case XKB_KEY_5: pick(sym - XKB_KEY_1); break;
        case XKB_KEY_space: playing = !playing, engine.play(playing); break;
        case XKB_KEY_c: toggle(set.original); break;
        case XKB_KEY_h: toggle(set.hrtf); break;
        case XKB_KEY_g: toggle(set.forward); break;
        case XKB_KEY_s:
            if (!test) set.stereo = set.stereo > 0 ? 0.f : 1.f, apply();
            break;
        case XKB_KEY_p: choose((preset + 1) % (learner.count() ? 4 : 3)); break;
        case XKB_KEY_f: toggle(set.flat); break;
        case XKB_KEY_b: toggle(set.tone); break;
        case XKB_KEY_d: toggle(set.distance); break;
        case XKB_KEY_m: toggle(set.room); break;
        case XKB_KEY_e: nextEars(); break;
        case XKB_KEY_r: centre(), strip = stripSpeed = 0, row = !row; break;
        case XKB_KEY_o: {
            const bool on = !orbit;
            centre(), orbit = on;
            break;
        }
        case XKB_KEY_0: centre(); break;
        case XKB_KEY_Up: case XKB_KEY_Left: step(-1); break;
        case XKB_KEY_Down: case XKB_KEY_Right: step(1); break;
        case XKB_KEY_l: begin(Teach); break;
        case XKB_KEY_k: begin(Compare); break;
        case XKB_KEY_t: begin(Listen); break;
        case XKB_KEY_w: begin(Watch); break;
        default: break;
        }
    }

    // ---------- Wayland ----------
    wl_display *dpy = nullptr;
    wl_compositor *comp = nullptr;
    wl_shm *shm = nullptr;
    xdg_wm_base *wm = nullptr;
    wl_seat *seat = nullptr;
    wl_pointer *ptr = nullptr;
    wl_keyboard *kbd = nullptr;
    wl_surface *surf = nullptr;
    xkb_context *xkb = nullptr;
    xkb_keymap *keymap = nullptr;
    xkb_state *xstate = nullptr;
    struct Buffer {
        wl_buffer *wl = nullptr;
        void *map = nullptr;
        size_t size = 0;
        int w = 0, h = 0;
        bool busy = false;
    } buffers[2];

    Buffer *buffer(int bw, int bh);
    void present();
};

const wl_buffer_listener kBuffer = {[](void *d, wl_buffer *) { static_cast<App::Buffer *>(d)->busy = false; }};

App::Buffer *App::buffer(int bw, int bh) {
    for (Buffer &b : buffers) {
        if (b.busy) continue;
        if (b.wl && b.w == bw && b.h == bh) return &b;
        if (b.wl) wl_buffer_destroy(b.wl), munmap(b.map, b.size);
        b = Buffer{};
        const size_t size = size_t(bw) * size_t(bh) * 4;
        const int fd = memfd_create("audio-lab", MFD_CLOEXEC);
        if (fd < 0) return nullptr;
        void *map = ftruncate(fd, off_t(size)) == 0 ? mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
        if (map != MAP_FAILED) {
            wl_shm_pool *pool = wl_shm_create_pool(shm, fd, int(size));
            b.wl = wl_shm_pool_create_buffer(pool, 0, bw, bh, bw * 4, WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(pool);
            wl_buffer_add_listener(b.wl, &kBuffer, &b);
            b.map = map, b.size = size, b.w = bw, b.h = bh;
        }
        close(fd);
        return b.wl ? &b : nullptr;
    }
    return nullptr;
}

const wl_callback_listener kFrame = {[](void *d, wl_callback *cb, uint32_t) {
    wl_callback_destroy(cb);
    static_cast<App *>(d)->framePending = false;
}};

void App::present() {
    Buffer *b = buffer(w * buf, h * buf);
    if (!b) return;  // both with the compositor: again after a release
    auto s = SkSurfaces::WrapPixels(SkImageInfo::MakeN32Premul(b->w, b->h), b->map, size_t(b->w) * 4);
    s->getCanvas()->scale(float(buf), float(buf));
    const auto t = Clock::now();
    const float dt = moving ? std::min(0.05f, std::chrono::duration<float>(t - last).count()) : 0.016f;  // woken: one frame's step
    last = t;
    moving = animate(dt);
    draw(s->getCanvas());
    wl_surface_set_buffer_scale(surf, buf);
    wl_surface_attach(surf, b->wl, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, b->w, b->h);
    wl_callback_add_listener(wl_surface_frame(surf), &kFrame, this);
    wl_surface_commit(surf);
    b->busy = framePending = true;
    dirty = moving;
}

App &app(void *d) { return *static_cast<App *>(d); }

const xdg_wm_base_listener kWm = {[](void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }};
const xdg_surface_listener kXs = {[](void *d, xdg_surface *xs, uint32_t serial) {
    xdg_surface_ack_configure(xs, serial);
    app(d).configured = app(d).dirty = true;
}};
const xdg_toplevel_listener kTop = {
    [](void *d, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
        if (w > 0) app(d).w = w;
        if (h > 0) app(d).h = h;
    },
    [](void *d, xdg_toplevel *) { app(d).running = false; }, nullptr, nullptr};

const wl_keyboard_listener kKb = {
    [](void *d, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
        App &a = app(d);
        void *map = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ? mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
        close(fd);
        if (map == MAP_FAILED) return;
        xkb_keymap *km = xkb_keymap_new_from_string(a.xkb, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        munmap(map, size);
        if (!km) return;
        xkb_state_unref(a.xstate);
        xkb_keymap_unref(a.keymap);
        a.keymap = km;
        a.xstate = xkb_state_new(km);
    },
    [](void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {},
    [](void *, wl_keyboard *, uint32_t, wl_surface *) {},
    [](void *d, wl_keyboard *, uint32_t, uint32_t, uint32_t k, uint32_t state) {
        App &a = app(d);
        if (a.xstate && state == WL_KEYBOARD_KEY_STATE_PRESSED) a.key(xkb_state_key_get_one_sym(a.xstate, k + 8));
    },
    [](void *d, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
        if (app(d).xstate) xkb_state_update_mask(app(d).xstate, dep, lat, lock, 0, 0, group);
    },
    nullptr};  // no repeat_info: the seat is bound at version 1

void pointerTo(App &a, wl_fixed_t x, wl_fixed_t y) {
    a.px = wl_fixed_to_double(x), a.py = wl_fixed_to_double(y);
    a.motion();
}
const wl_pointer_listener kPt = {
    [](void *d, wl_pointer *, uint32_t, wl_surface *, wl_fixed_t x, wl_fixed_t y) { pointerTo(app(d), x, y); },
    [](void *d, wl_pointer *, uint32_t, wl_surface *) {
        app(d).px = app(d).py = -1;
        app(d).dirty = true;
    },
    [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) { pointerTo(app(d), x, y); },
    [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t button, uint32_t state) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) app(d).press(button);
        else app(d).release(button);
    },
    [](void *d, wl_pointer *, uint32_t, uint32_t axis, wl_fixed_t v) { app(d).wheel(axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_to_double(v)); },
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

const wl_seat_listener kSeat = {[](void *d, wl_seat *seat, uint32_t caps) {
    App &a = app(d);
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a.kbd) wl_keyboard_add_listener(a.kbd = wl_seat_get_keyboard(seat), &kKb, &a);
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !a.ptr) wl_pointer_add_listener(a.ptr = wl_seat_get_pointer(seat), &kPt, &a);
}, nullptr};

const wl_output_listener kOutput = {
    [](void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {},
    [](void *, wl_output *, uint32_t, int32_t, int32_t, int32_t) {},
    [](void *, wl_output *) {},
    [](void *d, wl_output *, int32_t scale) {  // the sharpest monitor's: drawn once, scaled down elsewhere
        app(d).buf = std::max(app(d).buf, scale);
        app(d).dirty = true;
    },
    nullptr, nullptr};

const wl_registry_listener kReg = {
    [](void *d, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
        App &a = app(d);
        auto is = [&](const wl_interface &i) { return !std::strcmp(iface, i.name); };
        if (is(wl_compositor_interface)) a.comp = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, std::min(version, 4u)));
        else if (is(wl_shm_interface)) a.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
        else if (is(xdg_wm_base_interface)) {
            a.wm = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, 1));
            xdg_wm_base_add_listener(a.wm, &kWm, &a);
        } else if (is(wl_seat_interface) && !a.seat) {
            a.seat = static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, 1));
            wl_seat_add_listener(a.seat, &kSeat, &a);
        } else if (is(wl_output_interface) && version >= 2) {
            wl_output_add_listener(static_cast<wl_output *>(wl_registry_bind(reg, name, &wl_output_interface, 2)), &kOutput, &a);
        }
    },
    [](void *, wl_registry *, uint32_t) {}};

int runWindow(App &a) {
    a.dpy = wl_display_connect(nullptr);
    if (!a.dpy) {
        std::fprintf(stderr, "no Wayland display (--check, --wav and --shot need none)\n");
        return 1;
    }
    a.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    wl_registry_add_listener(wl_display_get_registry(a.dpy), &kReg, &a);
    wl_display_roundtrip(a.dpy);
    wl_display_roundtrip(a.dpy);  // the outputs' scales
    if (!a.comp || !a.shm || !a.wm) {
        std::fprintf(stderr, "the compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
        return 1;
    }
    a.surf = wl_compositor_create_surface(a.comp);
    xdg_surface *xs = xdg_wm_base_get_xdg_surface(a.wm, a.surf);
    xdg_surface_add_listener(xs, &kXs, &a);
    xdg_toplevel *top = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(top, &kTop, &a);
    xdg_toplevel_set_app_id(top, "stillwater-audio-lab");
    xdg_toplevel_set_title(top, "Audio lab");
    xdg_toplevel_set_min_size(top, 900, 780);
    wl_surface_commit(a.surf);
    while (a.running && wl_display_dispatch(a.dpy) >= 0)
        if (a.configured && a.dirty && !a.framePending) a.present();
    wl_display_disconnect(a.dpy);
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    App a;
    bool check = false, bad = false;
    std::string shot, wav, file, testName, data, error;
    std::vector<std::string> sofas;
    for (int i = 1; i < argc && !bad; ++i) {
        const std::string o = argv[i];
        if (o == "--check") {
            check = true;
            continue;
        }
        const char *v = i + 1 < argc ? argv[++i] : nullptr;
        if (!v) bad = true;
        else if (o == "--file") file = v;
        else if (o == "--sofa") sofas.push_back(v);
        else if (o == "--wav") wav = v;
        else if (o == "--data") data = v;
        else if (o == "--shot") shot = v;
        else if (o == "--test") testName = v;
        else if (o == "--size") bad = std::sscanf(v, "%dx%d", &a.w, &a.h) != 2 || a.w < 900 || a.h < 700 || a.w > 8192 || a.h > 8192;
        else if (o == "--volume") a.set.volume = std::clamp(float(std::atof(v)) / 100, 0.f, 1.f);
        else if (o == "--at") bad = std::sscanf(v, "%f,%f", &a.homeX, &a.homeY) != 2;
        else bad = true;
    }
    if (bad) {
        std::fprintf(stderr, "usage: %s [--file SONG] [--sofa EARS.sofa]... [--data DIR] [--volume PERCENT] [--size WxH] [--check | --wav OUT.wav | --shot OUT.png [--at X,Y] [--test listen|watch|teach]]\n", argv[0]);
        return 2;
    }
    if (sofas.empty()) sofas.push_back("/usr/share/libmysofa/default.sofa");
    for (const std::string &s : sofas) {
        if (auto e = Ears::open(s, error)) a.ears.push_back(std::move(e));
        else std::fprintf(stderr, "%s\n", error.c_str());
    }
    if (check) return a.ears.empty() ? 1 : runChecks(a.ears[0]);
    if (a.ears.empty()) a.set.hrtf = false;
    a.sounds = {{"Noise bursts", noiseBursts()}, {"Stereo tune", plucks()}, {"Dull voice", dullVoice()}, {"Left, right", leftRight()}};
    if (!file.empty()) {
        const Loop l = fromFile(file, error);
        if (!l) return std::fprintf(stderr, "%s\n", error.c_str()), 1;
        a.sounds.push_back({"Your file", l}), a.soundAt = 4;
    }
    if (!a.ears.empty()) a.engine.ears(a.ears[0]);
    a.engine.set(a.set), a.engine.sound(a.sounds[a.soundAt].loop);

    if (!wav.empty()) {
        std::vector<float> out(size_t(12 * kRate / kBlock * kBlock) * 2);
        for (size_t i = 0; i < out.size(); i += kBlock * 2) {
            const double t = double(i / 2) / kRate;
            const float v = float(std::sin(t * 6.283185307179586 / 6));
            a.engine.place(t < 6 ? 0 : v, t < 6 ? v : 0, i == 0);
            a.engine.render(out.data() + i, kBlock);
        }
        if (writeWav(wav, out)) return 0;
        return std::fprintf(stderr, "can't write %s\n", wav.c_str()), 1;
    }
    auto fonts = SkFontMgr_New_FontConfig(nullptr, SkFontScanner_Make_FreeType());
    a.face = fonts->matchFamilyStyle("sans-serif", SkFontStyle::Normal());
    if (!a.face) a.face = fonts->legacyMakeTypeface(nullptr, SkFontStyle::Normal());
    if (!shot.empty()) {
        if (!testName.empty()) {
            a.begin(testName == "watch" ? App::Watch : testName == "teach" ? App::Teach : App::Listen);
            a.animate(2.3f);
        }
        std::vector<float> out(kRate / kBlock * kBlock * 2);
        a.engine.place(a.x(), a.y(), true), a.engine.render(out.data(), int(out.size() / 2));
        SkBitmap bm;
        bm.allocN32Pixels(a.w, a.h);
        SkCanvas c(bm);
        a.draw(&c);
        SkFILEWStream f(shot.c_str());
        if (f.isValid() && SkPngEncoder::Encode(&f, bm.pixmap(), {})) return 0;
        return std::fprintf(stderr, "can't write %s\n", shot.c_str()), 1;
    }
    // What was taught before is what it starts with.
    a.diary = std::make_unique<Diary>(data), a.recall();
    if (a.learner.count()) a.choose(3);
    a.output = std::make_unique<Output>(a.engine);
    return runWindow(a);
}
