#include "media_info.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include <fcntl.h>
#include <unistd.h>

namespace files::media {
namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

uint16_t be16(const unsigned char *p) { return uint16_t(p[0] << 8 | p[1]); }
uint16_t le16(const unsigned char *p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t be32(const unsigned char *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint32_t le32(const unsigned char *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint32_t le24(const unsigned char *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16; }

const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// ffprobe's flat value: "text with \" and \\" or a bare number
std::string unquote(const std::string &v) {
    if (v.size() < 2 || v.front() != '"' || v.back() != '"') return v;
    std::string out;
    for (size_t i = 1; i + 1 < v.size(); ++i) {
        if (v[i] == '\\' && i + 2 < v.size()) {
            const char c = v[++i];
            out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
        } else {
            out += v[i];
        }
    }
    return out;
}

double num(const std::string &s) {
    if (s.empty() || s == "N/A") return 0;
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    return end == s.c_str() || !std::isfinite(v) ? 0 : v;
}

// "30000/1001" -> 29.97
double rate(const std::string &s) {
    const size_t sl = s.find('/');
    if (sl == std::string::npos) return num(s);
    const double a = num(s.substr(0, sl)), b = num(s.substr(sl + 1));
    return b > 0 ? a / b : 0;
}

std::string stateDir() {
    const char *x = std::getenv("XDG_STATE_HOME");
    const char *home = std::getenv("HOME");
    return x && *x == '/' ? std::string(x) : std::string(home ? home : "/tmp") + "/.local/state";
}

std::string positionsFile() { return stateDir() + "/stillwater/files-video-positions"; }

bool isSubtitleExt(const std::string &x) { return x == "srt" || x == "ass" || x == "ssa" || x == "vtt" || x == "sub"; }
}  // namespace

// ── Pictures ──

bool imageHeader(const unsigned char *p, size_t n, int *w, int *h, std::string *format, bool *animated) {
    bool anim = false;
    auto done = [&](int W, int H, const char *f) {
        *w = W;
        *h = H;
        *format = f;
        if (animated) *animated = anim;
        return W > 0 && H > 0;
    };
    if (n >= 24 && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0 && std::memcmp(p + 12, "IHDR", 4) == 0) {
        // An acTL chunk before the first IDAT: an animated PNG
        for (size_t at = 8; at + 8 <= n;) {
            const uint32_t len = be32(p + at);
            if (std::memcmp(p + at + 4, "acTL", 4) == 0) { anim = true; break; }
            if (std::memcmp(p + at + 4, "IDAT", 4) == 0 || len > n) break;
            at += 12 + size_t(len);
        }
        return done(int(be32(p + 16)), int(be32(p + 20)), anim ? "Animated PNG" : "PNG image");
    }
    if (n >= 10 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) {
        // Looping GIFs say so (NETSCAPE2.0); a second image descriptor is past what we read
        for (size_t i = 10; i + 11 <= n && i < 4096; ++i)
            if (std::memcmp(p + i, "NETSCAPE2.0", 11) == 0) { anim = true; break; }
        return done(le16(p + 6), le16(p + 8), anim ? "Animated GIF" : "GIF image");
    }
    if (n >= 30 && std::memcmp(p, "RIFF", 4) == 0 && std::memcmp(p + 8, "WEBP", 4) == 0) {
        if (std::memcmp(p + 12, "VP8 ", 4) == 0 && p[23] == 0x9d && p[24] == 0x01 && p[25] == 0x2a)
            return done(le16(p + 26) & 0x3fff, le16(p + 28) & 0x3fff, "WebP image");
        if (std::memcmp(p + 12, "VP8L", 4) == 0 && p[20] == 0x2f) {
            const unsigned b0 = p[21], b1 = p[22], b2 = p[23], b3 = p[24];
            return done(int(1 + (((b1 & 0x3F) << 8) | b0)), int(1 + (((b3 & 0xF) << 10) | (b2 << 2) | ((b1 & 0xC0) >> 6))), "WebP image");
        }
        if (std::memcmp(p + 12, "VP8X", 4) == 0) {
            anim = (p[20] & 0x02) != 0;
            return done(int(1 + le24(p + 24)), int(1 + le24(p + 27)), anim ? "Animated WebP" : "WebP image");
        }
        return false;
    }
    if (n >= 26 && p[0] == 'B' && p[1] == 'M') {
        const int32_t H = int32_t(le32(p + 22));
        return done(int(le32(p + 18)), H < 0 ? -H : H, "BMP image");
    }
    if (n >= 4 && p[0] == 0xFF && p[1] == 0xD8) {
        size_t at = 2;
        while (at + 4 <= n) {
            if (p[at] != 0xFF) return false;
            const unsigned char mk = p[at + 1];
            if (mk == 0xFF) { ++at; continue; }
            if (mk == 0x01 || (mk >= 0xD0 && mk <= 0xD8)) { at += 2; continue; }
            if (mk == 0xDA || mk == 0xD9) return false;
            const size_t len = be16(p + at + 2);
            if (len < 2) return false;
            // SOF0..15, but DHT (C4), JPG (C8) and DAC (CC)
            if (mk >= 0xC0 && mk <= 0xCF && mk != 0xC4 && mk != 0xC8 && mk != 0xCC) {
                if (at + 9 > n) return false;
                return done(be16(p + at + 7), be16(p + at + 5), "JPEG image");
            }
            at += 2 + len;
        }
        return false;
    }
    return false;
}

Picture readPicture(const std::string &path) {
    Picture pic;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        std::string buf(512 * 1024, '\0');
        const ssize_t got = ::pread(fd, buf.data(), buf.size(), 0);
        ::close(fd);
        if (got > 0) {
            const auto *p = reinterpret_cast<const unsigned char *>(buf.data());
            imageHeader(p, size_t(got), &pic.w, &pic.h, &pic.format, &pic.animated);
            pic.hasExif = survey::parseExif(p, size_t(got), &pic.exif);
        }
    }
    if (pic.format.empty()) {
        // HEIC, AVIF, TIFF, a camera's raw: named by its extension; its size from EXIF when it has one
        std::string ext = fs::path(path).extension().string();
        if (!ext.empty()) ext.erase(0, 1);
        for (auto &c : ext) c = char(std::toupper(static_cast<unsigned char>(c)));
        static const char *const kRaw[] = {"CR2", "CR3", "NEF", "ARW", "DNG", "RAF", "ORF", "RW2", "PEF", "SRW"};
        bool raw = false;
        for (const char *r : kRaw) raw = raw || ext == r;
        pic.format = ext.empty() ? "Picture" : ext + (raw ? " raw photo" : " image");
        if (pic.w <= 0 && pic.exif.width > 0 && pic.exif.height > 0) {
            pic.w = pic.exif.width;
            pic.h = pic.exif.height;
        }
    }
    // Turned a quarter (EXIF 5..8): shown the other way round
    if (pic.exif.orientation >= 5 && pic.exif.orientation <= 8) std::swap(pic.w, pic.h);
    return pic;
}

// ── Videos ──

Video parseProbe(const std::string &flat) {
    Video v;
    std::map<int, std::map<std::string, std::string>> streams, chapters;
    std::map<std::string, std::string> format;
    std::istringstream in(flat);
    std::string line;
    auto indexed = [](const std::string &key, const char *prefix, int *idx, std::string *rest) {
        const size_t pl = std::strlen(prefix);
        if (key.compare(0, pl, prefix) != 0) return false;
        const size_t dot = key.find('.', pl);
        if (dot == std::string::npos) return false;
        *idx = std::atoi(key.c_str() + pl);
        *rest = key.substr(dot + 1);
        return *idx >= 0 && *idx < 4096;
    };
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), val = unquote(line.substr(eq + 1));
        int idx = 0;
        std::string rest;
        if (indexed(key, "streams.stream.", &idx, &rest)) streams[idx][rest] = val;
        else if (indexed(key, "chapters.chapter.", &idx, &rest)) chapters[idx][rest] = val;
        else if (key.compare(0, 7, "format.") == 0) format[key.substr(7)] = val;
    }
    if (streams.empty() && format.empty()) return v;
    v.probed = true;
    v.duration = num(format["duration"]);
    v.bitrate = int64_t(num(format["bit_rate"]));
    {
        int Y = 0, M = 0, D = 0;
        const std::string &c = format["tags.creation_time"];
        if (std::sscanf(c.c_str(), "%4d-%2d-%2d", &Y, &M, &D) == 3 && Y >= 1990 && M >= 1 && M <= 12 && D >= 1 && D <= 31)
            v.created = std::to_string(D) + " " + kMonths[M - 1] + " " + std::to_string(Y);
    }
    int aid = 0, sid = 0;
    bool haveVideo = false;
    for (auto &[i, s] : streams) {
        const std::string &type = s["codec_type"];
        auto get = [&](const char *k) { const auto it = s.find(k); return it == s.end() ? std::string() : it->second; };
        if (type == "video") {
            if (get("disposition.attached_pic") == "1" || haveVideo) continue;  // cover art, or a second picture
            haveVideo = true;
            v.w = std::atoi(get("width").c_str());
            v.h = std::atoi(get("height").c_str());
            v.vcodec = codecName(get("codec_name"));
            v.fps = rate(get("avg_frame_rate"));
            if (v.fps <= 0 || v.fps > 1000) v.fps = rate(get("r_frame_rate"));
            if (v.fps > 1000) v.fps = 0;
            double rot = num(get("tags.rotate"));
            for (const auto &[k, val] : s)
                if (k.find("side_data.") != std::string::npos && k.size() > 9 && k.compare(k.size() - 9, 9, ".rotation") == 0) rot = num(val);
            if (std::lround(std::abs(rot)) % 180 == 90) std::swap(v.w, v.h);
            if (v.duration <= 0) v.duration = num(get("duration"));
        } else if (type == "audio") {
            Track t;
            t.id = ++aid;
            t.codec = codecName(get("codec_name"));
            t.lang = get("tags.language");
            t.title = get("tags.title");
            if (t.title.empty()) t.title = get("tags.name");  // MP4 keeps a track's title as its name
            t.channels = std::atoi(get("channels").c_str());
            t.isDefault = get("disposition.default") == "1";
            v.audio.push_back(std::move(t));
        } else if (type == "subtitle") {
            Track t;
            t.id = ++sid;
            t.codec = get("codec_name");
            t.lang = get("tags.language");
            t.title = get("tags.title");
            if (t.title.empty()) t.title = get("tags.name");
            t.isDefault = get("disposition.default") == "1";
            t.forced = get("disposition.forced") == "1";
            v.subs.push_back(std::move(t));
        }
    }
    for (auto &[i, c] : chapters) {
        Chapter ch;
        ch.start = num(c["start_time"]);
        ch.title = c["tags.title"];
        v.chapters.push_back(std::move(ch));
    }
    std::sort(v.chapters.begin(), v.chapters.end(), [](const Chapter &a, const Chapter &b) { return a.start < b.start; });
    return v;
}

