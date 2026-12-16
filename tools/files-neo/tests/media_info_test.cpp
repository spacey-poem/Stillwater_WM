// media_info.cpp on made-up bytes: picture headers (PNG, APNG, JPEG, GIF, WebP, BMP), a JPEG's EXIF
// with exposure, lens and GPS, ffprobe's flat output (tracks numbered as mpv does, cover art left
// out, a phone's rotation), subtitle files beside a video, the words, where a video was left; and a
// real ffprobe on a clip ffmpeg makes, when both are installed.
#include "media_info.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;
namespace m = files::media;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void put(const std::string &path, const std::string &bytes) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}
static void be16(std::string &s, uint32_t v) { s += char(v >> 8 & 255); s += char(v & 255); }
static void be32(std::string &s, uint32_t v) { be16(s, v >> 16); be16(s, v & 0xffff); }
static void le16(std::string &s, uint32_t v) { s += char(v & 255); s += char(v >> 8 & 255); }
static void le32(std::string &s, uint32_t v) { le16(s, v & 0xffff); le16(s, v >> 16); }
static void le24(std::string &s, uint32_t v) { s += char(v & 255); s += char(v >> 8 & 255); s += char(v >> 16 & 255); }

static bool header(const std::string &b, int *w, int *h, std::string *f, bool *anim = nullptr) {
    return m::imageHeader(reinterpret_cast<const unsigned char *>(b.data()), b.size(), w, h, f, anim);
}

// A little-endian TIFF/EXIF block: IFD0 (make, model, orientation), the EXIF IFD (exposure, f-number,
// ISO, taken, focal, lens, flash) and the GPS IFD (38°42'42.5" N, 9°8'11.8" W)
static std::string exifTiff() {
    struct E { uint16_t tag, type; uint32_t count; std::string data; uint32_t inl = 0; };
    auto ascii = [](uint16_t tag, const std::string &s) { return E{tag, 2, uint32_t(s.size() + 1), s + std::string(1, '\0')}; };
    auto shrt = [](uint16_t tag, uint32_t v) { return E{tag, 3, 1, {}, v}; };
    auto lng = [](uint16_t tag, uint32_t v) { return E{tag, 4, 1, {}, v}; };
    auto dbl = [](uint16_t tag, double v) {  // as PIL writes them: a DOUBLE
        std::string d(8, '\0');
        uint64_t bits;
        std::memcpy(&bits, &v, 8);
        for (int k = 0; k < 8; ++k) d[size_t(k)] = char(bits >> (8 * k) & 255);
        return E{tag, 12, 1, d};
    };
    auto rat = [](uint16_t tag, std::vector<std::pair<uint32_t, uint32_t>> vs) {
        std::string d;
        for (auto [a, b] : vs) { le32(d, a); le32(d, b); }
        return E{tag, 5, uint32_t(vs.size()), d};
    };
    const uint32_t ifd0 = 8, n0 = 5, exifAt = ifd0 + 2 + n0 * 12 + 4, n1 = 7, gpsAt = exifAt + 2 + n1 * 12 + 4, n2 = 4;
    const uint32_t dataAt = gpsAt + 2 + n2 * 12 + 4;
    std::vector<std::vector<E>> ifds = {
        {ascii(0x010F, "NIKON CORPORATION"), ascii(0x0110, "NIKON D750"), shrt(0x0112, 6), lng(0x8769, exifAt), lng(0x8825, gpsAt)},
        {rat(0x829A, {{1, 250}}), rat(0x829D, {{18, 10}}), shrt(0x8827, 200), ascii(0x9003, "2025:06:14 18:22:05"), dbl(0x920A, 50.0),
         ascii(0xA434, "AF-S Nikkor 50mm f/1.8G"), shrt(0x9209, 16)},
        {ascii(1, "N"), rat(2, {{38, 1}, {42, 1}, {425, 10}}), ascii(3, "W"), rat(4, {{9, 1}, {8, 1}, {118, 10}})}};
    std::string t = "II*";
    t += '\0';
    le32(t, ifd0);
    std::string data;
    for (size_t k = 0; k < ifds.size(); ++k) {
        le16(t, uint16_t(ifds[k].size()));
        for (const auto &e : ifds[k]) {
            le16(t, e.tag);
            le16(t, e.type);
            le32(t, e.count);
            if (!e.data.empty() && e.data.size() <= 4) {
                std::string v = e.data;
                v.resize(4, '\0');
                t += v;
            } else if (!e.data.empty()) {
                le32(t, dataAt + uint32_t(data.size()));
                data += e.data;
            } else if (e.type == 3) {
                le16(t, e.inl);
                le16(t, 0);
            } else {
                le32(t, e.inl);
            }
        }
        le32(t, 0);
    }
    return t + data;
}

