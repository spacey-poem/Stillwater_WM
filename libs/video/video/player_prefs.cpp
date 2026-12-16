#include "video/player_prefs.hpp"
#include "util/account.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace stillwater::video {

namespace {
std::string trimCopy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    return s.substr(b);
}
}  // namespace

const std::vector<PlayerOption> &playerOptions() {
    static const std::vector<PlayerOption> opts = {
        // Frames
        {"fpsCap", "", "Frames", "Frame rate limit",
         "Frames above this are dropped before rendering: half the work on 60 fps video, with slightly less smooth motion.",
         true, {{"0", "Off"}, {"60", "60"}, {"30", "30"}, {"24", "24"}}},
        {"framedrop", "framedrop", "Frames", "Late frames",
         "What to do when playback falls behind: drop frames at display, at the decoder as well, or never.",
         true, {{"vo", "Screen"}, {"decoder+vo", "Both"}, {"no", "Never"}}},
        // Buffering
        {"bufferMiB", "demuxer-max-bytes", "Buffering", "Buffer size",
         "How much stream data is kept in memory ahead and behind. Larger buffers ride out bursty networks cleanly.",
         true, {{"0", "Auto"}, {"50", "50 MiB"}, {"150", "150 MiB"}, {"400", "400 MiB"}}},
        // Decoding
        {"hwdec", "hwdec", "Decoding", "Hardware decoding",
         "Internal player renders via libmpv OpenGL: automatic VA-API zero-copy, explicit VA-API, copy-back, or software only.",
         false, {{"auto-safe", "Auto"}, {"vaapi", "VA-API"}, {"vaapi-copy", "VA-API copy"}, {"no", "Software"}}},
        {"swThreads", "vd-lavc-threads", "Decoding", "Software decoder threads",
         "Used for software decoding. Auto uses all cores.",
         false, {{"0", "Auto"}, {"1", "1"}, {"2", "2"}, {"4", "4"}}},
        {"skipLoopFilter", "vd-lavc-skiploopfilter", "Decoding", "Skip loop filter",
         "Used for software decoding. Skipping deblocking on some frames reduces CPU load with slightly softer detail.",
         false, {{"default", "Never"}, {"nonref", "Unreferenced"}, {"nonkey", "Non-key"}, {"all", "All"}}},
        {"fastDecode", "vd-lavc-fast", "Decoding", "Fast decoding",
         "Used for software decoding. Allows non-compliant decoder speed-ups for lower CPU usage.",
         false, {{"no", "Off"}, {"yes", "On"}}},
        // Scaling
        {"scale", "scale", "Scaling", "Upscaling",
         "Filter used when enlarging video to the canvas size.",
         true, {{"bilinear", "Bilinear"}, {"bicubic", "Bicubic"}, {"spline36", "Spline36"}, {"lanczos", "Lanczos"}, {"ewa_lanczossharp", "EWA"}}},
        {"cscale", "cscale", "Scaling", "Color scaling",
         "Filter used to enlarge chroma planes.",
         true, {{"bilinear", "Bilinear"}, {"bicubic", "Bicubic"}, {"spline36", "Spline36"}, {"lanczos", "Lanczos"}, {"ewa_lanczossharp", "EWA"}}},
        {"dscale", "dscale", "Scaling", "Downscaling",
         "Filter used when shrinking video into the picture-in-picture or window size.",
         true, {{"bilinear", "Bilinear"}, {"bicubic", "Bicubic"}, {"spline36", "Spline36"}, {"lanczos", "Lanczos"}, {"mitchell", "Mitchell"}}},
        {"correctDownscaling", "correct-downscaling", "Scaling", "Correct downscaling",
         "Widens the filter kernel when downscaling to prevent aliasing at the cost of extra GPU passes.",
         true, {{"no", "Off"}, {"yes", "On"}}},
        {"linearDownscaling", "linear-downscaling", "Scaling", "Linear-light downscaling",
         "Downscales in linear light for cleaner highlights and bright edges.",
         true, {{"no", "Off"}, {"yes", "On"}}},
        {"sigmoidUpscaling", "sigmoid-upscaling", "Scaling", "Sigmoid upscaling",
         "Reduces ringing around sharp edges when enlarging video.",
         true, {{"no", "Off"}, {"yes", "On"}}},
        // Output
        {"dither", "dither", "Output", "Dithering",
         "Hides banding when reducing color precision to the screen depth.",
         true, {{"no", "Off"}, {"ordered", "Ordered"}, {"fruit", "Fruit"}, {"error-diffusion", "Error diffusion"}}},
        {"ditherDepth", "dither-depth", "Output", "Dither depth",
         "Target bit depth for dithering. Auto queries the display.",
         true, {{"no", "Off"}, {"auto", "Auto"}, {"8", "8 bit"}, {"10", "10 bit"}}},
        {"fboFormat", "fbo-format", "Output", "Intermediate format",
         "Working framebuffer precision inside libmpv's OpenGL renderer. 8 bit uses the least memory bandwidth.",
         true, {{"auto", "Auto"}, {"rgba8", "8 bit"}, {"rgb10_a2", "10 bit"}, {"rgba16f", "16 bit float"}}},
        {"deband", "deband", "Output", "Debanding",
         "Smooths gradient banding already present in the source video.",
         true, {{"no", "Off"}, {"yes", "On"}}},
        {"videoSync", "video-sync", "Output", "Frame timing",
         "Audio locks timing to audio; Display resamples audio to match screen refresh for smoother motion.",
         true, {{"audio", "Audio"}, {"display-resample", "Display"}}},
        {"interpolation", "interpolation", "Output", "Motion smoothing",
         "Blends frames to reduce judder (requires Display frame timing).",
         true, {{"no", "Off"}, {"yes", "On"}}},
        {"hdrPeak", "hdr-compute-peak", "Output", "HDR peak detection",
         "Computes per-frame HDR brightness with a compute shader; Off uses static metadata.",
         true, {{"no", "Off"}, {"auto", "Auto"}, {"yes", "On"}}},
        {"toneMapping", "tone-mapping", "Output", "HDR tone mapping",
         "Curve used to fit HDR highlights into the display range.",
         true, {{"clip", "Clip"}, {"hable", "Hable"}, {"bt.2390", "BT.2390"}, {"auto", "Auto"}}},
    };
    return opts;
}

