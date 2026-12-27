#include "montage_graph.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string_view>

namespace swapp::montage {

namespace {

constexpr double kMinClip = 0.02, kMaxSeconds = 48 * 3600;

std::string str(int v) { return std::to_string(v); }
int even(int v) { return std::max(2, v & ~1); }

std::string colour(uint32_t rgb) {
    static const char *hex = "0123456789abcdef";
    std::string s = "0x";
    for (int shift = 20; shift >= 0; shift -= 4) s += hex[(rgb >> shift) & 15];
    return s;
}

// The rotation undone the way ffmpeg does it by itself.
std::string turn(int rotation) {
    switch (rotation) {
    case 90: return "transpose=cclock,";
    case 270: return "transpose=clock,";
    case 180: return "hflip,vflip,";
    default: return {};
    }
}

// Sound brought to one shape, so streams mix, cross-fade and join.
const std::string kAudioShape = "aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo";

// An expression as a filter's option: quoted, its commas escaped (as ffmpeg and mpv both take it).
std::string expr(const std::string &e) {
    std::string o = "'";
    for (const char c : e) {
        if (c == ',') o += '\\';
        o += c;
    }
    return o + "'";
}

// Exactly `seconds` of it. Never a bare apad (endless): beside a split it keeps ffmpeg 8 busy for ever.
std::string padded(double seconds) { return "apad=whole_dur=" + num(seconds) + ",atrim=duration=" + num(seconds); }

std::string silenceOf(double seconds) { return "anullsrc=r=48000:cl=stereo," + kAudioShape + ",atrim=duration=" + num(seconds); }

struct Stream {
    std::string v, a;
    double duration = 0;
};

// Collects a graph's inputs and chains, naming labels and mpv's track numbers as inputs are added.
struct Builder {
    const Lookup &sources;
    bool preview;
    int w, h;
    double fps;
    std::vector<Input> inputs;
    std::vector<std::string> chains;
    int vid = 1, aid = 1, serial = 0;

    std::string label(const char *prefix) { return prefix + str(serial++); }

    // The source cut to start..start+length: its picture's and sound's labels ("" where it has none).
    std::pair<std::string, std::string> input(uint32_t source, double start, double length) {
        const SourceInfo &s = *sources(source);
        const int i = int(inputs.size());
        inputs.push_back({source, start, length, s.still});
        std::string v, a;
        if (preview) {
            if (s.hasVideo) v = "vid" + str(vid);
            if (s.hasAudio) a = "aid" + str(aid);
            vid += s.videoStreams;
            aid += s.audioStreams;
        } else {
            if (s.hasVideo) v = str(i) + ":v:0";
            if (s.hasAudio) a = str(i) + ":a:0";
        }
        return {v, a};
    }

    std::string silence(double seconds) {
        const std::string out = label("sil");
        chains.push_back(silenceOf(seconds) + "[" + out + "]");
        return out;
    }

    // Several sounds as one, `seconds` long.
    std::string mix(const std::vector<std::string> &sounds, double seconds) {
        if (sounds.empty()) return silence(seconds);
        const std::string out = label("mix");
        std::string c;
        for (const auto &s : sounds) c += "[" + s + "]";
        if (sounds.size() > 1) c += "amix=inputs=" + str(int(sounds.size())) + ":normalize=0:duration=longest,";
        chains.push_back(c + padded(seconds) + "[" + out + "]");
        return out;
    }

