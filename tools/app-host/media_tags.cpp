// Tags and pictures of audio files (media.hpp). libavformat reads through a custom AVIO on the
// file's fd: it never opens a path itself, so what it reads is what Folders opened beneath the grant.
//
// FFmpeg is opened at run time (RTLD_LOCAL), the major version these headers describe (struct
// layouts change between majors): the system's libavformat.so.N, or a portable build's own
// libavformat_sw.so.N (MYSHELL_FFMPEG_SUFFIX, scripts/dist/ffmpeg-build.sh). Local, so libmpv's
// FFmpeg, loaded beside it with the same versioned symbol names, never binds to ours or ours to it.
// Without it the library still lists files, by name, with no tags or pictures.
#include "media.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/encode/SkJpegEncoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
}

#ifndef MYSHELL_FFMPEG_SUFFIX
#define MYSHELL_FFMPEG_SUFFIX ""
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>

namespace swapp {

namespace {

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

std::string extOf(const std::string &name) {
    const auto dot = name.rfind('.');
    return dot == std::string::npos ? std::string() : lower(name.substr(dot + 1));
}

// The FFmpeg functions used here, from the libraries opened at run time.
struct Ff {
    decltype(&::av_log_set_level) log_set_level = nullptr;
    decltype(&::av_malloc) malloc = nullptr;
    decltype(&::av_free) free = nullptr;
    decltype(&::av_freep) freep = nullptr;
    decltype(&::av_strerror) strerror = nullptr;
    decltype(&::av_dict_get) dict_get = nullptr;
    decltype(&::avcodec_get_name) codec_name = nullptr;
    decltype(&::avio_alloc_context) avio_alloc_context = nullptr;
    decltype(&::avio_context_free) avio_context_free = nullptr;
    decltype(&::avformat_alloc_context) alloc_context = nullptr;
    decltype(&::avformat_open_input) open_input = nullptr;
    decltype(&::avformat_find_stream_info) find_stream_info = nullptr;
    decltype(&::avformat_close_input) close_input = nullptr;
    std::string why;  // empty when loaded
};

const Ff &ff() {
    static const Ff f = [] {
        Ff r;
        // Dependencies first: libavformat's own NEEDED entries then match the loaded ones.
        auto open = [&](const char *name, int major) -> void * {
            const std::string so = std::string(name) + MYSHELL_FFMPEG_SUFFIX ".so." + std::to_string(major);
            void *h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!h && r.why.empty()) r.why = so + " not found";
            return h;
        };
        void *util = open("libavutil", LIBAVUTIL_VERSION_MAJOR);
        void *codec = util ? open("libavcodec", LIBAVCODEC_VERSION_MAJOR) : nullptr;
        void *format = codec ? open("libavformat", LIBAVFORMAT_VERSION_MAJOR) : nullptr;
        if (!format) return r;
        auto sym = [&](void *h, auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(h, name));
            if (!fn && r.why.empty()) r.why = std::string("FFmpeg has no ") + name;
        };
        sym(util, r.log_set_level, "av_log_set_level");
        sym(util, r.malloc, "av_malloc");
        sym(util, r.free, "av_free");
        sym(util, r.freep, "av_freep");
        sym(util, r.strerror, "av_strerror");
        sym(util, r.dict_get, "av_dict_get");
        sym(codec, r.codec_name, "avcodec_get_name");
        sym(format, r.avio_alloc_context, "avio_alloc_context");
        sym(format, r.avio_context_free, "avio_context_free");
        sym(format, r.alloc_context, "avformat_alloc_context");
        sym(format, r.open_input, "avformat_open_input");
        sym(format, r.find_stream_info, "avformat_find_stream_info");
        sym(format, r.close_input, "avformat_close_input");
        if (r.why.empty()) r.log_set_level(AV_LOG_QUIET);
        return r;
    }();
    return f;
}

// The fd as an AVIO source: pread from our own offset.
struct FdIo {
    int fd = -1;
    int64_t pos = 0, size = 0;
};

int ioRead(void *opaque, uint8_t *buf, int n) {
    auto *io = static_cast<FdIo *>(opaque);
    for (;;) {
        const ssize_t r = ::pread(io->fd, buf, size_t(n), off_t(io->pos));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return AVERROR(errno);
        if (r == 0) return AVERROR_EOF;
        io->pos += r;
        return int(r);
    }
}

int64_t ioSeek(void *opaque, int64_t off, int whence) {
    auto *io = static_cast<FdIo *>(opaque);
    if (whence & AVSEEK_SIZE) return io->size;
    whence &= ~AVSEEK_FORCE;
    int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? io->pos + off : whence == SEEK_END ? io->size + off : -1;
    if (to < 0) return AVERROR(EINVAL);
    io->pos = to;
    return to;
}

// An opened input on an fd; closes everything it made (not the fd).
struct Input {
    FdIo io;
    AVIOContext *avio = nullptr;
    AVFormatContext *fc = nullptr;