static std::string jpegWithExif(int w, int h) {
    const std::string app1 = std::string("Exif\0\0", 6) + exifTiff();
    std::string j = "\xFF\xD8\xFF\xE1";
    be16(j, uint32_t(app1.size() + 2));
    j += app1;
    j += "\xFF\xDB";  // a quantisation table first, as cameras write
    be16(j, 3);
    j += '\0';
    j += "\xFF\xC0";
    be16(j, 17);
    j += char(8);
    be16(j, uint32_t(h));
    be16(j, uint32_t(w));
    j += std::string(12, '\x01');
    j += "\xFF\xDA";
    j += std::string(64, '\x55');
    return j;
}

static void headers() {
    int w = 0, h = 0;
    std::string f;
    bool anim = true;
    // PNG; an acTL before IDAT makes it animated
    std::string png = "\x89PNG\r\n\x1a\n";
    be32(png, 13);
    png += "IHDR";
    be32(png, 1920);
    be32(png, 1080);
    png += std::string(5, '\0') + std::string(4, '\0');
    std::string idat;
    be32(idat, 0);
    idat += "IDAT";
    be32(idat, 0);
    CHECK(header(png + idat, &w, &h, &f, &anim) && w == 1920 && h == 1080 && f == "PNG image" && !anim);
    std::string actl;
    be32(actl, 8);
    actl += "acTL";
    actl += std::string(8, '\0') + std::string(4, '\0');
    CHECK(header(png + actl + idat, &w, &h, &f, &anim) && anim && f == "Animated PNG");
    // GIF, looping
    std::string gif = "GIF89a";
    le16(gif, 320);
    le16(gif, 240);
    gif += std::string(3, '\0') + "\x21\xFF\x0BNETSCAPE2.0";
    CHECK(header(gif, &w, &h, &f, &anim) && w == 320 && h == 240 && anim);
    // WebP: lossy, lossless, extended with animation
    std::string vp8("RIFF\0\0\0\0WEBPVP8 ", 16);
    vp8 += std::string(4, '\0') + std::string(3, '\0') + "\x9d\x01\x2a";
    le16(vp8, 800);
    le16(vp8, 600);
    CHECK(header(vp8, &w, &h, &f) && w == 800 && h == 600 && f == "WebP image");
    std::string vp8l("RIFF\0\0\0\0WEBPVP8L", 16);
    vp8l += std::string(4, '\0') + "\x2f";
    {   // 14 bits width-1, 14 bits height-1
        const uint32_t bits = (640 - 1) | (480 - 1) << 14;
        le32(vp8l, bits);
    }
    vp8l += std::string(8, '\0');
    CHECK(header(vp8l, &w, &h, &f) && w == 640 && h == 480);
    std::string vp8x("RIFF\0\0\0\0WEBPVP8X", 16);
    vp8x += std::string(4, '\0') + "\x02" + std::string(3, '\0');
    le24(vp8x, 4000 - 1);
    le24(vp8x, 3000 - 1);
    CHECK(header(vp8x, &w, &h, &f, &anim) && w == 4000 && h == 3000 && anim && f == "Animated WebP");
    // BMP, bottom-up and top-down
    std::string bmp = "BM" + std::string(16, '\0');
    le32(bmp, 64);
    le32(bmp, uint32_t(-48));
    CHECK(header(bmp, &w, &h, &f) && w == 64 && h == 48);
    // JPEG after its EXIF block; cut short and nonsense never read past the bytes
    const std::string jpg = jpegWithExif(6016, 4016);
    CHECK(header(jpg, &w, &h, &f) && w == 6016 && h == 4016 && f == "JPEG image");
    for (size_t n = 0; n < jpg.size(); n += 5) header(jpg.substr(0, n), &w, &h, &f);
    CHECK(!header("not a picture at all", &w, &h, &f));
}