    Stream section(const Section &s, double from, bool withAudio);
    std::string sounds(const std::vector<Sound> &list, double from, double seconds);
};

Stream Builder::section(const Section &s, double from, bool withAudio) {
    Stream out;
    const double total = s.length();
    from = std::clamp(from, 0.0, std::max(0.0, total - 1.0 / fps));
    out.duration = total - from;
    if (out.duration <= 0) return out;
    const std::string W = str(w), H = str(h), bg = colour(s.background), rate = num(fps);

    // The clips still to play; one after another without a gap or an effect they are joined as they are.
    std::vector<const Clip *> parts;
    bool plain = true;
    double end = 0;
    for (const Clip &c : s.clips) {
        if (std::abs(c.at - end) > 2e-3) plain = false;
        end = c.at + c.length();
        if (end <= from + 1e-3) continue;
        parts.push_back(&c);
        if (c.in.kind != Effect::None || c.out.kind != Effect::None) plain = false;
    }
    const bool sound = withAudio && !s.muted;
    // The picture as the timeline sees it: turned, cropped.
    auto cropped = [&](const Clip &c) {
        std::string o = preview ? turn(sources(c.source)->rotation) : "";
        if (c.cw > 0) o += "crop=" + str(c.cw) + ":" + str(c.ch) + ":" + str(c.cx) + ":" + str(c.cy) + ",";
        return o + "scale=" + W + ":" + H + ":force_original_aspect_ratio=decrease:force_divisible_by=2,";
    };
    // The common ending, so sections join and blend.
    auto finish = [&](const std::string &in) {
        const std::string v = label("tv");
        chains.push_back("[" + in + "]format=yuv420p,setsar=1,fps=" + rate + ",settb=AVTB[" + v + "]");
        return v;
    };

    if (plain) {
        std::string joined;
        for (const Clip *c : parts) {
            const double skip = std::max(0.0, from - c->at), length = c->length() - skip;
            const auto [vIn, aIn] = input(c->source, c->from + skip, length);
            const std::string v = label("v");
            // Fitted into the frame, centred over the background.
            chains.push_back("[" + vIn + "]setpts=PTS-STARTPTS," + cropped(*c) + "pad=" + W + ":" + H + ":(ow-iw)/2:(oh-ih)/2:color=" + bg + ",setsar=1,fps=" +
                             rate + ",format=yuv420p,tpad=stop_mode=clone:stop_duration=" + num(sources(c->source)->still ? length + 1 : 1) + ",trim=duration=" + num(length) + ",setpts=PTS-STARTPTS[" + v + "]");
            joined += "[" + v + "]";
            if (sound) {
                // Every part brings exactly its length of sound, silence where the file has none: the picture stays in step.
                const std::string a = label("a");
                chains.push_back((aIn.empty() ? silenceOf(length) : "[" + aIn + "]asetpts=PTS-STARTPTS," + kAudioShape + "," + padded(length)) + "[" + a + "]");
                joined += "[" + a + "]";
            }
        }
        const std::string v = label("cv");
        joined += "concat=n=" + str(int(parts.size())) + ":v=1:a=" + (sound ? "1[" : "0[") + v + "]";
        if (sound) out.a = label("ca"), joined += "[" + out.a + "]";
        chains.push_back(joined);
        out.v = finish(v);
        return out;
    }

    // Each clip a layer over the background where it plays. Its frames keep the clip's own time while its effects are drawn,
    // then move to where it plays.
    std::string cur = label("base");
    chains.push_back("color=c=" + bg + ":s=" + W + "x" + H + ":r=" + rate + ":d=" + num(out.duration) + ",format=yuva420p[" + cur + "]");
    struct Layer { std::string label, x, y; };
    std::vector<Layer> order;
    std::vector<std::string> heard;
    for (const Clip *cp : parts) {
        const Clip &c = *cp;
        const double skip = std::max(0.0, from - c.at), at = std::max(0.0, c.at - from), whole = c.length(), length = whole - skip;
        const std::string ein = num(c.in.seconds), eout = num(c.out.seconds), outAt = num(whole - c.out.seconds);
        const auto [vIn, aIn] = input(c.source, c.from + skip, length);

        // How far in it is, 0..1, for effects of a kind at `time`; "" without one.
        auto inOf = [&](Effect::Kind k, const std::string &time) { return c.in.kind != k ? std::string() : "clip(" + time + "/" + ein + ",0,1)"; };
        auto outOf = [&](Effect::Kind k, const std::string &time) {
            return c.out.kind != k ? std::string() : "clip((" + num(whole) + "-" + time + ")/" + eout + ",0,1)";
        };
        auto least = [](const std::string &a, const std::string &b) { return a.empty() ? b : b.empty() ? a : "min(" + a + "," + b + ")"; };

        std::string chain = "[" + vIn + "]setpts=PTS-STARTPTS+" + num(skip) + "/TB," + cropped(c) + "setsar=1,fps=" + rate + ",format=yuva420p";
        if (sources(c.source)->still) chain += ",tpad=stop_mode=clone:stop_duration=" + num(length + 1);
        // Blur: sharp mixed with blurred by how far in it is, and faded.
        if (const std::string sharp = least(inOf(Effect::Blur, "T"), outOf(Effect::Blur, "T")); !sharp.empty()) {
            const std::string a = label("b"), b = label("b"), blurred = label("b");
            chains.push_back(chain + ",split[" + a + "][" + b + "]");
            chains.push_back("[" + b + "]gblur=sigma=" + str(std::max(4, h / 18)) + "[" + blurred + "]");
            chain = "[" + a + "][" + blurred + "]blend=all_expr=" + expr("A*(" + sharp + ")+B*(1-(" + sharp + "))");
            if (c.in.kind == Effect::Blur) chain += ",fade=t=in:st=0:d=" + ein + ":alpha=1";
            if (c.out.kind == Effect::Blur) chain += ",fade=t=out:st=" + outAt + ":d=" + eout + ":alpha=1";
        }
        // Shrink: scaled about its centre (the overlay keeps it there).
        if (const std::string grow = least(inOf(Effect::Shrink, "t"), outOf(Effect::Shrink, "t")); !grow.empty()) {
            const std::string f = "max(0.02," + grow + ")";
            chain += ",scale=w=" + expr("max(2,trunc(iw*" + f + "/2)*2)") + ":h=" + expr("max(2,trunc(ih*" + f + "/2)*2)") + ":eval=frame";
        }
        const std::string layer = label("c");
        chains.push_back(chain + ",trim=duration=" + num(length) + ",setpts=PTS-" + num(skip) + "/TB+" + num(at) + "/TB[" + layer + "]");

        // Slide: the overlay moves it, in the clip's time (the overlay's clock less where the clip starts, plus what's skipped).
        const std::string u = "(t-" + num(at) + "+" + num(skip) + ")";
        std::string x = "(W-w)/2", y = "(H-h)/2";
        auto slide = [&](const Effect &e, const std::string &p) {
            if (p.empty()) return;
            if (e.dx) x += "+" + str(e.dx) + "*W*(1-" + p + ")";
            if (e.dy) y += "+" + str(e.dy) + "*H*(1-" + p + ")";
        };
        slide(c.in, inOf(Effect::Slide, u));
        slide(c.out, outOf(Effect::Slide, u));
        // Over the clip before it, or (that one going away) under it: only neighbours overlap, so the pile's top or bottom will do.
        const Layer l{layer, x, y};
        if (order.empty() || c.overPrevious) order.push_back(l);
        else order.insert(order.end() - 1, l);

        if (sound) {
            const std::string a = label("a");
            std::string ac = aIn.empty() ? silenceOf(length) : "[" + aIn + "]asetpts=PTS-STARTPTS," + kAudioShape + "," + padded(length);
            // Sound follows the picture in and out, in the clip's time.
            ac += ",asetpts=PTS-STARTPTS+" + num(skip) + "/TB";
            if (c.in.kind != Effect::None) ac += ",afade=t=in:st=0:d=" + ein;
            if (c.out.kind != Effect::None) ac += ",afade=t=out:st=" + outAt + ":d=" + eout;
            chains.push_back(ac + ",asetpts=PTS-STARTPTS,adelay=" + str(int(std::lround(at * 1000))) + ":all=1[" + a + "]");
            heard.push_back(a);
        }
    }
    for (const Layer &l : order) {
        const std::string next = label("o");
        chains.push_back("[" + cur + "][" + l.label + "]overlay=x=" + expr(l.x) + ":y=" + expr(l.y) + ":eof_action=pass:format=auto[" + next + "]");
        cur = next;
    }
    const std::string cut = label("t");
    chains.push_back("[" + cur + "]trim=duration=" + num(out.duration) + "[" + cut + "]");
    out.v = finish(cut);
    if (sound) out.a = mix(heard, out.duration);
    return out;
}

std::string Builder::sounds(const std::vector<Sound> &list, double from, double seconds) {
    std::vector<std::string> heard;
    for (const Sound &s : list) {
        if (s.at + s.length() <= from + 1e-3 || s.at - from >= seconds) continue;
        const double skip = std::max(0.0, from - s.at), at = std::max(0.0, s.at - from), length = s.length() - skip;
        const std::string in = input(s.source, s.from + skip, length).second, a = label("s");
        std::string c = "[" + in + "]asetpts=PTS-STARTPTS," + kAudioShape + ",atrim=duration=" + num(length) + ",asetpts=PTS-STARTPTS+" + num(skip) + "/TB";
        if (std::abs(s.volume - 1) > 1e-3) c += ",volume=" + num(s.volume);
        if (s.fadeIn > 0) c += ",afade=t=in:st=0:d=" + num(s.fadeIn);
        if (s.fadeOut > 0) c += ",afade=t=out:st=" + num(s.length() - s.fadeOut) + ":d=" + num(s.fadeOut);
        chains.push_back(c + ",asetpts=PTS-STARTPTS,adelay=" + str(int(std::lround(at * 1000))) + ":all=1[" + a + "]");
        heard.push_back(a);
    }
    return heard.empty() ? std::string() : mix(heard, seconds);
}

// ---- reading a timeline ----

struct Bad {
    std::string why;
};

double number(const stillwater::json::Value &v, const char *key, double lo, double hi) {
    const auto *n = v.get(key);
    if (!n || n->kind != stillwater::json::Value::Number || !std::isfinite(n->n) || n->n < lo || n->n > hi) throw Bad{std::string("a bad number: ") + key};
    return n->n;
}

bool flag(const stillwater::json::Value &v, const char *key) {
    const auto *b = v.get(key);
    return b && b->kind == stillwater::json::Value::Bool && b->b;
}

const std::vector<stillwater::json::Value> &array(const stillwater::json::Value &v, const char *key) {
    static const std::vector<stillwater::json::Value> none;
    const auto *a = v.get(key);
    return a && a->isArray() ? a->a : none;
}

Effect effect(const stillwater::json::Value &v, const char *key, double most) {
    Effect e;
    const auto *o = v.get(key);
    if (!o) return e;
    const std::string kind = o->str("kind"), side = o->str("side");
    e.kind = kind == "blur" ? Effect::Blur : kind == "shrink" ? Effect::Shrink : kind == "slide" ? Effect::Slide : Effect::None;
    if (e.kind == Effect::None) return e;
    e.seconds = std::min(number(*o, "seconds", 0, kMaxSeconds), most);
    if (e.seconds < 0.02) return {};
    e.dx = side == "left" ? -1 : side == "right" ? 1 : 0;
    e.dy = side == "up" ? -1 : side == "down" ? 1 : 0;
    return e;
}

// The app's name of a blend -> xfade's.
const std::map<std::string, std::string> kBlends = {
    {"cut", ""}, {"fade", "fade"}, {"dissolve", "dissolve"}, {"fade-black", "fadeblack"}, {"fade-white", "fadewhite"},
    {"wipe-left", "wipeleft"}, {"wipe-right", "wiperight"}, {"slide-left", "slideleft"}, {"slide-right", "slideright"},
    {"smooth-left", "smoothleft"}, {"circle-open", "circleopen"}, {"circle-close", "circleclose"}, {"radial", "radial"},
    {"pixelize", "pixelize"}, {"zoom-in", "zoomin"}, {"blur", "hblur"}, {"squeeze", "squeezeh"},
};

}  // namespace

std::string num(double v) {
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, std::isfinite(v) ? v : 0.0, std::chars_format::fixed, 3);
    return std::string(buf, r.ptr);
}