    bool open(int fd, std::string &err) {
        if (!ff().why.empty()) return err = "no tags: " + ff().why, false;
        struct stat st;
        if (::fstat(fd, &st) != 0) {
            err = std::strerror(errno);
            return false;
        }
        io.fd = fd;
        io.size = st.st_size;
        constexpr int kBuf = 64 * 1024;
        auto *buf = static_cast<unsigned char *>(ff().malloc(kBuf));
        if (!buf) return err = "out of memory", false;
        avio = ff().avio_alloc_context(buf, kBuf, 0, &io, ioRead, nullptr, ioSeek);
        if (!avio) {
            ff().free(buf);
            return err = "out of memory", false;
        }
        fc = ff().alloc_context();
        if (!fc) return err = "out of memory", false;
        fc->pb = avio;
        fc->flags |= AVFMT_FLAG_CUSTOM_IO;
        const int r = ff().open_input(&fc, nullptr, nullptr, nullptr);  // frees fc on failure
        if (r < 0) {
            char e[128];
            ff().strerror(r, e, sizeof e);
            err = std::string("not an audio file (") + e + ")";
            return false;
        }
        return true;
    }
    ~Input() {
        if (fc) ff().close_input(&fc);
        if (avio) {
            ff().freep(&avio->buffer);
            ff().avio_context_free(&avio);
        }
    }
};

std::string tag(const AVDictionary *a, const AVDictionary *b, std::initializer_list<const char *> keys) {
    for (const AVDictionary *d : {a, b}) {
        if (!d) continue;
        for (const char *k : keys)
            if (const AVDictionaryEntry *e = ff().dict_get(d, k, nullptr, 0); e && e->value && *e->value) {
                std::string v = e->value;
                while (!v.empty() && std::isspace((unsigned char)v.back())) v.pop_back();
                size_t i = 0;
                while (i < v.size() && std::isspace((unsigned char)v[i])) ++i;
                if (i < v.size()) return v.substr(i);
            }
    }
    return {};
}

// "3/12" -> 3; "2001-05-02" -> 2001 (the first run of digits).
uint32_t leadingNumber(const std::string &s) {
    size_t i = 0;
    while (i < s.size() && !std::isdigit((unsigned char)s[i])) ++i;
    uint64_t n = 0;
    size_t digits = 0;
    while (i < s.size() && std::isdigit((unsigned char)s[i]) && digits < 9) n = n * 10 + uint64_t(s[i++] - '0'), ++digits;
    return uint32_t(n);
}

int audioStream(const AVFormatContext *fc) {
    for (unsigned i = 0; i < fc->nb_streams; ++i)
        if (fc->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) return int(i);
    return -1;
}

const AVStream *pictureStream(const AVFormatContext *fc) {
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVStream *st = fc->streams[i];
        if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) && st->attached_pic.data && st->attached_pic.size > 0) return st;
    }
    return nullptr;
}

std::string codecName(AVCodecID id) {
    std::string n = ff().codec_name(id);
    if (n.rfind("pcm_", 0) == 0) return "pcm";
    if (n == "mp3float") return "mp3";
    return n;
}

// The folder's picture file names, best first.
int coverRank(const std::string &name) {
    const std::string ext = extOf(name);
    if (ext != "jpg" && ext != "jpeg" && ext != "png" && ext != "webp") return -1;
    const std::string stem = lower(name.substr(0, name.rfind('.')));
    static const char *const kNames[] = {"cover", "folder", "front", "album", "albumart", "albumartlarge", "thumb"};
    for (int i = 0; i < int(std::size(kNames)); ++i)
        if (stem == kNames[i]) return i;
    return -1;
}

std::string folderCoverName(int dirFd) {
    if (dirFd < 0) return {};
    const int fd = ::dup(dirFd);
    if (fd < 0) return {};
    DIR *dir = ::fdopendir(fd);
    if (!dir) {
        ::close(fd);
        return {};
    }
    ::rewinddir(dir);
    std::string best;
    int bestRank = 1 << 20;
    size_t n = 0;
    while (dirent *de = ::readdir(dir)) {
        if (++n > 5000) break;
        const int r = coverRank(de->d_name);
        if (r >= 0 && r < bestRank) bestRank = r, best = de->d_name;
    }
    ::closedir(dir);
    return best;
}

}  // namespace

bool isAudioName(const std::string &name) {
    static const char *const kExt[] = {"mp3", "flac", "ogg", "oga", "opus", "m4a", "m4b", "aac", "wav", "aif", "aiff", "wma", "ape", "wv", "mka", "alac"};
    const std::string e = extOf(name);
    return !e.empty() && std::find_if(std::begin(kExt), std::end(kExt), [&](const char *k) { return e == k; }) != std::end(kExt);
}