static void exif(const std::string &root) {
    const std::string path = root + "/DSC_0122.jpg";
    put(path, jpegWithExif(6016, 4016));
    const m::Picture p = m::readPicture(path);
    CHECK(p.format == "JPEG image");
    CHECK(p.hasExif);
    CHECK(p.exif.camera == "NIKON D750");
    CHECK(p.exif.lens == "AF-S Nikkor 50mm f/1.8G");
    CHECK(std::abs(p.exif.exposure - 1.0 / 250) < 1e-9);
    CHECK(std::abs(p.exif.fnumber - 1.8) < 1e-9);
    CHECK(p.exif.iso == 200 && p.exif.focal == 50 && p.exif.flash == 16);
    CHECK(p.exif.orientation == 6);
    CHECK(p.w == 4016 && p.h == 6016);  // turned a quarter: shown upright
    CHECK(p.exif.gps);
    CHECK(std::abs(p.exif.lat - (38 + 42 / 60.0 + 42.5 / 3600.0)) < 1e-9);
    CHECK(std::abs(p.exif.lon + (9 + 8 / 60.0 + 11.8 / 3600.0)) < 1e-9);
    CHECK(m::coordText(p.exif.lat, p.exif.lon) == "38.7118° N, 9.1366° W");
    CHECK(m::mapUrl(1.5, -2.25).find("mlat=1.500000&mlon=-2.250000") != std::string::npos);
    // A format we don't read: named by its extension
    put(root + "/IMG_1.HEIC", "....ftypheic");
    CHECK(m::readPicture(root + "/IMG_1.HEIC").format == "HEIC image");
    put(root + "/raw.nef", "x");
    CHECK(m::readPicture(root + "/raw.nef").format == "NEF raw photo");
}

static void probe() {
    const std::string flat =
        "streams.stream.0.index=0\n"
        "streams.stream.0.codec_name=\"h264\"\n"
        "streams.stream.0.codec_type=\"video\"\n"
        "streams.stream.0.width=1920\n"
        "streams.stream.0.height=1080\n"
        "streams.stream.0.avg_frame_rate=\"30000/1001\"\n"
        "streams.stream.0.side_data_list.side_data.0.rotation=-90\n"
        "streams.stream.1.codec_name=\"aac\"\n"
        "streams.stream.1.codec_type=\"audio\"\n"
        "streams.stream.1.channels=2\n"
        "streams.stream.1.disposition.default=1\n"
        "streams.stream.1.tags.language=\"eng\"\n"
        "streams.stream.2.codec_name=\"opus\"\n"
        "streams.stream.2.codec_type=\"audio\"\n"
        "streams.stream.2.channels=6\n"
        "streams.stream.2.tags.title=\"Commentary \\\"live\\\"\"\n"
        "streams.stream.3.tags.name=\"Signs\"\n"
                "streams.stream.3.codec_name=\"subrip\"\n"
        "streams.stream.3.codec_type=\"subtitle\"\n"
        "streams.stream.3.disposition.forced=1\n"
        "streams.stream.3.tags.language=\"fra\"\n"
        "streams.stream.4.codec_name=\"mjpeg\"\n"
        "streams.stream.4.codec_type=\"video\"\n"
        "streams.stream.4.disposition.attached_pic=1\n"
        "streams.stream.4.width=600\n"
        "chapters.chapter.1.start_time=\"95.500000\"\n"
        "chapters.chapter.1.tags.title=\"Why a plugin layer\"\n"
        "chapters.chapter.0.start_time=\"0.000000\"\n"
        "chapters.chapter.0.tags.title=\"Welcome\"\n"
        "format.duration=\"761.234000\"\n"
        "format.bit_rate=\"8200000\"\n"
        "format.tags.creation_time=\"2026-10-09T17:00:00.000000Z\"\n";
    const m::Video v = m::parseProbe(flat);
    CHECK(v.probed);
    CHECK(std::abs(v.duration - 761.234) < 1e-6);
    CHECK(v.w == 1080 && v.h == 1920);  // a phone's portrait clip
    CHECK(std::abs(v.fps - 29.97) < 0.01);
    CHECK(v.vcodec == "H.264");
    CHECK(v.bitrate == 8200000);
    CHECK(v.created == "9 Oct 2026");
    CHECK(v.audio.size() == 2 && v.audio[0].id == 1 && v.audio[1].id == 2);
    CHECK(v.audio[0].lang == "eng" && v.audio[0].isDefault && v.audio[0].channels == 2 && v.audio[0].codec == "AAC");
    CHECK(v.audio[1].title == "Commentary \"live\"" && v.audio[1].channels == 6);
    CHECK(v.subs.size() == 1 && v.subs[0].id == 1 && v.subs[0].forced && v.subs[0].lang == "fra");
    CHECK(v.subs.size() == 1 && v.subs[0].title == "Signs");  // MP4: a track's title is its name
    CHECK(v.chapters.size() == 2 && v.chapters[0].title == "Welcome" && std::abs(v.chapters[1].start - 95.5) < 1e-9);
    CHECK(!m::parseProbe("").probed);
    CHECK(!m::parseProbe("garbage\n=\n").probed);
}