double Section::length() const {
    double end = 0;
    for (const Clip &c : clips) end = std::max(end, c.at + c.length());
    return end;
}

std::vector<double> Timeline::starts() const {
    std::vector<double> at;
    double end = 0;
    for (size_t i = 0; i < sections.size(); ++i) {
        at.push_back(i ? end - sections[i].joinSeconds : 0);
        end = at.back() + sections[i].length();
    }
    if (sections.empty())
        for (const Sound &s : sounds) end = std::max(end, s.at + s.length());
    at.push_back(end);
    return at;
}

double Timeline::length() const { return starts().back(); }

std::string parse(const stillwater::json::Value &v, const Lookup &sources, Timeline &out) {
    out = {};
    try {
        out.width = int(number(v, "width", 16, 7680)) & ~1;
        out.height = int(number(v, "height", 16, 7680)) & ~1;
        out.fps = number(v, "fps", 1, 120);
        out.wave = uint32_t(number(v, "wave", 0, 4294967295.0)) & 0xffffff;
        size_t n = 0;
        auto sourceOf = [&](const stillwater::json::Value &c, bool video) {
            const uint32_t id = uint32_t(number(c, "source", 0, 4294967295.0));
            const SourceInfo *s = sources(id);
            if (!s) throw Bad{"no such source"};
            if (!s->ok) throw Bad{"a source that isn't read, or can't be used"};
            if (video ? !s->hasVideo : !s->hasAudio) throw Bad{video ? "a clip without a picture" : "a sound without sound"};
            if (++n > 500) throw Bad{"at most 500 clips and sounds"};
            return std::pair{id, s};
        };
        // from..to within the source (a little over is the app's rounding: cut).
        auto range = [](const stillwater::json::Value &c, const SourceInfo &s, double &from, double &to) {
            from = number(c, "from", 0, kMaxSeconds);
            to = number(c, "to", 0, kMaxSeconds);
            if (s.duration > 0) {
                if (to > s.duration + 1) throw Bad{"past the source's end"};
                to = std::min(to, s.duration);
            }
            if (to - from < kMinClip) throw Bad{"too short a part"};
        };
        for (const auto &sv : array(v, "sections")) {
            Section s;
            s.background = uint32_t(number(sv, "background", 0, 4294967295.0)) & 0xffffff;
            s.muted = flag(sv, "muted");
            for (const auto &cv : array(sv, "clips")) {
                Clip c;
                const auto [id, src] = sourceOf(cv, true);
                c.source = id;
                range(cv, *src, c.from, c.to);
                c.at = number(cv, "at", 0, kMaxSeconds);
                if (!s.clips.empty() && c.at < s.clips.back().at) throw Bad{"clips out of order"};
                c.in = effect(cv, "entrance", c.length() / 2);
                c.out = effect(cv, "exit", c.length() / 2);
                c.overPrevious = flag(cv, "over");
                if (const auto &a = array(cv, "crop"); a.size() == 4) {
                    double r[4];
                    for (int i = 0; i < 4; ++i) r[i] = a[size_t(i)].kind == stillwater::json::Value::Number ? a[size_t(i)].n : -1;
                    if (r[0] < 0 || r[1] < 0 || r[2] < 2 || r[3] < 2 || r[0] + r[2] > src->width || r[1] + r[3] > src->height)
                        throw Bad{"a crop outside the picture"};
                    c.cx = int(r[0]) & ~1, c.cy = int(r[1]) & ~1, c.cw = int(r[2]) & ~1, c.ch = int(r[3]) & ~1;
                }
                s.clips.push_back(c);
            }
            if (s.clips.empty()) continue;
            const auto blend = kBlends.find(sv.str("join"));
            if (blend == kBlends.end()) throw Bad{"no such blend"};
            s.join = blend->second;
            if (!s.join.empty() && !out.sections.empty())
                s.joinSeconds = std::min({number(sv, "joinSeconds", 0, kMaxSeconds), out.sections.back().length() / 2, s.length() / 2});
            if (s.joinSeconds < 0.05) s.joinSeconds = 0;
            out.sections.push_back(std::move(s));
        }
        for (const auto &av : array(v, "sounds")) {
            Sound s;
            const auto [id, src] = sourceOf(av, false);
            s.source = id;
            range(av, *src, s.from, s.to);
            s.at = number(av, "at", 0, kMaxSeconds);
            s.volume = number(av, "volume", 0, 4);
            s.fadeIn = std::min(number(av, "fadeIn", 0, kMaxSeconds), s.length());
            s.fadeOut = std::min(number(av, "fadeOut", 0, kMaxSeconds), s.length());
            out.sounds.push_back(s);
        }
    } catch (const Bad &b) {
        return b.why;
    }
    return {};
}