std::vector<Track> sideSubtitles(const std::string &videoPath, int firstId) {
    std::vector<Track> out;
    const fs::path p(videoPath);
    const std::string stem = p.stem().string();
    std::error_code ec;
    fs::directory_iterator it(p.parent_path(), fs::directory_options::skip_permission_denied, ec);
    std::vector<std::string> names;
    size_t seen = 0;
    for (; !ec && it != fs::directory_iterator() && seen < 5000; it.increment(ec), ++seen) {
        const std::string n = it->path().filename().string();
        const size_t d = n.rfind('.');
        if (d == std::string::npos || !isSubtitleExt(lower(n.substr(d + 1)))) continue;
        const std::string s = n.substr(0, d);
        // movie.srt, movie.en.srt, movie.English.forced.srt (mpv's sub-auto=exact takes these)
        if (s == stem || (s.size() > stem.size() + 1 && s.compare(0, stem.size(), stem) == 0 && s[stem.size()] == '.')) names.push_back(n);
    }
    std::sort(names.begin(), names.end());
    for (const auto &n : names) {
        Track t;
        t.id = firstId++;
        t.file = (p.parent_path() / n).string();
        t.codec = lower(n.substr(n.rfind('.') + 1));
        const std::string s = n.substr(0, n.rfind('.'));
        if (s.size() > stem.size() + 1) {
            std::string mid = s.substr(stem.size() + 1);
            if (const size_t dot = mid.find('.'); dot != std::string::npos) {
                t.forced = lower(mid.substr(dot + 1)) == "forced";
                mid.resize(dot);
            }
            t.lang = mid;
        }
        out.push_back(std::move(t));
    }
    return out;
}