const std::vector<Choice> &playerPresets() {
    static const std::vector<Choice> presets = {
        {"auto", "Automatic"},
        {"saver", "Saver"},
        {"balanced", "Balanced"},
        {"quality", "Quality"},
        {"custom", "Custom"},
    };
    return presets;
}

std::string presetDescription(const std::string &preset) {
    if (preset == "auto") return "Saver while power mode is Power saver, Balanced otherwise. Follows the Power page.";
    if (preset == "saver") return "Frames capped at 30 fps, large stream buffer, fast decoding, and 8-bit FBO.";
    if (preset == "quality") return "Higher-precision OpenGL scalers, linear light, dithering, and BT.2390 HDR tone mapping.";
    if (preset == "custom") return "Your own choices below.";
    return "Every frame, hardware decode when available, and lightweight bilinear scaling. The default.";
}

PrefMap defaultPrefs() {
    return {
        {"fpsCap", "0"},
        {"framedrop", "vo"},
        {"bufferMiB", "0"},
        {"hwdec", "auto-safe"},
        {"swThreads", "0"},
        {"skipLoopFilter", "default"},
        {"fastDecode", "no"},
        {"scale", "bilinear"},
        {"cscale", "bilinear"},
        {"dscale", "bilinear"},
        {"correctDownscaling", "no"},
        {"linearDownscaling", "no"},
        {"sigmoidUpscaling", "no"},
        {"dither", "no"},
        {"ditherDepth", "no"},
        {"fboFormat", "auto"},
        {"deband", "no"},
        {"videoSync", "audio"},
        {"interpolation", "no"},
        {"hdrPeak", "no"},
        {"toneMapping", "clip"},
    };
}