Graph compile(const Timeline &t, const Lookup &sources, double from, Target target, int maxHeight) {
    Graph g;
    const double total = t.length();
    if (total <= 0) return g;
    int w = t.width, h = t.height;
    if (maxHeight > 0 && h > maxHeight) w = even(int(std::lround(double(w) * maxHeight / h))), h = even(maxHeight);
    Builder b{sources, target == Target::Preview, w, h, t.fps, {}, {}, 1, 1, 0};
    from = std::clamp(from, 0.0, std::max(0.0, total - (t.sections.empty() ? 0.05 : 1.0 / t.fps)));
    g.from = from;
    g.duration = total - from;

    std::string v, a;
    if (t.sections.empty()) {
        // Sounds alone show as their wave.
        const std::string heard = b.sounds(t.sounds, from, g.duration);
        if (heard.empty()) return g;
        const std::string shown = b.label("w");
        a = b.label("h"), v = b.label("w");
        b.chains.push_back("[" + heard + "]asplit[" + a + "][" + shown + "]");
        b.chains.push_back("[" + shown + "]showwaves=s=" + str(w) + "x" + str(h) + ":mode=cline:rate=" + num(t.fps) + ":colors=" + colour(t.wave) +
                           ":scale=sqrt,format=yuv420p[" + v + "]");
    } else {
        bool sound = !t.sounds.empty();
        for (const Section &s : t.sections)
            for (const Clip &c : s.clips) sound = sound || (!s.muted && sources(c.source)->hasAudio);
        // The sections still to play, each from where `from` falls in it, joined over what overlaps of the two: the blend, or
        // (from inside one) what's left of the section going out.
        const std::vector<double> starts = t.starts();
        double end = 0;  // where what is joined so far ends, from `from`
        for (size_t i = 0; i < t.sections.size(); ++i) {
            const Section &sec = t.sections[i];
            if (starts[i] + sec.length() <= from + 1e-3) continue;
            const double at = std::max(0.0, starts[i] - from);
            Stream s = b.section(sec, std::max(0.0, from - starts[i]), sound);
            if (s.v.empty()) continue;
            if (sound && s.a.empty()) s.a = b.silence(s.duration);
            if (v.empty()) {
                v = s.v, a = s.a, end = s.duration;
                continue;
            }
            const double overlap = end - at;
            const std::string nv = b.label("mv"), na = sound ? b.label("ma") : "";
            if (overlap >= 0.04 && !sec.join.empty()) {
                b.chains.push_back("[" + v + "][" + s.v + "]xfade=transition=" + sec.join + ":duration=" + num(overlap) + ":offset=" + num(at) + "[" + nv + "]");
                if (sound) b.chains.push_back("[" + a + "][" + s.a + "]acrossfade=d=" + num(overlap) + "[" + na + "]");
            } else {
                b.chains.push_back("[" + v + "][" + s.v + "]concat=n=2:v=1:a=0[" + nv + "]");
                if (sound) b.chains.push_back("[" + a + "][" + s.a + "]concat=n=2:v=0:a=1[" + na + "]");
            }
            v = nv, a = na, end = at + s.duration;
        }
        if (v.empty()) return g;
        if (sound)
            if (const std::string over = b.sounds(t.sounds, from, g.duration); !over.empty()) a = b.mix({a, over}, g.duration);
    }
    b.chains.push_back("[" + v + "]null[vo]");
    if (!a.empty()) b.chains.push_back("[" + a + "]anull[ao]");
    g.hasAudio = !a.empty();
    g.inputs = std::move(b.inputs);
    for (const auto &c : b.chains) g.filter += (g.filter.empty() ? "" : ";") + c;
    g.width = w, g.height = h, g.fps = t.fps;
    return g;
}