Video readVideo(const std::string &path) {
    std::vector<std::string> argv = {"ffprobe", "-v", "error", "-show_format", "-show_streams", "-show_chapters", "-of", "flat", path};
    if (const std::string to = findExecutable("timeout"); !to.empty()) argv.insert(argv.begin(), {to, "10"});
    std::string out;
    Video v;
    if (!findExecutable("ffprobe").empty() && runWait(argv, &out) == 0) v = parseProbe(out);
    for (auto &t : sideSubtitles(path, int(v.subs.size()) + 1)) v.subs.push_back(std::move(t));
    return v;
}

// ── Audio ──

namespace {

std::string trimmed(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string extOf(const std::string &path) {
    const std::string n = fs::path(path).filename().string();
    const size_t d = n.rfind('.');
    return d == std::string::npos ? std::string() : lower(n.substr(d + 1));
}

std::vector<std::string> withTimeout(std::vector<std::string> argv, int secs) {
    if (const std::string to = findExecutable("timeout"); !to.empty()) argv.insert(argv.begin(), {to, std::to_string(secs)});
    return argv;
}

bool readSmall(const std::string &path, std::string *out, size_t cap) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out->assign(cap, '\0');
    in.read(out->data(), std::streamsize(cap));
    out->resize(size_t(in.gcount()));
    return true;
}

// "3/11" -> "3", "11"
void splitOf(const std::string &v, std::string *n, std::string *total) {
    const size_t sl = v.find('/');
    *n = trimmed(sl == std::string::npos ? v : v.substr(0, sl));
    // "3/11" says the total itself: over a separate TRACKTOTAL another tagger may have left
    if (sl != std::string::npos && !trimmed(v.substr(sl + 1)).empty()) *total = trimmed(v.substr(sl + 1));
}

const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}  // namespace

std::string &audioField(AudioTags &t, int k) {
    std::string *f[kAudioFields] = {&t.title, &t.artist, &t.album, &t.albumArtist, &t.track, &t.trackTotal,
                                    &t.disc, &t.discTotal, &t.year, &t.genre, &t.composer, &t.comment};
    return *f[std::clamp(k, 0, kAudioFields - 1)];
}
const std::string &audioField(const AudioTags &t, int k) { return audioField(const_cast<AudioTags &>(t), k); }
const char *audioFieldName(int k) {
    static const char *const kNames[kAudioFields] = {"Title", "Artist", "Album", "Album artist", "Track", "of",
                                                     "Disc", "of", "Year", "Genre", "Composer", "Comment"};
    return kNames[std::clamp(k, 0, kAudioFields - 1)];
}
bool audioAlbumField(int k) { return k == 2 || k == 3 || k == 8 || k == 9; }

bool isAudioName(const std::string &name) {
    static const char *const kExt[] = {"mp3", "flac", "ogg", "oga", "opus", "m4a", "m4b", "aac", "alac", "wav", "aiff", "aif",
                                       "wma", "ape", "wv", "mka", "mpc", "dsf", "dff"};
    const std::string e = extOf(name);
    for (const char *x : kExt)
        if (e == x) return true;
    return false;
}

std::string audioMuxer(const std::string &path) {
    const std::string e = extOf(path);
    if (e == "mp3") return "mp3";
    if (e == "flac") return "flac";
    if (e == "ogg" || e == "oga") return "ogg";
    if (e == "opus") return "opus";
    if (e == "m4a" || e == "m4b") return "mp4";
    return {};
}