bool readTags(int fd, Tags &t, std::string &err) {
    Input in;
    if (!in.open(fd, err)) return false;
    AVFormatContext *fc = in.fc;
    int ai = audioStream(fc);
    // The duration of an MP3 without a Xing header is only estimated here: a short look is enough.
    fc->max_analyze_duration = AV_TIME_BASE / 2;
    if (ai < 0 || fc->duration <= 0 || fc->streams[ai]->codecpar->sample_rate <= 0) {
        ff().find_stream_info(fc, nullptr);
        ai = audioStream(fc);
    }
    if (ai < 0) {
        err = "no audio in it";
        return false;
    }
    const AVStream *st = fc->streams[ai];
    const AVDictionary *m = fc->metadata, *sm = st->metadata;
    t.title = tag(m, sm, {"title"});
    t.artist = tag(m, sm, {"artist", "performer"});
    t.album = tag(m, sm, {"album"});
    t.albumArtist = tag(m, sm, {"album_artist", "albumartist", "album artist", "TPE2"});
    t.genre = tag(m, sm, {"genre"});
    t.composer = tag(m, sm, {"composer"});
    t.year = leadingNumber(tag(m, sm, {"date", "year", "originaldate", "TDRC", "TYER", "TORY"}));
    if (t.year > 9999) t.year = leadingNumber(std::to_string(t.year).substr(0, 4));
    t.track = leadingNumber(tag(m, sm, {"track", "tracknumber"}));
    t.disc = leadingNumber(tag(m, sm, {"disc", "discnumber"}));
    int64_t dur = fc->duration > 0 ? fc->duration * 1000 / AV_TIME_BASE : 0;
    if (dur <= 0 && st->duration > 0) dur = int64_t(double(st->duration) * av_q2d(st->time_base) * 1000);
    t.durationMs = uint32_t(std::clamp<int64_t>(dur, 0, UINT32_MAX));
    t.codec = codecName(st->codecpar->codec_id);
    const int64_t br = st->codecpar->bit_rate > 0 ? st->codecpar->bit_rate : fc->bit_rate;
    t.bitrate = uint32_t(std::max<int64_t>(br, 0) / 1000);
    t.sampleRate = uint32_t(std::max(st->codecpar->sample_rate, 0));
    t.hasCover = pictureStream(fc) != nullptr;
    return true;
}

bool folderHasCover(int dirFd) { return !folderCoverName(dirFd).empty(); }

bool isDiscFolder(const std::string &name) {
    std::string l;
    for (char c : name) l += char(std::tolower(static_cast<unsigned char>(c)));
    size_t i = 0;
    for (const char *p : {"disc", "disk", "cd"})
        if (l.compare(0, std::strlen(p), p) == 0) {
            i = std::strlen(p);
            break;
        }
    if (i == 0) return false;
    while (i < l.size() && (l[i] == ' ' || l[i] == '_' || l[i] == '-' || l[i] == '.')) ++i;
    const size_t digits = i;
    while (i < l.size() && std::isdigit(static_cast<unsigned char>(l[i]))) ++i;
    return i > digits && i == l.size();
}

bool readCover(int fd, int dirFd, std::string &bytes, std::string &err) {
    {
        Input in;
        std::string why;
        if (fd >= 0 && in.open(fd, why))
            if (const AVStream *st = pictureStream(in.fc)) {
                bytes.assign(reinterpret_cast<const char *>(st->attached_pic.data), size_t(st->attached_pic.size));
                return true;
            }
    }
    const std::string name = folderCoverName(dirFd);
    if (name.empty()) {
        err = "no picture";
        return false;
    }
    const int pf = ::openat(dirFd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (pf < 0) {
        err = std::strerror(errno);
        return false;
    }
    struct stat st;
    if (::fstat(pf, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > (32 << 20)) {
        ::close(pf);
        err = "no picture";
        return false;
    }
    bytes.resize(size_t(st.st_size));
    size_t got = 0;
    while (got < bytes.size()) {
        const ssize_t r = ::pread(pf, bytes.data() + got, bytes.size() - got, off_t(got));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += size_t(r);
    }
    ::close(pf);
    bytes.resize(got);
    if (bytes.empty()) err = "no picture";
    return !bytes.empty();
}

std::string scaleCover(const std::string &bytes, uint32_t size) {
    sk_sp<SkData> data = SkData::MakeWithCopy(bytes.data(), bytes.size());
    sk_sp<SkImage> img = SkImages::DeferredFromEncodedData(data);
    if (!img || img->width() <= 0 || img->height() <= 0) return {};
    const int big = std::max(img->width(), img->height());
    if (size == 0 || big <= int(size)) return bytes;
    const float k = float(size) / float(big);
    const int w = std::max(1, int(img->width() * k + 0.5f)), h = std::max(1, int(img->height() * k + 0.5f));
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kOpaque_SkAlphaType))) return {};
    if (!img->scalePixels(bm.pixmap(), SkSamplingOptions(SkCubicResampler::Mitchell()))) return {};
    SkDynamicMemoryWStream out;
    SkJpegEncoder::Options opts;
    opts.fQuality = 88;
    if (!SkJpegEncoder::Encode(&out, bm.pixmap(), opts)) return {};
    sk_sp<SkData> enc = out.detachAsData();
    return std::string(static_cast<const char *>(enc->data()), enc->size());
}

}  // namespace swapp