std::string edl(const std::string &path, const Input &in, double begins) {
    return "edl://%" + std::to_string(path.size()) + "%" + path + "," + num(in.start + begins) + "," + num(in.length);
}

SourceInfo readProbe(const std::string &flat) {
    // streams.stream.0.codec_type="video" ... format.duration="12.3"
    std::map<std::string, std::string> kv;
    size_t i = 0;
    while (i < flat.size()) {
        const size_t e = std::min(flat.find('\n', i), flat.size());
        const std::string line = flat.substr(i, e - i);
        i = e + 1;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string v = line.substr(eq + 1);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        kv[line.substr(0, eq)] = v;
    }
    auto real = [](const std::string &s) {
        double v = 0;
        std::from_chars(s.data(), s.data() + s.size(), v);
        return std::isfinite(v) ? v : 0.0;
    };
    auto ratio = [&](const std::string &s) {
        const size_t sl = s.find('/');
        const double d = sl == std::string::npos ? 1 : real(s.substr(sl + 1));
        return d > 0 ? real(s.substr(0, sl)) / d : 0.0;
    };
    SourceInfo o;
    o.duration = real(kv["format.duration"]);
    o.begins = real(kv["format.start_time"]);
    for (int n = 0; n < 64; ++n) {
        const std::string p = "streams.stream." + std::to_string(n) + ".";
        const auto type = kv.find(p + "codec_type");
        if (type == kv.end()) break;
        if (o.duration <= 0) o.duration = real(kv[p + "duration"]);
        if (type->second == "audio") {
            ++o.audioStreams;
            // ffmpeg can decode it only if it knows the codec.
            if (o.audioStreams == 1) o.hasAudio = real(kv[p + "sample_rate"]) > 0;
        } else if (type->second == "video") {
            ++o.videoStreams;
            const int w = int(real(kv[p + "width"])), h = int(real(kv[p + "height"]));
            if (o.videoStreams != 1 || kv[p + "disposition.attached_pic"] == "1" || w < 2 || h < 2) continue;
            o.hasVideo = true;
            int turned = 0;
            for (int d = 0; d < 8; ++d)
                if (const auto r = kv.find(p + "side_data_list.side_data." + std::to_string(d) + ".rotation"); r != kv.end())
                    turned = int(std::lround(real(r->second)));
            o.rotation = ((turned % 360) + 360) % 360;
            if (o.rotation % 90) o.rotation = 0;
            const bool side = o.rotation == 90 || o.rotation == 270;
            o.width = side ? h : w, o.height = side ? w : h;
            o.fps = ratio(kv[p + "avg_frame_rate"]);
            if (o.fps < 1 || o.fps > 1000) o.fps = ratio(kv[p + "r_frame_rate"]);
            if (o.fps < 1 || o.fps > 1000) o.fps = 30;
        }
    }
    o.ok = (o.hasVideo || o.hasAudio) && o.duration >= 0.05;
    return o;
}

}  // namespace swapp::montage