void tagsFromKeys(const std::vector<std::pair<std::string, std::string>> &keys, AudioTags *t, Audio *a) {
    std::string trackRaw, discRaw, lyrics;
    for (const auto &[key, v] : keys) {
        const std::string k = lower(key);
        if (v.empty()) continue;
        auto set = [&](std::string &f) { if (f.empty()) f = v; };
        if (k == "title") set(t->title);
        else if (k == "artist") set(t->artist);
        else if (k == "album") set(t->album);
        else if (k == "album_artist" || k == "albumartist" || k == "album artist") set(t->albumArtist);
        else if (k == "track" || k == "tracknumber") { if (trackRaw.empty()) trackRaw = v; }
        else if (k == "tracktotal" || k == "totaltracks") set(t->trackTotal);
        else if (k == "disc" || k == "discnumber") { if (discRaw.empty()) discRaw = v; }
        else if (k == "disctotal" || k == "totaldiscs") set(t->discTotal);
        else if (k == "date" || k == "year" || k == "originaldate") set(t->year);
        else if (k == "genre") set(t->genre);
        else if (k == "composer") set(t->composer);
        else if (k == "comment" || k == "description") set(t->comment);
        else if (!a) continue;
        else if (k == "lyrics" || k.rfind("lyrics-", 0) == 0 || k == "unsyncedlyrics" || k == "uslt") { if (lyrics.empty()) lyrics = v; }
        else if (k == "replaygain_track_gain") { if (a->gainTrack.empty()) a->gainTrack = v; }
        else if (k == "replaygain_album_gain") { if (a->gainAlbum.empty()) a->gainAlbum = v; }
        else if (k == "encoder" || k == "encoded_by" || k == "encoding_tool") { if (a->encoder.empty()) a->encoder = v; }
        else if (k == "creation_time") {
            int Y = 0, M = 0, D = 0;
            if (a->created.empty() && std::sscanf(v.c_str(), "%4d-%2d-%2d", &Y, &M, &D) == 3 && Y >= 1990 && M >= 1 && M <= 12 && D >= 1 && D <= 31)
                a->created = std::to_string(D) + " " + kMonths[M - 1] + " " + std::to_string(Y);
        }
    }
    if (!trackRaw.empty()) splitOf(trackRaw, &t->track, &t->trackTotal);
    if (!discRaw.empty()) splitOf(discRaw, &t->disc, &t->discTotal);
    if (a && !lyrics.empty() && a->lyrics.empty()) {
        a->lyrics = parseLyrics(lyrics, &a->lyricsTimed);
        if (!a->lyrics.empty()) a->lyricsFrom = "In the file";
    }
}

Audio parseAudioProbe(const std::string &flat, const std::string &ext) {
    Audio a;
    std::map<int, std::map<std::string, std::string>> streams;
    std::vector<std::pair<std::string, std::string>> formatTags;
    std::map<std::string, std::string> format;
    std::istringstream in(flat);
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), val = unquote(line.substr(eq + 1));
        if (key.compare(0, 15, "streams.stream.") == 0) {
            const size_t dot = key.find('.', 15);
            if (dot == std::string::npos) continue;
            streams[std::atoi(key.c_str() + 15)][key.substr(dot + 1)] = val;
        } else if (key.compare(0, 12, "format.tags.") == 0) {
            formatTags.emplace_back(key.substr(12), val);
        } else if (key.compare(0, 7, "format.") == 0) {
            format[key.substr(7)] = val;
        }
    }
    if (streams.empty() && format.empty()) return a;
    a.probed = true;
    a.duration = num(format["duration"]);
    a.bitrate = int64_t(num(format["bit_rate"]));
    std::vector<std::pair<std::string, std::string>> keys = formatTags;
    bool haveAudio = false;
    for (auto &[i, s] : streams) {
        auto get = [&](const char *k) { const auto it = s.find(k); return it == s.end() ? std::string() : it->second; };
        const std::string type = get("codec_type");
        if (type == "video") {
            if (get("disposition.attached_pic") == "1") a.coverInFile = true;
            continue;
        }
        if (type != "audio" || haveAudio) continue;
        haveAudio = true;
        const std::string cn = lower(get("codec_name"));
        a.codec = codecName(cn);
        if (cn.rfind("pcm_", 0) == 0) a.codec = "PCM";
        a.sampleRate = std::atoi(get("sample_rate").c_str());
        a.channels = std::atoi(get("channels").c_str());
        a.bits = std::atoi(get("bits_per_raw_sample").c_str());
        if (a.bits <= 0) a.bits = std::atoi(get("bits_per_sample").c_str());
        a.lossless = cn == "flac" || cn == "alac" || cn == "ape" || cn == "wavpack" || cn == "tta" || cn.rfind("pcm_", 0) == 0;
        if (!a.lossless) a.bits = 0;
        if (a.duration <= 0) a.duration = num(get("duration"));
        if (a.bitrate <= 0) a.bitrate = int64_t(num(get("bit_rate")));
        // Ogg keeps its comments on the stream
        for (const auto &[k, v] : s)
            if (k.compare(0, 5, "tags.") == 0) keys.emplace_back(k.substr(5), v);
    }
    tagsFromKeys(keys, &a.tags, &a);
    const std::string e = lower(ext);
    const std::string fname = lower(format["format_name"]);
    if (e == "mp3" || fname == "mp3") { a.format = "MP3 audio"; a.tagFormat = "ID3v2"; }
    else if (e == "flac") { a.format = "FLAC audio"; a.tagFormat = "Vorbis comments"; }
    else if (e == "opus") { a.format = "Opus audio"; a.tagFormat = "Vorbis comments"; }
    else if (e == "ogg" || e == "oga") { a.format = a.codec == "Opus" ? "Opus audio" : "Ogg Vorbis audio"; a.tagFormat = "Vorbis comments"; }
    else if (e == "m4a" || e == "m4b" || e == "alac") { a.format = e == "m4b" ? "Audiobook" : a.codec == "ALAC" ? "Apple Lossless audio" : "M4A audio"; a.tagFormat = "MP4 tags"; }
    else if (e == "wav") a.format = "WAV audio";
    else if (e == "aiff" || e == "aif") a.format = "AIFF audio";
    else if (e == "wma") a.format = "WMA audio";
    else if (!a.codec.empty()) a.format = a.codec + " audio";
    a.canWrite = !audioMuxer("x." + e).empty();
    if (!a.canWrite) a.writeWhy = e == "wav" || e == "aiff" || e == "aif" ? "This format keeps no proper tags; they can’t be changed here."
                                                                          : "Tags in this format can’t be changed here.";
    return a;
}