PrefMap presetPrefs(const std::string &name) {
    PrefMap v = defaultPrefs();
    if (name == "saver") {
        v["fpsCap"] = "30";
        v["bufferMiB"] = "400";
        v["fastDecode"] = "yes";
        v["skipLoopFilter"] = "nonref";
        v["fboFormat"] = "rgba8";
    } else if (name == "quality") {
        v["scale"] = "spline36";
        v["cscale"] = "bicubic";
        v["dscale"] = "mitchell";
        v["correctDownscaling"] = "yes";
        v["linearDownscaling"] = "yes";
        v["sigmoidUpscaling"] = "yes";
        v["dither"] = "fruit";
        v["ditherDepth"] = "auto";
        v["hdrPeak"] = "auto";
        v["toneMapping"] = "bt.2390";
    }
    return v;
}

PrefMap resolvePrefs(const std::string &preset, const PrefMap &custom, bool powerSaver) {
    if (preset == "custom") {
        PrefMap v = defaultPrefs();
        for (const auto &[k, val] : custom) {
            if (v.find(k) != v.end() && !val.empty()) v[k] = val;
        }
        return v;
    }
    if (preset == "auto") return presetPrefs(powerSaver ? "saver" : "balanced");
    return presetPrefs(preset);
}

std::string playerConfPath() {
    const std::string cfg = stillwater::account::configHome();
    if (cfg.empty()) return {};
    return cfg + "/myshell/player.conf";
}

PlayerConfig readPlayerPrefs() {
    PlayerConfig cfg;
    cfg.custom = defaultPrefs();
    cfg.active = presetPrefs("balanced");

    const std::string path = playerConfPath();
    if (path.empty()) return cfg;
    std::ifstream in(path);
    if (!in) return cfg;

    std::string section, line;
    bool hasActive = false;
    PrefMap activeRead = defaultPrefs();
    while (std::getline(in, line)) {
        line = trimCopy(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trimCopy(line.substr(0, eq));
        const std::string v = trimCopy(line.substr(eq + 1));
        if (v.empty()) continue;
        if (section == "Player") {
            if (k == "preset") cfg.preset = v;
            else if (cfg.custom.find(k) != cfg.custom.end()) cfg.custom[k] = v;
        } else if (section == "Active") {
            if (activeRead.find(k) != activeRead.end()) {
                activeRead[k] = v;
                hasActive = true;
            }
        }
    }
    if (hasActive) cfg.active = activeRead;
    else cfg.active = resolvePrefs(cfg.preset, cfg.custom, false);
    return cfg;
}

bool writePlayerPrefs(const std::string &preset, const PrefMap &custom, const PrefMap &active) {
    const std::string path = playerConfPath();
    if (path.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << "[Active]\n";
        for (const auto &[k, v] : active) out << k << "=" << v << "\n";
        out << "path=rendered\n\n[Player]\n";
        for (const auto &[k, v] : custom) out << k << "=" << v << "\n";
        out << "path=rendered\npreset=" << preset << "\n";
        out.flush();
        if (!out) return false;
    }
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

std::vector<std::pair<std::string, std::string>> mpvOptionFor(const std::string &key, const std::string &value) {
    if (key == "fpsCap") return {{"vf", value == "0" ? std::string() : "fps=" + value}};
    if (key == "bufferMiB") return {{"demuxer-max-bytes", (value == "0" ? std::string("150") : value) + "MiB"}};
    for (const PlayerOption &o : playerOptions()) {
        if (o.key == key && !o.mpv.empty()) return {{o.mpv, value}};
    }
    return {};
}

std::vector<std::pair<std::string, std::string>> mpvOptionsFor(const PrefMap &prefs) {
    std::vector<std::pair<std::string, std::string>> out;
    for (const PlayerOption &o : playerOptions()) {
        const auto it = prefs.find(o.key);
        const std::string val = it != prefs.end() ? it->second : defaultPrefs()[o.key];
        for (auto &kv : mpvOptionFor(o.key, val)) out.push_back(std::move(kv));
    }
    return out;
}

}  // namespace stillwater::video