static void sidecars(const std::string &root) {
    const std::string dir = root + "/Videos";
    put(dir + "/talk.mp4", "x");
    put(dir + "/talk.srt", "1");
    put(dir + "/talk.en.srt", "1");
    put(dir + "/talk.de.forced.ass", "1");
    put(dir + "/talks.srt", "1");          // another name
    put(dir + "/talk.en.txt", "1");         // not subtitles
    const auto subs = m::sideSubtitles(dir + "/talk.mp4", 3);
    CHECK(subs.size() == 3);
    if (subs.size() == 3) {
        CHECK(subs[0].file == dir + "/talk.de.forced.ass" && subs[0].lang == "de" && subs[0].forced && subs[0].id == 3);
        CHECK(subs[1].file == dir + "/talk.en.srt" && subs[1].lang == "en" && subs[1].id == 4);
        CHECK(subs[2].file == dir + "/talk.srt" && subs[2].lang.empty() && subs[2].id == 5);
    }
}

static void words() {
    CHECK(m::languageName("eng") == "English" && m::languageName("FR") == "French" && m::languageName("und").empty());
    CHECK(m::languageName("Klingon") == "Klingon");
    CHECK(m::codecName("hevc") == "HEVC" && m::codecName("weird") == "WEIRD");
    CHECK(m::clock(252) == "4:12" && m::clock(3723) == "1:02:03" && m::clock(-1) == "0:00");
    CHECK(m::lengthText(45) == "45 s" && m::lengthText(761) == "13 min" && m::lengthText(3840) == "1 h 4 min" && m::lengthText(7200) == "2 h");
    CHECK(m::exposureText(1.0 / 250) == "1/250 s" && m::exposureText(2) == "2 s" && m::exposureText(0.5) == "0.5 s" && m::exposureText(0).empty());
    CHECK(m::fnumberText(1.8) == "f/1.8" && m::fnumberText(8) == "f/8");
    CHECK(m::resolutionName(1920, 1080) == "1080p" && m::resolutionName(1080, 1920) == "1080p" && m::resolutionName(3840, 2160) == "4K");
    CHECK(m::resolutionName(1280, 720) == "720p" && m::resolutionName(640, 360) == "360p");
    CHECK(m::channelsText(2) == "Stereo" && m::channelsText(6) == "5.1" && m::channelsText(3) == "3 channels");
}

static void positions(const std::string &root) {
    setenv("XDG_STATE_HOME", (root + "/state").c_str(), 1);
    CHECK(m::savedPosition("/v/a.mp4") == 0);
    m::savePosition("/v/a.mp4", 252, 761);
    m::savePosition("/v/b.mp4", 100, 761);
    CHECK(std::abs(m::savedPosition("/v/a.mp4") - 252) < 0.1);
    m::savePosition("/v/a.mp4", 300, 761);
    CHECK(std::abs(m::savedPosition("/v/a.mp4") - 300) < 0.1);
    m::savePosition("/v/a.mp4", 755, 761);     // watched to the end: forgotten
    CHECK(m::savedPosition("/v/a.mp4") == 0);
    m::savePosition("/v/b.mp4", 5, 761);       // only just started: forgotten
    m::savePosition("/v/c.mp4", 34, 40);       // a short clip: its last 5 s are its end
    CHECK(std::abs(m::savedPosition("/v/c.mp4") - 34) < 0.1);
    m::savePosition("/v/c.mp4", 36, 40);
    CHECK(m::savedPosition("/v/c.mp4") == 0);
    CHECK(m::savedPosition("/v/b.mp4") == 0);
    m::savePosition("/v/odd\nname.mp4", 100, 761);  // never a line of its own
    for (int i = 0; i < 320; ++i) m::savePosition("/v/" + std::to_string(i), 60, 0);
    CHECK(m::savedPosition("/v/0") == 0 && m::savedPosition("/v/319") == 60);
}