std::vector<Lyric> parseLyrics(const std::string &text, bool *timed) {
    std::vector<Lyric> out;
    *timed = false;
    double offset = 0;
    std::istringstream in(text);
    std::string line;
    std::vector<Lyric> untimed;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<double> stamps;
        size_t at = 0;
        bool meta = false;
        while (at < line.size() && line[at] == '[') {
            const size_t close = line.find(']', at);
            if (close == std::string::npos) break;
            const std::string in2 = line.substr(at + 1, close - at - 1);
            int m = 0;
            double sec = 0;
            char c = 0;
            if (std::sscanf(in2.c_str(), "%d:%lf%c", &m, &sec, &c) == 2 && m >= 0 && sec >= 0) {
                stamps.push_back(m * 60.0 + sec);
            } else if (const size_t colon = in2.find(':'); colon != std::string::npos && colon > 0 && std::isalpha(static_cast<unsigned char>(in2[0]))) {
                if (lower(in2.substr(0, colon)) == "offset") offset = num(trimmed(in2.substr(colon + 1))) / 1000.0;
                meta = true;
            } else {
                break;
            }
            at = close + 1;
        }
        const std::string words = trimmed(line.substr(at));
        if (!stamps.empty()) {
            for (double s : stamps) out.push_back({std::max(0.0, s - offset), words});
        } else if (!meta) {
            untimed.push_back({-1, words});
        }
    }
    if (out.size() >= 2) {
        *timed = true;
        std::stable_sort(out.begin(), out.end(), [](const Lyric &a, const Lyric &b) { return a.at < b.at; });
        return out;
    }
    // Plain text: blank lines at its ends go
    while (!untimed.empty() && untimed.back().text.empty()) untimed.pop_back();
    size_t first = 0;
    while (first < untimed.size() && untimed[first].text.empty()) ++first;
    untimed.erase(untimed.begin(), untimed.begin() + long(first));
    return untimed;
}

std::string coverBeside(const std::string &audioPath, const std::string &album) {
    const fs::path dir = fs::path(audioPath).parent_path();
    std::error_code ec;
    std::map<int, std::string> found;  // rank -> path
    const std::string al = lower(trimmed(album));
    size_t seen = 0;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::directory_iterator() && seen < 3000;
         it.increment(ec), ++seen) {
        const std::string n = it->path().filename().string();
        const size_t d = n.rfind('.');
        if (d == std::string::npos) continue;
        const std::string e = lower(n.substr(d + 1)), stem = lower(n.substr(0, d));
        if (e != "jpg" && e != "jpeg" && e != "png" && e != "webp") continue;
        int rank = -1;
        if (stem == "cover") rank = 0;
        else if (stem == "folder") rank = 1;
        else if (stem == "front") rank = 2;
        else if (!al.empty() && stem == al) rank = 3;
        else if (stem.rfind("albumart", 0) == 0 && stem.find("small") == std::string::npos) rank = 4;
        else if (stem == "album" || stem == "art" || stem == "artwork") rank = 5;
        if (rank >= 0 && !found.count(rank)) found[rank] = it->path().string();
    }
    return found.empty() ? std::string() : found.begin()->second;
}

std::string coverBytes(const std::string &path) {
    if (findExecutable("ffmpeg").empty()) return {};
    std::string out;
    const auto argv = withTimeout({"ffmpeg", "-nostdin", "-v", "error", "-i", path, "-an", "-map", "0:v:0", "-c", "copy", "-frames:v", "1",
                                   "-f", "image2pipe", "-"}, 10);
    if (runWait(argv, &out) != 0) return {};
    return out;
}

std::vector<float> waveform(const std::string &path, int n, double duration) {
    std::vector<float> bars;
    if (n <= 0 || findExecutable("ffmpeg").empty()) return bars;
    // A long recording is read coarser: a few MB at most
    const int rate = duration > 0 ? std::clamp(int(1.2e6 / duration), 100, 4000) : 2000;
    std::string out;
    const auto argv = withTimeout({"ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:a:0", "-ac", "1", "-ar", std::to_string(rate),
                                   "-f", "s16le", "-"}, 20);
    runWait(argv, &out);
    const size_t samples = out.size() / 2;
    if (samples < size_t(n)) return bars;
    bars.assign(size_t(n), 0.f);
    const auto *s = reinterpret_cast<const unsigned char *>(out.data());
    for (int b = 0; b < n; ++b) {
        const size_t from = samples * size_t(b) / size_t(n), to = samples * size_t(b + 1) / size_t(n);
        double sum = 0;
        for (size_t i = from; i < to; ++i) {
            const int16_t v = int16_t(uint16_t(s[i * 2] | s[i * 2 + 1] << 8));
            sum += double(v) * double(v);
        }
        bars[size_t(b)] = to > from ? float(std::sqrt(sum / double(to - from))) : 0.f;
    }
    const float mx = *std::max_element(bars.begin(), bars.end());
    for (auto &v : bars) v = mx > 0 ? v / mx : 0.f;
    return bars;
}

