// The timeline's graph (montage_graph.*): what is refused, and real ffmpeg over what it compiles: lengths, colours at given
// times, sound. Clips are made in a folder of its own. Each case is its own ffmpeg, all at once.
#include "../montage_graph.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <map>

using namespace swapp::montage;
namespace fs = std::filesystem;
namespace json = stillwater::json;

static int bad = 0;
#define CHECK(x) do { if (!(x)) ++bad, std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); } while (0)

static std::string run(const std::string &cmd, int *code = nullptr) {
    std::string o;
    FILE *p = ::popen(cmd.c_str(), "r");
    char b[65536];
    for (size_t n; (n = std::fread(b, 1, sizeof b, p)) > 0;) o.append(b, n);
    const int rc = ::pclose(p);
    if (code) *code = rc;
    return o;
}

int main() {
    char tmpl[] = "/tmp/montage-test-XXXXXX";
    const fs::path dir = ::mkdtemp(tmpl);
    const std::string ff = "ffmpeg -nostdin -v error -y ", x264 = " -c:v libx264 -preset ultrafast -crf 10 -pix_fmt yuv420p ";
    auto at = [&](const char *n) { return (dir / n).string(); };
    std::map<uint32_t, std::string> paths{{1, at("red.mp4")}, {2, at("blue.mp4")}, {3, at("tone.wav")}, {4, at("turned.mp4")}, {5, at("silent.mp4")}, {6, at("still.png")}};
    CHECK(::system((ff + "-f lavfi -i color=red:s=320x180:r=30:d=3 -f lavfi -i sine=440:d=3 -shortest -c:a aac" + x264 + paths[1]).c_str()) == 0);
    CHECK(::system((ff + "-f lavfi -i color=blue:s=320x180:r=25:d=3 -f lavfi -i sine=880:d=3 -shortest -c:a aac" + x264 + paths[2]).c_str()) == 0);
    CHECK(::system((ff + "-f lavfi -i sine=220:d=5 " + paths[3]).c_str()) == 0);
    // Stored lying (green left, white right), shown standing: green on one end only.
    CHECK(::system((ff + "-f lavfi -i color=lime:s=160x180:r=30:d=2 -f lavfi -i color=white:s=160x180:r=30:d=2 -filter_complex hstack" + x264 + at("lying.mp4")).c_str()) == 0);
    CHECK(::system((ff + "-display_rotation 90 -i " + at("lying.mp4") + " -c copy " + paths[4]).c_str()) == 0);
    CHECK(::system((ff + "-f lavfi -i color=lime:s=320x180:r=30:d=2" + x264 + paths[5]).c_str()) == 0);

    CHECK(::system((ff + "-f lavfi -i color=white:s=320x180 -frames:v 1 " + paths[6]).c_str()) == 0);

    std::map<uint32_t, SourceInfo> infos;
    for (auto &[id, p] : paths) infos[id] = readProbe(run("ffprobe -v error -of flat -show_streams -show_format " + p));
    infos[6] = {};
    infos[6].ok = infos[6].hasVideo = infos[6].still = true, infos[6].duration = 3600, infos[6].width = 320, infos[6].height = 180, infos[6].videoStreams = 1;
    CHECK(infos[1].ok && infos[1].hasVideo && infos[1].hasAudio && infos[1].width == 320 && std::abs(infos[1].fps - 30) < .01 && std::abs(infos[1].duration - 3) < .1);
    CHECK(infos[3].ok && !infos[3].hasVideo && infos[3].hasAudio);
    CHECK(infos[4].width == 180 && infos[4].height == 320 && infos[4].rotation == 90);
    CHECK(!infos[5].hasAudio);
    CHECK(!readProbe("").ok);
    const Lookup look = [&](uint32_t id) { const auto i = infos.find(id); return i == infos.end() ? nullptr : &i->second; };

    auto clip = [](int src, double from, double to, double where, const std::string &more = "") {
        return "{\"source\":" + std::to_string(src) + ",\"from\":" + num(from) + ",\"to\":" + num(to) + ",\"at\":" + num(where) + ",\"over\":true" + more + "}";
    };
    auto section = [](const std::string &clips, const std::string &join = "cut", double s = 0, bool muted = false) {
        return "{\"background\":65280,\"muted\":" + std::string(muted ? "true" : "false") + ",\"join\":\"" + join + "\",\"joinSeconds\":" + num(s) + ",\"clips\":[" + clips + "]}";
    };
    auto whole = [](const std::string &sections, const std::string &sounds = "", int w = 320, int h = 180) {
        return "{\"width\":" + std::to_string(w) + ",\"height\":" + std::to_string(h) + ",\"fps\":30,\"wave\":16711680,\"sections\":[" + sections + "],\"sounds\":[" + sounds + "]}";
    };
    auto fx = [](const char *which, const char *kind, double s, const char *side = "left") {
        return std::string(",\"") + which + "\":{\"kind\":\"" + kind + "\",\"seconds\":" + num(s) + ",\"side\":\"" + side + "\"}";
    };
    auto why = [&](const std::string &j) { Timeline t; return parse(json::parse(j), look, t); };

    // Refused.
    CHECK(why(whole(section(clip(1, 0, 3, 0)))).empty());
    CHECK(!why(whole(section(clip(9, 0, 3, 0)))).empty());
    CHECK(!why(whole(section(clip(1, 0, 30, 0)))).empty());
    CHECK(!why(whole(section(clip(1, 2, 1, 0)))).empty());
    CHECK(!why(whole(section(clip(3, 0, 1, 0)))).empty());
    CHECK(!why(whole(section(clip(1, 0, 1, 0), "movie=/etc/passwd", 1))).empty());
    CHECK(!why(whole(section(clip(1, 0, 1, 0, ",\"crop\":[300,0,100,100]")))).empty());
    CHECK(!why(whole(section(clip(1, 0, 1, 2) + "," + clip(1, 0, 1, 0)))).empty());
    CHECK(!why(whole(section(clip(1, 0, 1, 0)), "", 99999)).empty());
    CHECK(!why("null").empty());
    {  // an effect of an unknown kind is none, a too long one is cut
        Timeline t;
        CHECK(parse(json::parse(whole(section(clip(1, 0, 2, 0, fx("entrance", "geq=1", 1) + fx("exit", "blur", 9))))), look, t).empty());
        CHECK(t.sections[0].clips[0].in.kind == Effect::None && std::abs(t.sections[0].clips[0].out.seconds - 1) < 1e-6);
    }
    CHECK(edl("/a,b;c", {1, 0.5, 2}) == "edl://%6%/a,b;c,0.500,2.000");
    CHECK(edl("swfile://3", {1, 0.5, 2}, 1.4) == "edl://%10%swfile://3,1.900,2.000");

    struct Look { double t; int x, y; char want; };  // r g b w k; '?' anything
    auto render = [&](const char *name, const std::string &j, double from, double length, std::vector<Look> looks, int audioHz = 0) {
        return std::async(std::launch::async, [=, &look, &paths] {
            int wrong = 0;
            auto fail = [&](const std::string &w) { ++wrong, std::fprintf(stderr, "FAIL %s: %s\n", name, w.c_str()); };
            Timeline t;
            if (const std::string w = parse(json::parse(j), look, t); !w.empty()) return fail(w), wrong;
            const Graph g = compile(t, look, from, Target::Export);
            if (std::abs(g.duration - length) > 0.01) fail("length " + num(g.duration));
            std::string cmd = "timeout 20 ffmpeg -nostdin -v error ";
            for (const Input &i : g.inputs) cmd += (i.still ? std::string() : "-ss " + num(i.start) + " -t " + num(i.length)) + " -i " + paths[i.source] + " ";
            cmd += "-filter_complex \"" + g.filter + "\" ";
            int code = 0;
            const std::string px = run(cmd + "-map '[vo]' -f rawvideo -pix_fmt rgb24 -" + (g.hasAudio ? " -map '[ao]' -f null /dev/null" : ""), &code);
            if (code) return fail("ffmpeg: " + g.filter), wrong;
            const size_t frame = size_t(g.width) * g.height * 3;
            const double secs = double(px.size() / frame) / g.fps;
            if (std::abs(secs - length) > 0.1) fail("it is " + num(secs) + " s long");
            for (const Look &l : looks) {
                const size_t o = size_t(std::lround(l.t * g.fps)) * frame + (size_t(l.y) * g.width + l.x) * 3;
                if (o + 3 > px.size()) { fail("no frame"); continue; }
                const auto *p = reinterpret_cast<const unsigned char *>(px.data() + o);
                const bool r = p[0] > 170, gr = p[1] > 170, b = p[2] > 170;
                const char is = r && gr && b ? 'w' : r && !gr && !b ? 'r' : gr && !r && !b ? 'g' : b && !r && !gr ? 'b' : !(p[0] > 60) && !(p[1] > 60) && !(p[2] > 60) ? 'k' : '~';
                if (is != l.want) fail("at " + num(l.t) + " (" + std::to_string(l.x) + "," + std::to_string(l.y) + ") " + is + " not " + l.want + " [" +
                                       std::to_string(p[0]) + " " + std::to_string(p[1]) + " " + std::to_string(p[2]) + "]");
            }
            if (g.hasAudio != (audioHz != 0)) fail("sound");
            return wrong;
        });
    };
    std::vector<std::future<int>> all;
    const std::string two = clip(1, 0, 2, 0) + "," + clip(2, 0.5, 2.5, 2);
    all.push_back(render("joined", whole(section(two)), 0, 4, {{1, 160, 90, 'r'}, {3, 160, 90, 'b'}}, 1));
    all.push_back(render("from the middle", whole(section(two)), 1.5, 2.5, {{0, 160, 90, 'r'}, {1, 160, 90, 'b'}}, 1));
    all.push_back(render("muted", whole(section(two, "cut", 0, true)), 0, 4, {{1, 1, 1, 'r'}}));
    all.push_back(render("silent file", whole(section(clip(5, 0, 1, 0) + "," + clip(1, 0, 1, 1))), 0, 2, {{0.5, 9, 9, 'g'}, {1.5, 9, 9, 'r'}}, 1));
    // A cropped square in a wide frame: the background at the sides.
    all.push_back(render("crop", whole(section(clip(1, 0, 1, 0, ",\"crop\":[70,0,180,180]"))), 0, 1, {{0.5, 160, 90, 'r'}, {0.5, 10, 90, 'g'}}, 1));
    // Blue slides in from the right over red's last second.
    const std::string slide = clip(1, 0, 2, 0, fx("exit", "blur", 1)) + "," + clip(2, 0, 2, 1, fx("entrance", "slide", 1, "right"));
    all.push_back(render("slide in", whole(section(slide)), 0, 3, {{0.5, 160, 90, 'r'}, {1.5, 300, 90, 'b'}, {2.5, 10, 90, 'b'}}, 1));
    all.push_back(render("slide in, from inside it", whole(section(slide)), 1.5, 1.5, {{0.03, 300, 90, 'b'}, {1, 10, 90, 'b'}}, 1));
    all.push_back(render("shrink", whole(section(clip(1, 0, 2, 0, fx("exit", "shrink", 1)))), 0, 2, {{0.5, 5, 5, 'r'}, {1.5, 5, 5, 'g'}, {1.5, 160, 90, 'r'}}, 1));
    all.push_back(render("shrink, from inside it", whole(section(clip(1, 0, 2, 0, fx("exit", "shrink", 1)))), 1.4, 0.6, {{0.1, 5, 5, 'g'}, {0.1, 160, 90, 'r'}}, 1));
    all.push_back(render("gap", whole(section(clip(1, 0, 1, 0) + "," + clip(2, 0, 1, 2))), 0, 3, {{0.5, 9, 9, 'r'}, {1.5, 9, 9, 'g'}, {2.5, 9, 9, 'b'}}, 1));
    for (const char *b : {"fade", "dissolve", "fade-black", "fade-white", "wipe-left", "wipe-right", "slide-left", "slide-right", "smooth-left", "circle-open",
                          "circle-close", "radial", "pixelize", "zoom-in", "blur", "squeeze"})
        all.push_back(render(b, whole(section(clip(1, 0, 1, 0)) + "," + section(clip(2, 0, 1, 0), b, 0.4)), 0, 1.6, {{0.3, 160, 90, 'r'}, {1.4, 160, 90, 'b'}}, 1));
    all.push_back(render("cut", whole(section(clip(1, 0, 1, 0)) + "," + section(clip(2, 0, 1, 0), "cut", 0.4)), 0, 2, {{0.9, 160, 90, 'r'}, {1.1, 160, 90, 'b'}}, 1));
    all.push_back(render("inside a blend", whole(section(clip(1, 0, 1, 0)) + "," + section(clip(2, 0, 1, 0), "fade", 0.4)), 0.8, 0.8, {{0.6, 160, 90, 'b'}}, 1));
    const std::string tone = "{\"source\":3,\"from\":0,\"to\":4,\"at\":0.5,\"volume\":0.5,\"fadeIn\":0.5,\"fadeOut\":0}";
    all.push_back(render("a sound over a muted section", whole(section(two, "cut", 0, true), tone), 0, 4, {{1, 160, 90, 'r'}}, 1));
    all.push_back(render("sounds alone", whole("", tone), 0, 4.5, {}, 1));
    all.push_back(render("turned", whole(section(clip(4, 0, 1, 0)), "", 180, 320), 0, 1, {{0.5, 90, 20, 'w'}, {0.5, 90, 300, 'g'}}));
    // A picture between videos, from inside it, and with effects over a gap.
    const std::string shown = clip(1, 0, 1, 0) + "," + clip(6, 0, 5, 1) + "," + clip(2, 0, 1, 6);
    all.push_back(render("a picture", whole(section(shown)), 0, 7, {{0.5, 9, 9, 'r'}, {1.1, 9, 9, 'w'}, {5.9, 9, 9, 'w'}, {6.5, 9, 9, 'b'}}, 1));
    all.push_back(render("from inside a picture", whole(section(shown)), 4, 3, {{0, 9, 9, 'w'}, {1.9, 9, 9, 'w'}, {2.5, 9, 9, 'b'}}, 1));
    const std::string moved = clip(6, 0, 4, 0.5, fx("entrance", "slide", 1, "right") + fx("exit", "blur", 1)) + "," + clip(2, 0, 1, 5);
    all.push_back(render("a picture with effects", whole(section(moved)), 0, 6, {{0.2, 9, 9, 'g'}, {0.7, 9, 9, 'g'}, {2, 9, 9, 'w'}, {3.2, 9, 9, 'w'}, {4.8, 9, 9, 'g'}, {5.5, 9, 9, 'b'}}, 1));
    all.push_back(render("a picture alone", whole(section(clip(6, 0, 3, 0))), 0, 3, {{0, 9, 9, 'w'}, {2.9, 9, 9, 'w'}}));
    for (auto &f : all) bad += f.get();

    // The preview's graph: small, tracks numbered over every stream, the turn its own.
    Timeline t;
    CHECK(parse(json::parse(whole(section(clip(1, 0, 1, 0) + "," + clip(4, 0, 1, 1)), tone)), look, t).empty());
    const Graph g = compile(t, look, 0, Target::Preview, 90);
    CHECK(g.width == 160 && g.height == 90 && g.inputs.size() == 3);
    CHECK(g.filter.find("[vid1]") != std::string::npos && g.filter.find("[vid2]") != std::string::npos && g.filter.find("[aid2]") != std::string::npos);
    CHECK(g.filter.find("transpose=cclock") != std::string::npos);
    CHECK(compile(t, look, 0, Target::Export).filter.find("transpose") == std::string::npos);

    fs::remove_all(dir);
    std::printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