static void realProbe(const std::string &root) {
    if (files::findExecutable("ffmpeg").empty() || files::findExecutable("ffprobe").empty()) {
        std::fprintf(stderr, "media_info_test: no ffmpeg/ffprobe, the real clip skipped\n");
        return;
    }
    const std::string dir = root + "/clip";
    fs::create_directories(dir);
    put(dir + "/ch.txt", ";FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=1000\ntitle=Start\n"
                         "[CHAPTER]\nTIMEBASE=1/1000\nSTART=1000\nEND=2000\ntitle=End\n");
    const std::string clip = dir + "/clip.mkv";
    const int rc = files::runWait({"ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=size=320x240:rate=25", "-f", "lavfi", "-i",
                                   "sine=f=440", "-i", dir + "/ch.txt", "-map", "0", "-map", "1", "-map_metadata", "2", "-t", "2",
                                   "-c:v", "mpeg4", "-c:a", "flac", "-metadata:s:a:0", "language=ger", clip});
    CHECK(rc == 0);
    put(dir + "/clip.en.srt", "1\n00:00:00,000 --> 00:00:01,000\nHi\n");
    const m::Video v = m::readVideo(clip);
    CHECK(v.probed);
    CHECK(v.w == 320 && v.h == 240 && std::abs(v.fps - 25) < 0.01);
    CHECK(v.duration > 1.5 && v.duration < 2.5);
    CHECK(v.vcodec == "MPEG-4");
    CHECK(v.audio.size() == 1 && v.audio[0].lang == "ger" && v.audio[0].codec == "FLAC");
    CHECK(v.chapters.size() == 2 && v.chapters[1].title == "End");
    CHECK(v.subs.size() == 1 && v.subs[0].file == dir + "/clip.en.srt" && v.subs[0].id == 1);
}