Audio readAudio(const std::string &path) {
    Audio a;
    if (!findExecutable("ffprobe").empty()) {
        std::string out;
        if (runWait(withTimeout({"ffprobe", "-v", "error", "-show_format", "-show_streams", "-of", "flat", path}, 10), &out) == 0)
            a = parseAudioProbe(out, extOf(path));
    }
    if (!a.probed) {
        const std::string e = extOf(path);
        a.format = e.empty() ? "Audio" : [&] { std::string u = e; for (auto &c : u) c = char(std::toupper(static_cast<unsigned char>(c))); return u + " audio"; }();
        a.canWrite = false;
        a.writeWhy = findExecutable("ffprobe").empty() ? "Install ffmpeg to see and change its tags." : "Files couldn’t read this file.";
    }
    if (!a.coverInFile) a.coverFile = coverBeside(path, a.tags.album);
    // A .lrc beside it wins over plain lyrics in the file (it has the times)
    const fs::path p(path);
    const fs::path lrc = p.parent_path() / (p.stem().string() + ".lrc");
    std::string text;
    if ((a.lyrics.empty() || !a.lyricsTimed) && readSmall(lrc.string(), &text, 256 * 1024) && !text.empty()) {
        bool timed = false;
        auto ls = parseLyrics(text, &timed);
        if (!ls.empty() && (a.lyrics.empty() || timed)) {
            a.lyrics = std::move(ls);
            a.lyricsTimed = timed;
            a.lyricsFrom = lrc.filename().string() + ", beside it";
        }
    }
    return a;
}

std::vector<AlbumTrack> albumTracks(const std::string &path, const AudioTags &tags) {
    std::vector<AlbumTrack> out;
    const std::string album = lower(trimmed(tags.album)), aa = lower(trimmed(tags.albumArtist));
    if (album.empty() || findExecutable("ffprobe").empty()) return out;
    const fs::path dir = fs::path(path).parent_path();
    std::vector<std::string> files;
    std::error_code ec;
    size_t seen = 0;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::directory_iterator() && seen < 5000;
         it.increment(ec), ++seen) {
        std::error_code e2;
        if (it->is_regular_file(e2) && isAudioName(it->path().filename().string())) files.push_back(it->path().string());
        if (files.size() >= 200) break;
    }
    for (const auto &f : files) {
        std::string flat;
        if (runWait(withTimeout({"ffprobe", "-v", "error", "-show_entries", "format=duration:format_tags:stream_tags", "-of", "flat", f}, 5), &flat) != 0)
            continue;
        std::vector<std::pair<std::string, std::string>> keys;
        double dur = 0;
        std::istringstream in(flat);
        std::string line;
        while (std::getline(in, line)) {
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq), val = unquote(line.substr(eq + 1));
            if (key == "format.duration") dur = num(val);
            else if (const size_t t = key.find(".tags."); t != std::string::npos) keys.emplace_back(key.substr(t + 6), val);
        }
        AlbumTrack t;
        t.path = f;
        t.duration = dur;
        tagsFromKeys(keys, &t.tags);
        if (lower(trimmed(t.tags.album)) != album) continue;
        const std::string taa = lower(trimmed(t.tags.albumArtist));
        if (!aa.empty() && !taa.empty() && aa != taa) continue;
        out.push_back(std::move(t));
    }
    std::sort(out.begin(), out.end(), [](const AlbumTrack &a, const AlbumTrack &b) {
        const int da = std::atoi(a.tags.disc.c_str()), db = std::atoi(b.tags.disc.c_str());
        if (da != db) return da < db;
        const int ta = std::atoi(a.tags.track.c_str()), tb = std::atoi(b.tags.track.c_str());
        if (ta != tb) return (ta == 0 ? 1 << 20 : ta) < (tb == 0 ? 1 << 20 : tb);
        return a.path < b.path;
    });
    return out;
}

std::vector<std::string> tagArgs(const AudioTags &from, const AudioTags &to, const std::string &muxer) {
    std::vector<std::string> a;
    const bool vorbis = muxer == "flac" || muxer == "ogg" || muxer == "opus";
    // Ogg's and Opus's comments are the stream's
    const std::string opt = muxer == "ogg" || muxer == "opus" ? "-metadata:s:a:0" : "-metadata";
    auto put = [&](const std::string &k, const std::string &v) { a.push_back(opt); a.push_back(k + "=" + v); };
    auto changed = [&](int k) { return trimmed(audioField(from, k)) != trimmed(audioField(to, k)); };
    static const char *const kKeys[kAudioFields] = {"title", "artist", "album", "album_artist", nullptr, nullptr,
                                                    nullptr, nullptr, "date", "genre", "composer", "comment"};
    for (int k = 0; k < kAudioFields; ++k)
        if (kKeys[k] && changed(k)) put(kKeys[k], trimmed(audioField(to, k)));
    // Numbers: Vorbis comments keep the total apart; ID3 and MP4 as "3/11"
    auto number = [&](int n, int total, const char *key, const char *totalKey, const char *altTotal) {
        if (!changed(n) && !changed(total)) return;
        const std::string v = trimmed(audioField(to, n)), t = trimmed(audioField(to, total));
        if (vorbis) {
            put(key, v);
            put(totalKey, t);
            put(altTotal, "");
        } else {
            put(key, v.empty() ? std::string() : t.empty() ? v : v + "/" + t);
            put(totalKey, "");  // a TXXX left from another tagger would say otherwise
            put(altTotal, "");
        }
    };
    number(4, 5, "track", "TRACKTOTAL", "TOTALTRACKS");
    number(6, 7, "disc", "DISCTOTAL", "TOTALDISCS");
    return a;
}

std::string pictureBlock(const std::string &bytes) {
    int w = 0, h = 0;
    std::string fmt;
    imageHeader(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(), &w, &h, &fmt);
    const std::string mime = fmt.find("PNG") != std::string::npos ? "image/png" : "image/jpeg";
    std::string b;
    auto u32 = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) b += char((v >> s) & 0xff); };
    u32(3);  // the front cover
    u32(uint32_t(mime.size()));
    b += mime;
    u32(0);  // no description
    u32(uint32_t(std::max(0, w)));
    u32(uint32_t(std::max(0, h)));
    u32(24);
    u32(0);
    u32(uint32_t(bytes.size()));
    b += bytes;
    std::string out;
    out.reserve((b.size() + 2) / 3 * 4);
    for (size_t i = 0; i < b.size(); i += 3) {
        const uint32_t n = uint32_t(uint8_t(b[i])) << 16 | (i + 1 < b.size() ? uint32_t(uint8_t(b[i + 1])) << 8 : 0) |
                           (i + 2 < b.size() ? uint32_t(uint8_t(b[i + 2])) : 0);
        out += kB64[n >> 18 & 63];
        out += kB64[n >> 12 & 63];
        out += i + 1 < b.size() ? kB64[n >> 6 & 63] : '=';
        out += i + 2 < b.size() ? kB64[n & 63] : '=';
    }
    return out;
}

// ── Words ──

std::string languageName(const std::string &code) {
    static const std::map<std::string, std::string> kNames = {
        {"en", "English"}, {"eng", "English"}, {"fr", "French"}, {"fra", "French"}, {"fre", "French"}, {"de", "German"}, {"deu", "German"},
        {"ger", "German"}, {"es", "Spanish"}, {"spa", "Spanish"}, {"it", "Italian"}, {"ita", "Italian"}, {"pt", "Portuguese"},
        {"por", "Portuguese"}, {"nl", "Dutch"}, {"nld", "Dutch"}, {"dut", "Dutch"}, {"sv", "Swedish"}, {"swe", "Swedish"},
        {"no", "Norwegian"}, {"nor", "Norwegian"}, {"nb", "Norwegian"}, {"nob", "Norwegian"}, {"da", "Danish"}, {"dan", "Danish"},
        {"fi", "Finnish"}, {"fin", "Finnish"}, {"pl", "Polish"}, {"pol", "Polish"}, {"cs", "Czech"}, {"ces", "Czech"}, {"cze", "Czech"},
        {"ru", "Russian"}, {"rus", "Russian"}, {"uk", "Ukrainian"}, {"ukr", "Ukrainian"}, {"el", "Greek"}, {"ell", "Greek"},
        {"gre", "Greek"}, {"tr", "Turkish"}, {"tur", "Turkish"}, {"ar", "Arabic"}, {"ara", "Arabic"}, {"he", "Hebrew"}, {"heb", "Hebrew"},
        {"hi", "Hindi"}, {"hin", "Hindi"}, {"ta", "Tamil"}, {"tam", "Tamil"}, {"te", "Telugu"}, {"tel", "Telugu"}, {"ml", "Malayalam"},
        {"mal", "Malayalam"}, {"kn", "Kannada"}, {"kan", "Kannada"}, {"bn", "Bengali"}, {"ben", "Bengali"}, {"zh", "Chinese"},
        {"zho", "Chinese"}, {"chi", "Chinese"}, {"ja", "Japanese"}, {"jpn", "Japanese"}, {"ko", "Korean"}, {"kor", "Korean"},
        {"th", "Thai"}, {"tha", "Thai"}, {"vi", "Vietnamese"}, {"vie", "Vietnamese"}, {"id", "Indonesian"}, {"ind", "Indonesian"},
        {"hu", "Hungarian"}, {"hun", "Hungarian"}, {"ro", "Romanian"}, {"ron", "Romanian"}, {"rum", "Romanian"}};
    const std::string l = lower(code);
    if (l.empty() || l == "und" || l == "unk" || l == "zxx" || l == "mis") return {};
    if (const auto it = kNames.find(l); it != kNames.end()) return it->second;
    return code;  // "English" already, or one we don't know: as written
}