static void audio(const std::string &root) {
    // An MP3's probe: ID3 keys, "3/11", a cover, ReplayGain, lyrics with times
    const std::string flat =
        "streams.stream.0.codec_name=\"mp3\"\nstreams.stream.0.codec_type=\"audio\"\nstreams.stream.0.sample_rate=\"44100\"\n"
        "streams.stream.0.channels=2\nstreams.stream.0.bit_rate=\"320000\"\n"
        "streams.stream.1.codec_name=\"mjpeg\"\nstreams.stream.1.codec_type=\"video\"\nstreams.stream.1.disposition.attached_pic=1\n"
        "format.format_name=\"mp3\"\nformat.duration=\"247.1\"\nformat.bit_rate=\"320411\"\n"
        "format.tags.title=\"Night Ferry\"\nformat.tags.artist=\"Mira Vale\"\nformat.tags.album=\"Harbour Lights\"\n"
        "format.tags.album_artist=\"Mira Vale\"\nformat.tags.track=\"3/11\"\nformat.tags.disc=\"1\"\nformat.tags.TRACKTOTAL=\"12\"\n"
        "format.tags.date=\"2024\"\nformat.tags.genre=\"Indie folk\"\nformat.tags.REPLAYGAIN_TRACK_GAIN=\"-7.20 dB\"\n"
        "format.tags.lyrics-eng=\"[00:01.00]The last boat\\n[00:05.50]leaves at ten\"\n";
    const m::Audio a = m::parseAudioProbe(flat, "mp3");
    CHECK(a.probed && a.codec == "MP3" && a.format == "MP3 audio" && a.tagFormat == "ID3v2" && a.canWrite);
    CHECK(a.sampleRate == 44100 && a.channels == 2 && !a.lossless && a.bits == 0);
    CHECK(std::abs(a.duration - 247.1) < 0.01 && a.coverInFile);
    CHECK(a.tags.title == "Night Ferry" && a.tags.albumArtist == "Mira Vale" && a.tags.track == "3" && a.tags.trackTotal == "11");
    CHECK(a.tags.disc == "1" && a.tags.discTotal.empty() && a.tags.year == "2024");
    CHECK(a.gainTrack == "-7.20 dB");
    CHECK(a.lyricsTimed && a.lyrics.size() == 2 && a.lyrics[1].text == "leaves at ten" && std::abs(a.lyrics[1].at - 5.5) < 1e-6);
    // Ogg: the comments are on the stream, Vorbis spellings
    const m::Audio o = m::parseAudioProbe(
        "streams.stream.0.codec_name=\"flac\"\nstreams.stream.0.codec_type=\"audio\"\nstreams.stream.0.bits_per_raw_sample=\"24\"\n"
        "streams.stream.0.sample_rate=\"96000\"\nstreams.stream.0.tags.TITLE=\"Orbits\"\nstreams.stream.0.tags.TRACKNUMBER=\"1\"\n"
        "streams.stream.0.tags.TRACKTOTAL=\"6\"\nstreams.stream.0.tags.ALBUMARTIST=\"QM\"\nformat.duration=\"412\"\n", "ogg");
    CHECK(o.lossless && o.bits == 24 && o.tags.title == "Orbits" && o.tags.track == "1" && o.tags.trackTotal == "6" && o.tags.albumArtist == "QM");
    CHECK(o.tagFormat == "Vorbis comments");
    const m::Audio w = m::parseAudioProbe("streams.stream.0.codec_name=\"pcm_s16le\"\nstreams.stream.0.codec_type=\"audio\"\n"
                                          "streams.stream.0.bits_per_sample=16\nformat.duration=\"3\"\n", "wav");
    CHECK(w.codec == "PCM" && w.lossless && w.bits == 16 && !w.canWrite && !w.writeWhy.empty());

    // LRC: several stamps a line, an offset, metadata lines; plain lyrics
    bool timed = false;
    auto l = m::parseLyrics("[ar:Someone]\n[offset:+500]\n[00:10.00][00:30.00]Chorus\n[00:20.00]Verse\n", &timed);
    CHECK(timed && l.size() == 3 && l[0].text == "Chorus" && std::abs(l[0].at - 9.5) < 1e-6 && l[1].text == "Verse" && l[2].text == "Chorus");
    l = m::parseLyrics("\nFirst line\n\nSecond\n\n", &timed);
    CHECK(!timed && l.size() == 3 && l[0].text == "First line" && l[1].text.empty() && l[2].text == "Second");

    // The cover beside it: cover.jpg over folder.jpg; the album's name
    const std::string dir = root + "/album";
    put(dir + "/01 a.mp3", "x");
    put(dir + "/folder.jpg", "x");
    CHECK(m::coverBeside(dir + "/01 a.mp3", "") == dir + "/folder.jpg");
    put(dir + "/Harbour Lights.png", "x");
    CHECK(m::coverBeside(dir + "/01 a.mp3", "Harbour Lights") == dir + "/folder.jpg");
    put(dir + "/Cover.JPG", "x");
    CHECK(m::coverBeside(dir + "/01 a.mp3", "") == dir + "/Cover.JPG");
    CHECK(m::isAudioName("x.FLAC") && m::isAudioName("a.opus") && !m::isAudioName("a.jpg"));
    CHECK(m::audioMuxer("a.m4a") == "mp4" && m::audioMuxer("a.oga") == "ogg" && m::audioMuxer("a.wav").empty());

    // What ffmpeg is told: only what changed; numbers by format
    m::AudioTags from, to;
    from.title = "A"; from.track = "3"; from.trackTotal = "11";
    to = from;
    to.title = "B";
    to.artist = "C";
    auto args = m::tagArgs(from, to, "mp3");
    CHECK((args == std::vector<std::string>{"-metadata", "title=B", "-metadata", "artist=C"}));
    to.trackTotal = "12";
    args = m::tagArgs(from, to, "mp3");
    CHECK(std::find(args.begin(), args.end(), "track=3/12") != args.end());
    args = m::tagArgs(from, to, "ogg");
    CHECK(args[0] == "-metadata:s:a:0" && std::find(args.begin(), args.end(), "track=3") != args.end() &&
          std::find(args.begin(), args.end(), "TRACKTOTAL=12") != args.end());
    to = from;
    to.title.clear();
    args = m::tagArgs(from, to, "flac");
    CHECK((args == std::vector<std::string>{"-metadata", "title="}));

    // A picture block: the front cover, its MIME type and size
    std::string png = "\x89PNG\r\n\x1a\n";
    png += std::string("\0\0\0\x0dIHDR", 8);
    be32(png, 640);
    be32(png, 480);
    png += std::string(5, '\0');
    const std::string blk = m::pictureBlock(png);
    CHECK(blk.rfind("AAAAAwAAAAlpbWFnZS9wbmc", 0) == 0);  // type 3, "image/png"
    CHECK(blk.size() % 4 == 0);
}

int main() {
    char tmpl[] = "/tmp/media-info-test-XXXXXX";
    const char *root = mkdtemp(tmpl);
    if (!root) return 1;
    headers();
    exif(root);
    probe();
    sidecars(root);
    words();
    positions(root);
    realProbe(root);
    audio(root);
    std::error_code ec;
    fs::remove_all(root, ec);
    if (failures) std::fprintf(stderr, "media_info_test: %d failed\n", failures);
    else std::printf("media_info_test: ok\n");
    return failures ? 1 : 0;
}