std::string codecName(const std::string &ff) {
    static const std::map<std::string, std::string> kNames = {
        {"h264", "H.264"}, {"hevc", "HEVC"}, {"h265", "HEVC"}, {"av1", "AV1"}, {"vp9", "VP9"}, {"vp8", "VP8"}, {"mpeg4", "MPEG-4"},
        {"mpeg2video", "MPEG-2"}, {"mpeg1video", "MPEG-1"}, {"prores", "ProRes"}, {"theora", "Theora"}, {"mjpeg", "Motion JPEG"},
        {"aac", "AAC"}, {"mp3", "MP3"}, {"opus", "Opus"}, {"vorbis", "Vorbis"}, {"flac", "FLAC"}, {"ac3", "Dolby Digital"},
        {"eac3", "Dolby Digital Plus"}, {"truehd", "Dolby TrueHD"}, {"dts", "DTS"}, {"alac", "ALAC"}, {"pcm_s16le", "PCM"},
        {"pcm_s24le", "PCM"}, {"pcm_f32le", "PCM"}};
    if (const auto it = kNames.find(lower(ff)); it != kNames.end()) return it->second;
    std::string s = ff;
    for (auto &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string clock(double seconds) {
    if (!(seconds >= 0)) seconds = 0;
    const int64_t t = int64_t(seconds);
    char b[32];
    if (t >= 3600) std::snprintf(b, sizeof b, "%lld:%02lld:%02lld", (long long)(t / 3600), (long long)(t / 60 % 60), (long long)(t % 60));
    else std::snprintf(b, sizeof b, "%lld:%02lld", (long long)(t / 60), (long long)(t % 60));
    return b;
}

std::string lengthText(double seconds) {
    const int64_t t = int64_t(std::llround(std::max(0.0, seconds)));
    if (t < 60) return std::to_string(t) + " s";
    if (t < 3600) return std::to_string((t + 30) / 60) + " min";
    const int64_t m = (t + 30) / 60;
    return std::to_string(m / 60) + " h" + (m % 60 ? " " + std::to_string(m % 60) + " min" : "");
}

std::string exposureText(double s) {
    if (s <= 0) return {};
    char b[32];
    if (s >= 1.0) std::snprintf(b, sizeof b, s == std::floor(s) ? "%.0f s" : "%.1f s", s);
    else if (s > 0.29) std::snprintf(b, sizeof b, "%.1f s", s);  // 0.5 s says more than 1/2 s
    else std::snprintf(b, sizeof b, "1/%.0f s", 1.0 / s);
    return b;
}

std::string fnumberText(double f) {
    if (f <= 0) return {};
    char b[24];
    std::snprintf(b, sizeof b, std::abs(f - std::round(f)) < 0.05 ? "f/%.0f" : "f/%.1f", f);
    return b;
}

std::string resolutionName(int w, int h) {
    const int s = std::min(w, h), l = std::max(w, h);
    if (s <= 0) return {};
    if (l >= 7600) return "8K";
    if (l >= 3800 || s >= 2100) return "4K";
    if (s >= 1400 || l >= 2500) return "1440p";
    if (s >= 1000 || l >= 1900) return "1080p";
    if (s >= 700 || l >= 1270) return "720p";
    if (s >= 470) return "480p";
    return std::to_string(s) + "p";
}

std::string channelsText(int c) {
    switch (c) {
    case 0: return {};
    case 1: return "Mono";
    case 2: return "Stereo";
    case 6: return "5.1";
    case 8: return "7.1";
    default: return std::to_string(c) + " channels";
    }
}

std::string coordText(double lat, double lon) {
    char b[80];
    std::snprintf(b, sizeof b, "%.4f° %c, %.4f° %c", std::abs(lat), lat < 0 ? 'S' : 'N', std::abs(lon), lon < 0 ? 'W' : 'E');
    return b;
}

std::string mapUrl(double lat, double lon) {
    char b[160];
    std::snprintf(b, sizeof b, "https://www.openstreetmap.org/?mlat=%.6f&mlon=%.6f#map=16/%.6f/%.6f", lat, lon, lat, lon);
    return b;
}

// ── Where a video was left ──
// One line each: seconds, a tab, the path. Newest last.

namespace {
std::vector<std::pair<std::string, double>> loadPositions() {
    std::vector<std::pair<std::string, double>> out;
    std::ifstream in(positionsFile());
    std::string line;
    while (std::getline(in, line)) {
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab + 1 >= line.size()) continue;
        out.emplace_back(line.substr(tab + 1), num(line.substr(0, tab)));
    }
    return out;
}
}  // namespace

double savedPosition(const std::string &path) {
    double pos = 0;
    for (const auto &[p, s] : loadPositions())
        if (p == path) pos = s;
    return pos;
}

void savePosition(const std::string &path, double pos, double duration) {
    if (path.empty() || path.find('\n') != std::string::npos) return;
    auto all = loadPositions();
    all.erase(std::remove_if(all.begin(), all.end(), [&](const auto &e) { return e.first == path; }), all.end());
    // Worth coming back to: past the first 15 s, short of its end (the last 5 %, 5 s to 2 min: a film's credits)
    const bool keep = pos >= 15.0 && (duration <= 0 || pos < duration - std::clamp(duration * 0.05, 5.0, 120.0));
    if (keep) all.emplace_back(path, pos);
    if (all.size() > 300) all.erase(all.begin(), all.end() - 300);
    const std::string file = positionsFile();
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    const std::string tmp = file + ".new";
    {
        std::ofstream o(tmp, std::ios::trunc);
        if (!o) return;
        char b[32];
        for (const auto &[p, s] : all) {
            std::snprintf(b, sizeof b, "%.1f", s);
            o << b << '\t' << p << '\n';
        }
    }
    fs::rename(tmp, file, ec);
}

}  // namespace files::media
