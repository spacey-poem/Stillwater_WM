// myshell-thumbnailer: makes one file's thumbnail record (vault::thumb::Record, the MyShell repo's
// core/thumbrecord.h) — ThumbHash, a WebP poster and, for videos, a storyboard sprite — in a process
// of its own, so a decoder that crashes or hangs on a bad file takes nothing else with it. A Qt-free
// port of the MyShell repo's core/thumbnailer/main.cpp: the same records, the same wire format.
//
//   myshell-thumbnailer --fd N        serve on socket N (each frame a 4-byte big-endian length and a
//                                     CBOR map with an "op"):
//       {op:"job", name, size}  the client owns the file and hands over the bytes asked for:
//                               helper {op:"read", off, len}, client {op:"data", b} or {op:"data", err:1}
//                               (the vault: no plaintext ever touches the disk)
//       {op:"job", path, id}    a file the helper opens itself (Files' local thumbnails)
//       reply: {op:"done", rec, id?} or {op:"fail", why, id?}
//   myshell-thumbnailer FILE [DIR]    one file, for trying it out: prints the record and writes
//                                     DIR/poster.webp, DIR/story.webp, DIR/hash.png
//
// Pictures: Skia's decoders (JPEG decoded small in the decoder, others sampled), EXIF orientation;
// camera RAW by its embedded JPEG preview; SVG through Skia's SVG module. PDFs: poppler's pdftoppm and
// pdfinfo (a vault's PDF goes to them in a memfd). Videos and audio: FFmpeg, opened at run time (the
// system's, else a portable build's own), straight from the byte source: a frame is had by seeking to
// the nearest keyframe and decoding just that. HEIC, AVIF, TIFF and the like also through FFmpeg.

#include "format.hpp"
#include "thumbhash.hpp"

#include "include/codec/SkAndroidCodec.h"
#include "include/codec/SkBmpDecoder.h"
#include "include/codec/SkCodec.h"
#include "include/codec/SkEncodedOrigin.h"
#include "include/codec/SkGifDecoder.h"
#include "include/codec/SkIcoDecoder.h"
#include "include/codec/SkJpegDecoder.h"
#include "include/codec/SkPixmapUtils.h"
#include "include/codec/SkPngDecoder.h"
#include "include/codec/SkWbmpDecoder.h"
#include "include/codec/SkWebpDecoder.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/encode/SkPngEncoder.h"
#include "include/encode/SkWebpEncoder.h"
#include "modules/svg/include/SkSVGDOM.h"
#include "modules/svg/include/SkSVGRenderContext.h"
#include "modules/svg/include/SkSVGSVG.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libavutil/pixdesc.h>
}

#ifndef MYSHELL_FFMPEG_SUFFIX
#define MYSHELL_FFMPEG_SUFFIX ""
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <list>
#include <poll.h>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <type_traits>
#include <unistd.h>
#include <vector>
#include <zlib.h>

using vault::cbor::Value;
using vault::thumb::Kind;
using vault::thumb::Record;

namespace {

constexpr int kVersion = 2;
constexpr int kPosterSize = 256;
constexpr int kStoryCols = 6;
constexpr int kStoryFrames = 36;
constexpr int kStoryBox = 192;  // a frame's long side (16:9 -> 192x108)
constexpr uint32_t kMaxFrame = 64u << 20;
static_assert(kVersion == vault::thumb::kVersion);

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

std::string extOf(const std::string &name) {
    const auto slash = name.rfind('/');
    const auto dot = name.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return {};
    return lower(name.substr(dot + 1));
}

bool oneOf(const std::string &s, std::initializer_list<const char *> list) {
    for (const char *x : list)
        if (s == x) return true;
    return false;
}

// ── Frames ──

bool writeAll(int fd, const char *data, size_t length) {
    while (length > 0) {
        const ssize_t n = ::write(fd, data, length);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data += n;
        length -= size_t(n);
    }
    return true;
}

bool readAll(int fd, char *data, size_t length) {
    while (length > 0) {
        const ssize_t n = ::read(fd, data, length);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        data += n;
        length -= size_t(n);
    }
    return true;
}

bool sendFrame(int fd, const Value &m) {
    const std::string body = vault::cbor::encode(m);
    const uint32_t n = uint32_t(body.size());
    const char len[4] = {char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
    return writeAll(fd, len, 4) && writeAll(fd, body.data(), body.size());
}

bool receiveFrame(int fd, Value *m) {
    char len[4];
    if (!readAll(fd, len, 4)) return false;
    const uint32_t n = (uint32_t(uint8_t(len[0])) << 24) | (uint32_t(uint8_t(len[1])) << 16) |
                       (uint32_t(uint8_t(len[2])) << 8) | uint32_t(uint8_t(len[3]));
    if (n > kMaxFrame) return false;
    std::string body(n, '\0');
    if (!readAll(fd, body.data(), n)) return false;
    bool ok = false;
    *m = vault::cbor::decode(body, &ok);
    return ok && m->isMap();
}

// ── Where the bytes come from ──

class Source {
public:
    virtual ~Source() = default;
    virtual int64_t size() const = 0;
    // Up to len bytes at off; the count (0 at the end), -1 on error.
    virtual int64_t read(int64_t off, char *buf, int64_t len) = 0;
    // The file on disk, when there is one (for the programs that want a path).
    virtual std::string path() const { return {}; }
    virtual bool failed() const { return false; }

    // Everything, up to cap bytes; "" (and false) past it or on an error.
    bool readWhole(std::string *out, int64_t cap) {
        const int64_t n = size();
        if (n <= 0 || n > cap) return false;
        out->resize(size_t(n));
        int64_t done = 0;
        while (done < n) {
            const int64_t r = read(done, out->data() + done, n - done);
            if (r <= 0) return false;
            done += r;
        }
        return true;
    }
};

class FileSource : public Source {
public:
    explicit FileSource(std::string path) : path_(std::move(path)) {
        fd_ = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        struct stat st {};
        if (fd_ >= 0 && ::fstat(fd_, &st) == 0 && S_ISREG(st.st_mode)) size_ = st.st_size;
        else if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }
    ~FileSource() override {
        if (fd_ >= 0) ::close(fd_);
    }
    bool ok() const { return fd_ >= 0; }
    int64_t size() const override { return size_; }
    int64_t read(int64_t off, char *buf, int64_t len) override {
        for (;;) {
            const ssize_t n = ::pread(fd_, buf, size_t(len), off_t(off));
            if (n < 0 && errno == EINTR) continue;
            return n;
        }
    }
    std::string path() const override { return path_; }

private:
    std::string path_;
    int fd_ = -1;
    int64_t size_ = 0;
};

// The client's file, asked for over the socket a block at a time, the last few blocks kept
// (decoders re-read headers and indexes a lot).
class RemoteSource : public Source {
public:
    RemoteSource(int fd, int64_t size) : fd_(fd), size_(size) {}
    bool failed() const override { return failed_; }
    int64_t size() const override { return size_; }
    int64_t read(int64_t off, char *buf, int64_t len) override {
        if (off < 0) return -1;
        int64_t done = 0;
        while (done < len && off + done < size_) {
            const int64_t at = off + done;
            const int64_t index = at / kBlock;
            const std::string *block = fetch(index);
            if (!block) return done ? done : -1;
            const int64_t inBlock = at - index * kBlock;
            if (inBlock >= int64_t(block->size())) break;
            const int64_t n = std::min(len - done, int64_t(block->size()) - inBlock);
            std::memcpy(buf + done, block->data() + inBlock, size_t(n));
            done += n;
        }
        return done;
    }

private:
    static constexpr int64_t kBlock = 256 * 1024;
    static constexpr int kKeep = 64;  // 16 MB

    const std::string *fetch(int64_t index) {
        for (auto it = lru_.begin(); it != lru_.end(); ++it) {
            if (it->first == index) {
                lru_.splice(lru_.begin(), lru_, it);
                return &lru_.front().second;
            }
        }
        if (failed_) return nullptr;
        if (!sendFrame(fd_, Value::map({{"op", "read"}, {"off", index * kBlock}, {"len", kBlock}}))) {
            failed_ = true;
            return nullptr;
        }
        Value reply;
        if (!receiveFrame(fd_, &reply) || reply.value("err").toInteger()) {
            failed_ = true;
            return nullptr;
        }
        lru_.emplace_front(index, reply.value("b").toByteArray());
        if (int(lru_.size()) > kKeep) lru_.pop_back();
        return &lru_.front().second;
    }

    int fd_;
    int64_t size_;
    bool failed_ = false;
    std::list<std::pair<int64_t, std::string>> lru_;
};

// ── Pictures ──

SkISize fitSize(int w, int h, int bw, int bh) {
    if (w <= 0 || h <= 0) return {0, 0};
    const double s = std::min(double(bw) / w, double(bh) / h);
    return {std::max(1, int(std::lround(w * s))), std::max(1, int(std::lround(h * s)))};
}

// The picture drawn into w x h (any aspect), smoothly.
sk_sp<SkImage> resized(const sk_sp<SkImage> &image, int w, int h, bool opaque) {
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::MakeN32(w, h, opaque ? kOpaque_SkAlphaType : kPremul_SkAlphaType)))
        return nullptr;
    bm.eraseColor(opaque ? SK_ColorBLACK : SK_ColorTRANSPARENT);
    SkCanvas canvas(bm);
    // Mipmaps for big reductions, then a cubic for the last step's sharpness.
    const bool far = image->width() > w * 3 || image->height() > h * 3;
    sk_sp<SkImage> src = far ? image->withDefaultMipmaps() : image;
    const SkSamplingOptions sampling = far ? SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear)
                                           : SkSamplingOptions(SkCubicResampler::Mitchell());
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    canvas.drawImageRect(src, SkRect::MakeIWH(w, h), sampling, &paint);
    bm.setImmutable();
    return bm.asImage();
}

sk_sp<SkImage> fit(const sk_sp<SkImage> &image, int box) {
    if (!image) return nullptr;
    if (image->width() <= box && image->height() <= box) return image;
    const SkISize s = fitSize(image->width(), image->height(), box, box);
    return resized(image, s.width(), s.height(), image->isOpaque());
}

std::string webp(const sk_sp<SkImage> &image, float quality) {
    if (!image) return {};
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::MakeN32(image->width(), image->height(),
                                                image->isOpaque() ? kOpaque_SkAlphaType : kPremul_SkAlphaType)) ||
        !image->readPixels(bm.pixmap(), 0, 0))
        return {};
    SkDynamicMemoryWStream out;
    SkWebpEncoder::Options o;
    o.fCompression = SkWebpEncoder::Compression::kLossy;
    o.fQuality = quality;
    if (!SkWebpEncoder::Encode(&out, bm.pixmap(), o)) return {};
    sk_sp<SkData> d = out.detachAsData();
    return std::string(static_cast<const char *>(d->data()), d->size());
}

thumbhash::Rgba rgbaOf(const sk_sp<SkImage> &image) {
    thumbhash::Rgba out;
    if (!image) return out;
    out.w = image->width();
    out.h = image->height();
    out.px.resize(size_t(out.w) * size_t(out.h) * 4);
    const SkImageInfo info = SkImageInfo::Make(out.w, out.h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
    if (!image->readPixels(info, out.px.data(), size_t(out.w) * 4, 0, 0)) return {};
    return out;
}

void setPoster(Record *r, const sk_sp<SkImage> &image) {
    const sk_sp<SkImage> poster = fit(image, kPosterSize);
    if (!poster) return;
    r->poster = webp(poster, 75);
    r->posterW = poster->width();
    r->posterH = poster->height();
    r->hash = thumbhash::encode(rgbaOf(fit(poster, 100)));
}

const std::vector<SkCodecs::Decoder> &decoders() {
    static const std::vector<SkCodecs::Decoder> d = {SkJpegDecoder::Decoder(), SkPngDecoder::Decoder(),
                                                     SkWebpDecoder::Decoder(), SkGifDecoder::Decoder(),
                                                     SkBmpDecoder::Decoder(),  SkIcoDecoder::Decoder(),
                                                     SkWbmpDecoder::Decoder()};
    return d;
}

bool skiaKnows(const std::string &head) {
    const void *p = head.data();
    const size_t n = head.size();
    return SkJpegDecoder::IsJpeg(p, n) || SkPngDecoder::IsPng(p, n) || SkWebpDecoder::IsWebp(p, n) ||
           SkGifDecoder::IsGif(p, n) || SkBmpDecoder::IsBmp(p, n) || SkIcoDecoder::IsIco(p, n);
}

// Decoded at about twice the poster (JPEG does that in the decoder, others are sampled), turned as
// its EXIF says. *shown: the original's size as shown.
sk_sp<SkImage> decodePicture(sk_sp<SkData> data, SkISize *shown) {
    std::unique_ptr<SkCodec> codec = SkCodec::MakeFromData(std::move(data), decoders());
    if (!codec) return nullptr;
    const SkEncodedOrigin origin = codec->getOrigin();
    std::unique_ptr<SkAndroidCodec> ac = SkAndroidCodec::MakeFromCodec(std::move(codec));
    if (!ac) return nullptr;
    const SkISize full = ac->getInfo().dimensions();
    if (full.isEmpty()) return nullptr;
    const int box = kPosterSize * 2;
    int sample = std::max(1, std::min(full.width() / box, full.height() / box));
    const SkISize dims = ac->getSampledDimensions(sample);
    // A picture that can't be decoded smaller and would take more than ~1.5 GB: none
    if (int64_t(dims.width()) * dims.height() > (int64_t(400) << 20)) return nullptr;
    SkBitmap bm;
    const SkImageInfo info = SkImageInfo::MakeN32(dims.width(), dims.height(), ac->computeOutputAlphaType(false),
                                                  SkColorSpace::MakeSRGB());
    if (!bm.tryAllocPixels(info)) return nullptr;
    SkAndroidCodec::AndroidOptions opts;
    opts.fSampleSize = sample;
    const SkCodec::Result res = ac->getAndroidPixels(info, bm.getPixels(), bm.rowBytes(), &opts);
    if (res != SkCodec::kSuccess && res != SkCodec::kIncompleteInput && res != SkCodec::kErrorInInput)
        return nullptr;
    const bool swaps = SkEncodedOriginSwapsWidthHeight(origin);
    if (shown) *shown = swaps ? SkISize{full.height(), full.width()} : full;
    if (origin == kTopLeft_SkEncodedOrigin) {
        bm.setImmutable();
        return bm.asImage();
    }
    SkBitmap turned;
    if (!turned.tryAllocPixels(swaps ? SkPixmapUtils::SwapWidthHeight(info) : info)) return nullptr;
    if (!SkPixmapUtils::Orient(turned.pixmap(), bm.pixmap(), origin)) return nullptr;
    turned.setImmutable();
    return turned.asImage();
}

sk_sp<SkData> wholeData(Source *src, int64_t cap) {
    const std::string p = src->path();
    if (!p.empty()) return SkData::MakeFromFileName(p.c_str());
    std::string bytes;
    if (!src->readWhole(&bytes, cap)) return nullptr;
    return SkData::MakeWithCopy(bytes.data(), bytes.size());
}

bool pictureRecord(Source *src, Record *r, std::string *why) {
    SkISize shown;
    sk_sp<SkImage> image = decodePicture(wholeData(src, int64_t(512) << 20), &shown);
    if (!image) {
        *why = "the picture couldn't be decoded";
        return false;
    }
    r->kind = Kind::Image;
    r->srcW = shown.width();
    r->srcH = shown.height();
    setPoster(r, image);
    return !r->poster.empty();
}

// Camera RAW: the largest JPEG preview inside it.
bool rawRecord(Source *src, Record *r, std::string *why) {
    std::string bytes;
    if (!src->readWhole(&bytes, int64_t(256) << 20)) {
        *why = "the file couldn't be read";
        return false;
    }
    size_t bestAt = 0, bestLen = 0;
    int64_t bestArea = 0;
    int tried = 0;
    for (size_t at = bytes.find("\xFF\xD8\xFF"); at != std::string::npos && tried < 64;
         at = bytes.find("\xFF\xD8\xFF", at + 3)) {
        ++tried;
        sk_sp<SkData> d = SkData::MakeWithoutCopy(bytes.data() + at, bytes.size() - at);
        std::unique_ptr<SkCodec> c = SkCodec::MakeFromData(d, {SkJpegDecoder::Decoder()});
        if (!c) continue;
        const SkISize s = c->dimensions();
        if (int64_t(s.width()) * s.height() > bestArea) {
            bestArea = int64_t(s.width()) * s.height();
            bestAt = at;
            bestLen = bytes.size() - at;
        }
    }
    if (!bestArea) {
        *why = "no preview inside this camera RAW";
        return false;
    }
    SkISize shown;
    sk_sp<SkImage> image = decodePicture(SkData::MakeWithCopy(bytes.data() + bestAt, bestLen), &shown);
    if (!image) {
        *why = "the RAW's preview couldn't be decoded";
        return false;
    }
    r->kind = Kind::Image;
    r->srcW = shown.width();
    r->srcH = shown.height();
    setPoster(r, image);
    return !r->poster.empty();
}

bool svgRecord(Source *src, const std::string &ext, Record *r, std::string *why) {
    std::string bytes;
    if (!src->readWhole(&bytes, 64 << 20)) {
        *why = "the file couldn't be read";
        return false;
    }
    if (ext == "svgz" || (bytes.size() > 2 && uint8_t(bytes[0]) == 0x1f && uint8_t(bytes[1]) == 0x8b)) {
        z_stream z{};
        if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return false;
        std::string out;
        char buf[65536];
        z.next_in = reinterpret_cast<Bytef *>(bytes.data());
        z.avail_in = uInt(bytes.size());
        int rc = Z_OK;
        while (rc == Z_OK && out.size() < (64u << 20)) {
            z.next_out = reinterpret_cast<Bytef *>(buf);
            z.avail_out = sizeof buf;
            rc = inflate(&z, Z_NO_FLUSH);
            out.append(buf, sizeof buf - z.avail_out);
        }
        inflateEnd(&z);
        if (rc != Z_STREAM_END) {
            *why = "a broken .svgz";
            return false;
        }
        bytes.swap(out);
    }
    SkMemoryStream stream(bytes.data(), bytes.size(), false);
    sk_sp<SkSVGDOM> dom = SkSVGDOM::Builder().make(stream);
    if (!dom || !dom->getRoot()) {
        *why = "not an SVG Skia can draw";
        return false;
    }
    const int box = kPosterSize * 2;
    SkSize own = dom->getRoot()->intrinsicSize(SkSVGLengthContext(SkSize::Make(box, box)));
    if (own.isEmpty()) own = SkSize::Make(box, box);
    const SkISize s = fitSize(int(std::ceil(own.width())), int(std::ceil(own.height())), box, box);
    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::MakeN32Premul(s.width(), s.height()))) return false;
    bm.eraseColor(SK_ColorTRANSPARENT);
    SkCanvas c(bm);
    c.scale(float(s.width()) / own.width(), float(s.height()) / own.height());
    dom->setContainerSize(own);
    dom->render(&c);
    bm.setImmutable();
    r->kind = Kind::Image;
    r->srcW = int(std::lround(own.width()));
    r->srcH = int(std::lround(own.height()));
    setPoster(r, bm.asImage());
    return !r->poster.empty();
}

// ── PDFs: poppler's tools ──

// argv run with the file as fd 3 (when inFd >= 0), its output captured; false on a failure or after
// timeoutMs (it's killed). It dies with this process, too.
bool runCapture(const std::vector<std::string> &argv, int inFd, int timeoutMs, std::string *out) {
    int pipeFds[2];
    if (::pipe2(pipeFds, O_CLOEXEC) != 0) return false;
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipeFds[0]);
        ::close(pipeFds[1]);
        return false;
    }
    if (pid == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        const int nul = ::open("/dev/null", O_RDWR);
        ::dup2(nul, 0);
        ::dup2(pipeFds[1], 1);
        ::dup2(nul, 2);
        if (inFd >= 0) ::dup2(inFd, 3);
        ::close_range(inFd >= 0 ? 4 : 3, ~0U, 0);
        std::vector<char *> args;
        for (const std::string &a : argv) args.push_back(const_cast<char *>(a.c_str()));
        args.push_back(nullptr);
        ::execvp(args[0], args.data());
        ::_exit(127);
    }
    ::close(pipeFds[1]);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    bool timedOut = false;
    char buf[65536];
    for (;;) {
        const int left = int(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
        if (left <= 0) {
            timedOut = true;
            break;
        }
        pollfd p{pipeFds[0], POLLIN, 0};
        const int pr = ::poll(&p, 1, left);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) continue;
        const ssize_t n = ::read(pipeFds[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out->append(buf, size_t(n));
        if (out->size() > (64u << 20)) {
            timedOut = true;
            break;
        }
    }
    ::close(pipeFds[0]);
    if (timedOut) ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return !timedOut && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool pdfRecord(Source *src, Record *r, std::string *why) {
    // pdftoppm wants a file it can seek in: the file itself, or (a vault's) a memfd, never the disk
    int memfd = -1;
    std::string path = src->path();
    if (path.empty()) {
        std::string bytes;
        if (!src->readWhole(&bytes, int64_t(512) << 20)) {
            *why = "the file couldn't be read";
            return false;
        }
        memfd = ::memfd_create("thumbnail-pdf", MFD_CLOEXEC);
        if (memfd < 0 || !writeAll(memfd, bytes.data(), bytes.size())) {
            if (memfd >= 0) ::close(memfd);
            *why = "no memory for the PDF";
            return false;
        }
        path = "/dev/fd/3";
    }
    std::string png, info;
    const bool ok = runCapture({"pdftoppm", "-png", "-f", "1", "-l", "1", "-scale-to", std::to_string(kPosterSize * 2), path},
                               memfd, 30000, &png);
    if (ok) runCapture({"pdfinfo", path}, memfd, 10000, &info);
    if (memfd >= 0) ::close(memfd);
    if (!ok || png.empty()) {
        *why = ::access("/usr/bin/pdftoppm", X_OK) == 0 || !png.empty() ? "pdftoppm couldn't draw its first page"
                                                                         : "no pdftoppm (poppler-utils)";
        return false;
    }
    SkISize shown;
    sk_sp<SkImage> page = decodePicture(SkData::MakeWithCopy(png.data(), png.size()), &shown);
    if (!page) {
        *why = "pdftoppm's picture couldn't be read";
        return false;
    }
    r->kind = Kind::Pdf;
    if (const auto at = info.find("\nPages:"); at != std::string::npos) r->pages = std::atoi(info.c_str() + at + 7);
    else if (info.rfind("Pages:", 0) == 0) r->pages = std::atoi(info.c_str() + 6);
    r->srcW = shown.width();
    r->srcH = shown.height();
    setPoster(r, page);
    return !r->poster.empty();
}

// ── FFmpeg, opened at run time ──
//
// The major version these headers describe (struct layouts change between majors): the system's
// libavformat.so.N first (it has the video decoders), else a portable build's own (its suffix).

#define FF_FUNCTIONS(X)                                                                                         \
    X(util, av_log_set_level) X(util, av_malloc) X(util, av_freep) X(util, av_frame_alloc) X(util, av_frame_free) \
    X(util, av_frame_unref) X(util, av_display_rotation_get) X(util, av_rescale_q) X(util, av_pix_fmt_desc_get)   \
    X(codec, av_packet_alloc) X(codec, av_packet_free) X(codec, av_packet_unref) X(codec, avcodec_find_decoder)    \
    X(codec, avcodec_alloc_context3) X(codec, avcodec_parameters_to_context) X(codec, avcodec_open2)              \
    X(codec, avcodec_free_context) X(codec, avcodec_flush_buffers) X(codec, avcodec_send_packet)                  \
    X(codec, avcodec_receive_frame) X(codec, av_packet_side_data_get) X(format, avio_alloc_context)               \
    X(format, avio_context_free) X(format, avformat_alloc_context) X(format, avformat_open_input)                 \
    X(format, avformat_find_stream_info) X(format, avformat_close_input) X(format, av_guess_sample_aspect_ratio)   \
    X(format, av_seek_frame) X(format, av_read_frame)

struct Ff {
#define FF_DECLARE(lib, name) decltype(&::name) name = nullptr;
    FF_FUNCTIONS(FF_DECLARE)
#undef FF_DECLARE
    std::string why;  // empty when loaded
};

const Ff &ff() {
    static const Ff f = [] {
        Ff r;
        void *util = nullptr, *codec = nullptr, *format = nullptr;
        std::vector<std::string> suffixes = {""};
        if (*MYSHELL_FFMPEG_SUFFIX) suffixes.push_back(MYSHELL_FFMPEG_SUFFIX);
        for (const std::string &suffix : suffixes) {
            if (format) break;
            auto open = [&](const char *name, int major) {
                const std::string so = std::string(name) + suffix + ".so." + std::to_string(major);
                return dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
            };
            util = open("libavutil", LIBAVUTIL_VERSION_MAJOR);
            codec = util ? open("libavcodec", LIBAVCODEC_VERSION_MAJOR) : nullptr;
            format = codec ? open("libavformat", LIBAVFORMAT_VERSION_MAJOR) : nullptr;
        }
        if (!format) {
            r.why = "no FFmpeg (libavformat.so." + std::to_string(LIBAVFORMAT_VERSION_MAJOR) + ")";
            return r;
        }
        auto sym = [&](void *h, auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(h, name));
            if (!fn && r.why.empty()) r.why = std::string("FFmpeg has no ") + name;
        };
#define FF_RESOLVE(lib, name) sym(lib, r.name, #name);
        FF_FUNCTIONS(FF_RESOLVE)
#undef FF_RESOLVE
        if (r.why.empty()) r.av_log_set_level(AV_LOG_QUIET);
        return r;
    }();
    return f;
}

struct AvIo {
    Source *src = nullptr;
    int64_t pos = 0;
};

int avRead(void *opaque, uint8_t *buf, int size) {
    auto *io = static_cast<AvIo *>(opaque);
    const int64_t n = io->src->read(io->pos, reinterpret_cast<char *>(buf), size);
    if (n < 0) return AVERROR(EIO);
    if (n == 0) return AVERROR_EOF;
    io->pos += n;
    return int(n);
}

int64_t avSeek(void *opaque, int64_t offset, int whence) {
    auto *io = static_cast<AvIo *>(opaque);
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return io->src->size();
    case SEEK_SET: io->pos = offset; break;
    case SEEK_CUR: io->pos += offset; break;
    case SEEK_END: io->pos = io->src->size() + offset; break;
    default: return -1;
    }
    return io->pos;
}

// How interesting a frame looks: its brightness's spread (a black or one-colour title card scores ~0).
double interest(const sk_sp<SkImage> &image) {
    const thumbhash::Rgba small = rgbaOf(resized(image, 32, 32, true));
    if (small.empty()) return 0;
    double sum = 0, sq = 0;
    const int n = small.w * small.h;
    for (int i = 0; i < n; ++i) {
        const uint8_t *p = small.px.data() + size_t(i) * 4;
        const double l = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
        sum += l;
        sq += l * l;
    }
    const double mean = sum / n;
    return std::sqrt(std::max(0.0, sq / n - mean * mean));
}

// A decoded frame (any software pixel format FFmpeg describes: planar or packed YUV of any depth,
// RGB, gray, palette) sampled into w x h RGB. No libswscale: a portable FFmpeg has none.
sk_sp<SkImage> frameToImage(const AVFrame *f, int w, int h) {
    const Ff &F = ff();
    const AVPixFmtDescriptor *d = F.av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!d || (d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_BITSTREAM)) || d->nb_components < 1) return nullptr;
    const bool rgb = d->flags & AV_PIX_FMT_FLAG_RGB;
    const bool pal = d->flags & AV_PIX_FMT_FLAG_PAL;
    const bool be = d->flags & AV_PIX_FMT_FLAG_BE;
    const bool gray = !rgb && !pal && d->nb_components < 3;
    auto comp = [&](int c, int x, int y) -> int {
        const AVComponentDescriptor &cd = d->comp[c];
        if (!rgb && (c == 1 || c == 2)) {
            x >>= d->log2_chroma_w;
            y >>= d->log2_chroma_h;
        }
        const uint8_t *p = f->data[cd.plane] + ptrdiff_t(y) * f->linesize[cd.plane] + ptrdiff_t(x) * cd.step + cd.offset;
        const uint32_t mask = (1u << cd.depth) - 1;
        uint32_t v;
        if (cd.depth + cd.shift <= 8) v = (uint32_t(p[0]) >> cd.shift) & mask;
        else v = ((be ? (uint32_t(p[0]) << 8 | p[1]) : (uint32_t(p[1]) << 8 | p[0])) >> cd.shift) & mask;
        return cd.depth > 8 ? int(v >> (cd.depth - 8)) : cd.depth < 8 ? int(v << (8 - cd.depth)) : int(v);
    };
    // YUV: the range and matrix the stream says (unsaid: BT.709 for HD, BT.601 below)
    const bool full = f->color_range == AVCOL_RANGE_JPEG || std::strncmp(d->name, "yuvj", 4) == 0;
    double kr = 0.299, kb = 0.114;
    if (f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720)) kr = 0.2126, kb = 0.0722;
    else if (f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL) kr = 0.2627, kb = 0.0593;
    const double kg = 1 - kr - kb;

    SkBitmap bm;
    if (!bm.tryAllocPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kOpaque_SkAlphaType))) return nullptr;
    auto clamp8 = [](double v) { return uint8_t(std::clamp(int(std::lround(v)), 0, 255)); };
    for (int y = 0; y < h; ++y) {
        const int sy = std::min(f->height - 1, int((y + 0.5) * f->height / h));
        uint8_t *row = static_cast<uint8_t *>(bm.getAddr(0, y));
        for (int x = 0; x < w; ++x) {
            const int sx = std::min(f->width - 1, int((x + 0.5) * f->width / w));
            uint8_t *px = row + x * 4;
            if (pal) {
                const uint8_t i = f->data[0][ptrdiff_t(sy) * f->linesize[0] + sx];
                const uint32_t argb = reinterpret_cast<const uint32_t *>(f->data[1])[i];
                px[0] = uint8_t(argb >> 16), px[1] = uint8_t(argb >> 8), px[2] = uint8_t(argb);
            } else if (rgb) {
                px[0] = uint8_t(comp(0, sx, sy)), px[1] = uint8_t(comp(1, sx, sy)), px[2] = uint8_t(comp(2, sx, sy));
            } else {
                const int Y = comp(0, sx, sy);
                const double yy = full ? Y / 255.0 : (Y - 16) / 219.0;
                if (gray) {
                    px[0] = px[1] = px[2] = clamp8(yy * 255);
                } else {
                    const double u = full ? (comp(1, sx, sy) - 128) / 255.0 : (comp(1, sx, sy) - 128) / 224.0;
                    const double v = full ? (comp(2, sx, sy) - 128) / 255.0 : (comp(2, sx, sy) - 128) / 224.0;
                    const double r = yy + 2 * (1 - kr) * v;
                    const double b = yy + 2 * (1 - kb) * u;
                    const double g = (yy - kr * r - kb * b) / kg;
                    px[0] = clamp8(r * 255), px[1] = clamp8(g * 255), px[2] = clamp8(b * 255);
                }
            }
            px[3] = 255;
        }
    }
    bm.setImmutable();
    return bm.asImage();
}

class Video {
public:
    ~Video() {
        const Ff &F = ff();
        if (frame_) F.av_frame_free(&frame_);
        if (packet_) F.av_packet_free(&packet_);
        if (codec_) F.avcodec_free_context(&codec_);
        if (fmt_) F.avformat_close_input(&fmt_);
        if (ioCtx_) {
            F.av_freep(&ioCtx_->buffer);
            F.avio_context_free(&ioCtx_);
        }
    }

    bool open(Source *src, const std::string &name, std::string *why) {
        const Ff &F = ff();
        if (!F.why.empty()) {
            *why = F.why;
            return false;
        }
        io_.src = src;
        constexpr int kBuf = 64 * 1024;
        auto *buffer = static_cast<uint8_t *>(F.av_malloc(kBuf));
        ioCtx_ = F.avio_alloc_context(buffer, kBuf, 0, &io_, avRead, nullptr, avSeek);
        fmt_ = F.avformat_alloc_context();
        if (!ioCtx_ || !fmt_) return false;
        fmt_->pb = ioCtx_;
        fmt_->flags |= AVFMT_FLAG_CUSTOM_IO;
        fmt_->probesize = 8 << 20;
        fmt_->max_analyze_duration = 5 * AV_TIME_BASE;
        if (F.avformat_open_input(&fmt_, name.c_str(), nullptr, nullptr) < 0) {
            fmt_ = nullptr;  // freed by the failure
            *why = "not a media file FFmpeg knows";
            return false;
        }
        if (F.avformat_find_stream_info(fmt_, nullptr) < 0) {
            *why = "no stream info";
            return false;
        }
        if (fmt_->duration > 0) durationMs_ = fmt_->duration / 1000;

        for (unsigned i = 0; i < fmt_->nb_streams; ++i) {
            AVStream *st = fmt_->streams[i];
            if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
            if (st->disposition & AV_DISPOSITION_ATTACHED_PIC) {
                if (!cover_ && st->attached_pic.size > 0)
                    cover_ = decodePicture(SkData::MakeWithCopy(st->attached_pic.data, size_t(st->attached_pic.size)), nullptr);
                continue;
            }
            if (stream_ < 0) stream_ = int(i);
        }
        if (stream_ < 0) return true;  // audio (maybe with cover art)

        AVStream *st = fmt_->streams[stream_];
        const AVCodec *codec = F.avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec) {
            stream_ = -1;
            *why = "no decoder for its video";
            return true;
        }
        codec_ = F.avcodec_alloc_context3(codec);
        F.avcodec_parameters_to_context(codec_, st->codecpar);
        codec_->thread_count = 2;
        codec_->skip_frame = AVDISCARD_NONKEY;  // keyframes are all a thumbnail needs
        if (F.avcodec_open2(codec_, codec, nullptr) < 0) {
            stream_ = -1;
            return true;
        }
        packet_ = F.av_packet_alloc();
        frame_ = F.av_frame_alloc();

        // Shown size: sample aspect ratio, then the rotation phones write.
        const AVRational sar = F.av_guess_sample_aspect_ratio(fmt_, st, nullptr);
        shownW_ = st->codecpar->width;
        shownH_ = st->codecpar->height;
        if (sar.num > 0 && sar.den > 0) shownW_ = int(std::lround(double(shownW_) * sar.num / sar.den));
        if (const AVPacketSideData *sd = F.av_packet_side_data_get(st->codecpar->coded_side_data,
                                                                   st->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX)) {
            const double angle = -F.av_display_rotation_get(reinterpret_cast<const int32_t *>(sd->data));
            if (!std::isnan(angle)) rotation_ = ((int(std::lround(angle / 90.0)) * 90) % 360 + 360) % 360;
        }
        if (durationMs_ <= 0 && st->duration > 0) durationMs_ = int64_t(st->duration * av_q2d(st->time_base) * 1000);
        return true;
    }

    bool hasVideo() const { return stream_ >= 0; }
    int64_t durationMs() const { return durationMs_; }
    sk_sp<SkImage> cover() const { return cover_; }
    SkISize shownSize() const { return rotation_ % 180 ? SkISize{shownH_, shownW_} : SkISize{shownW_, shownH_}; }

    // The keyframe at (or before) ms, at most the poster's size; *atMs is where it really is.
    sk_sp<SkImage> frameAt(int64_t ms, int64_t *atMs) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (sk_sp<SkImage> image = grab(ms, atMs)) return image;
            // Some streams mark no keyframes the decoder will show alone: decode everything
            // instead, once and for all.
            if (codec_->skip_frame == AVDISCARD_DEFAULT) break;
            codec_->skip_frame = AVDISCARD_DEFAULT;
        }
        return nullptr;
    }

private:
    sk_sp<SkImage> grab(int64_t ms, int64_t *atMs) {
        const Ff &F = ff();
        AVStream *st = fmt_->streams[stream_];
        const int64_t start = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
        const int64_t ts = F.av_rescale_q(ms, AVRational{1, 1000}, st->time_base) + start;
        if (F.av_seek_frame(fmt_, stream_, ts, AVSEEK_FLAG_BACKWARD) < 0 && ms > 0) return nullptr;
        F.avcodec_flush_buffers(codec_);
        bool draining = false;
        for (int packets = 0; packets < 600;) {
            int r = F.avcodec_receive_frame(codec_, frame_);
            if (r == 0) {
                const int64_t pts = frame_->best_effort_timestamp;
                if (atMs) {
                    const int64_t from = pts == AV_NOPTS_VALUE ? ts : pts - start;
                    *atMs = std::max<int64_t>(0, F.av_rescale_q(from, st->time_base, AVRational{1, 1000}));
                }
                sk_sp<SkImage> image = convert(frame_);
                F.av_frame_unref(frame_);
                return image;
            }
            if (r != AVERROR(EAGAIN) || draining) return nullptr;
            r = F.av_read_frame(fmt_, packet_);
            if (r < 0) {
                draining = true;
                F.avcodec_send_packet(codec_, nullptr);
                continue;
            }
            if (packet_->stream_index == stream_) {
                ++packets;
                F.avcodec_send_packet(codec_, packet_);
            }
            F.av_packet_unref(packet_);
        }
        return nullptr;
    }

    sk_sp<SkImage> convert(const AVFrame *f) {
        if (f->width <= 0 || f->height <= 0) return nullptr;
        // Sampled at twice the poster (in the shown aspect ratio), then smoothed down to it.
        const SkISize shown = fitSize(shownW_ > 0 ? shownW_ : f->width, shownH_ > 0 ? shownH_ : f->height,
                                      kPosterSize, kPosterSize);
        const int w = std::max(2, shown.width()), h = std::max(2, shown.height());
        sk_sp<SkImage> big = frameToImage(f, std::min(f->width, w * 2), std::min(f->height, h * 2));
        if (!big) return nullptr;
        const bool turned = rotation_ % 180;
        SkBitmap bm;
        if (!bm.tryAllocPixels(SkImageInfo::MakeN32(turned ? h : w, turned ? w : h, kOpaque_SkAlphaType))) return nullptr;
        SkCanvas c(bm);
        c.clear(SK_ColorBLACK);
        if (rotation_) {
            c.translate(bm.width() / 2.f, bm.height() / 2.f);
            c.rotate(float(rotation_));
            c.translate(-w / 2.f, -h / 2.f);
        }
        c.drawImageRect(big, SkRect::MakeIWH(w, h), SkSamplingOptions(SkCubicResampler::Mitchell()), nullptr);
        bm.setImmutable();
        return bm.asImage();
    }

    AvIo io_;
    AVIOContext *ioCtx_ = nullptr;
    AVFormatContext *fmt_ = nullptr;
    AVCodecContext *codec_ = nullptr;
    AVPacket *packet_ = nullptr;
    AVFrame *frame_ = nullptr;
    int stream_ = -1;
    int shownW_ = 0, shownH_ = 0, rotation_ = 0;
    int64_t durationMs_ = 0;
    sk_sp<SkImage> cover_;
};

bool mediaRecord(Source *src, const std::string &name, Record *r, std::string *why) {
    Video v;
    if (!v.open(src, name, why)) return false;
    r->durationMs = v.durationMs();
    if (!v.hasVideo()) {
        r->kind = Kind::Audio;
        if (!v.cover()) {
            if (why->empty()) *why = "audio without cover art";
            return false;
        }
        r->srcW = v.cover()->width();
        r->srcH = v.cover()->height();
        setPoster(r, v.cover());
        return !r->poster.empty();
    }
    r->kind = Kind::Video;
    r->srcW = v.shownSize().width();
    r->srcH = v.shownSize().height();
    const int64_t duration = v.durationMs();

    // The storyboard: frames from 5% to 95% of the way through. Too short a video (or one keyframe
    // for all of it) has none, just a poster. Under 30 s 16 frames (4 across), up to 10 min 36 (6),
    // longer 64 (8).
    std::vector<sk_sp<SkImage>> frames;
    std::vector<int64_t> times;
    int targetCols = kStoryCols;
    if (duration >= 2000) {
        int n = kStoryFrames;
        if (duration < 30000) {
            n = 16;
            targetCols = 4;
        } else if (duration >= 600000) {
            n = 64;
            targetCols = 8;
        }
        int64_t last = -1;
        for (int i = 0; i < n; ++i) {
            const int64_t want = int64_t(duration * (0.05 + 0.9 * i / (n - 1)));
            int64_t at = want;
            sk_sp<SkImage> f = v.frameAt(want, &at);
            if (!f || at == last) continue;  // none, or the same keyframe again
            last = at;
            frames.push_back(f);
            times.push_back(at);
        }
    }
    sk_sp<SkImage> poster;
    if (frames.size() >= 3) {
        // The most interesting of the first few (skips black openings).
        double best = -1;
        for (size_t i = 0; i < std::min<size_t>(6, frames.size()); ++i) {
            const double s = interest(frames[i]);
            if (s > best + 4) {
                best = s;
                poster = frames[i];
            }
        }
    } else {
        int64_t at = 0;
        poster = v.frameAt(duration > 0 ? std::min<int64_t>(1000, duration / 3) : 0, &at);
        if (!poster && !frames.empty()) poster = frames.front();
    }
    if (!poster) poster = v.cover();
    if (!poster) {
        *why = "no frame could be decoded";
        return false;
    }
    setPoster(r, poster);

    if (frames.size() >= 3) {
        const SkISize cell = fitSize(frames.front()->width(), frames.front()->height(), kStoryBox, kStoryBox);
        const int count = int(frames.size());
        int cols = targetCols;
        if (count <= 4) cols = count;
        else if (count <= 9 && cols > 3) cols = 3;
        else if (count <= 16 && cols > 4) cols = 4;
        else if (count <= 36 && cols > 6) cols = 6;
        const int rows = (count + cols - 1) / cols;
        SkBitmap sprite;
        if (sprite.tryAllocPixels(SkImageInfo::MakeN32(cell.width() * cols, cell.height() * rows, kOpaque_SkAlphaType))) {
            SkCanvas c(sprite);
            c.clear(SK_ColorBLACK);
            for (int i = 0; i < count; ++i)
                c.drawImageRect(frames[size_t(i)],
                                SkRect::MakeXYWH((i % cols) * cell.width(), (i / cols) * cell.height(), cell.width(), cell.height()),
                                SkSamplingOptions(SkCubicResampler::Mitchell()), nullptr);
            sprite.setImmutable();
            r->story.cols = cols;
            r->story.rows = rows;
            r->story.frameW = cell.width();
            r->story.frameH = cell.height();
            r->story.timesMs = times;
            r->story.image = webp(sprite.asImage(), 75);
            if (r->story.image.empty()) r->story = {};
        }
    }
    return true;
}

// ── One file ──

bool isMedia(const std::string &ext, const std::string &head) {
    if (oneOf(ext, {"mp4", "m4v", "mkv", "webm", "avi", "mov", "qt", "wmv", "asf", "flv", "mpg", "mpeg", "mpe", "ts",
                    "m2ts", "mts", "m2t", "3gp", "3g2", "ogv", "vob", "rm", "rmvb", "divx", "f4v", "mxf", "mp3",
                    "flac", "ogg", "oga", "opus", "m4a", "m4b", "aac", "wav", "wma", "aif", "aiff", "ape", "wv", "mka",
                    "dsf", "dff", "spx", "amr"}))
        return true;
    auto at = [&](size_t off, const char *magic) {
        return head.size() >= off + std::strlen(magic) && head.compare(off, std::strlen(magic), magic) == 0;
    };
    if (at(4, "ftyp")) return !at(8, "heic") && !at(8, "heix") && !at(8, "mif1") && !at(8, "msf1") && !at(8, "avif") && !at(8, "avis");
    return at(0, "\x1A\x45\xDF\xA3") || (at(0, "RIFF") && (at(8, "AVI ") || at(8, "WAVE"))) || at(0, "OggS") ||
           at(0, "ID3") || at(0, "fLaC") || at(0, "FLV") || at(0, "\x30\x26\xB2\x75") || (at(0, "FORM") && at(8, "AIFF")) ||
           at(0, ".RMF") || (head.size() >= 4 && head.compare(0, 4, "\x00\x00\x01\xBA", 4) == 0) ||
           (head.size() > 188 && head[0] == 0x47 && head[188] == 0x47);
}

// Pictures Skia can't read that FFmpeg can
bool isOtherPicture(const std::string &ext, const std::string &head) {
    if (oneOf(ext, {"heic", "heif", "avif", "jxl", "tif", "tiff", "jp2", "j2k", "tga", "psd", "exr", "hdr", "dds", "qoi",
                    "pcx", "sgi", "ppm", "pgm", "pbm", "pnm", "xbm", "xwd", "jpe"}))
        return true;
    return head.size() >= 12 && (head.compare(0, 4, "II*\0", 4) == 0 || head.compare(0, 4, "MM\0*", 4) == 0 ||
                                 (head.compare(4, 4, "ftyp") == 0 &&
                                  (head.compare(8, 4, "heic") == 0 || head.compare(8, 4, "mif1") == 0 ||
                                   head.compare(8, 4, "avif") == 0)));
}

bool makeRecord(Source *src, const std::string &name, Record *r, std::string *why) {
    std::string head(4096, '\0');
    const int64_t n = src->read(0, head.data(), int64_t(head.size()));
    if (n <= 0) {
        *why = "empty or unreadable";
        return false;
    }
    head.resize(size_t(n));
    const std::string ext = extOf(name);

    if (oneOf(ext, {"cr2", "cr3", "nef", "nrw", "arw", "srf", "sr2", "dng", "orf", "rw2", "raf", "pef", "srw", "x3f",
                    "3fr", "erf", "kdc", "mrw", "rwl", "iiq"}))
        return rawRecord(src, r, why);
    if (skiaKnows(head)) {
        if (pictureRecord(src, r, why)) return true;
    }
    if (head.compare(0, 5, "%PDF-") == 0 || (ext == "pdf" && head.find("%PDF-") != std::string::npos))
        return pdfRecord(src, r, why);
    if (ext == "svg" || ext == "svgz" || (head.find("<svg") != std::string::npos && head.find('\0') == std::string::npos))
        return svgRecord(src, ext, r, why);
    if (isMedia(ext, head)) return mediaRecord(src, name, r, why);
    if (isOtherPicture(ext, head)) {
        Record viaAv;
        std::string avWhy;
        if (mediaRecord(src, name, &viaAv, &avWhy) && !viaAv.poster.empty()) {
            viaAv.kind = Kind::Image;
            viaAv.story = {};
            viaAv.durationMs = 0;
            *r = viaAv;
            return true;
        }
        if (why->empty()) *why = avWhy;
    }
    if (why->empty()) *why = "no thumbnail for this kind of file" + (ext.empty() ? std::string() : " (." + ext + ")");
    return false;
}

int serve(int fd) {
    for (;;) {
        Value job;
        if (!receiveFrame(fd, &job)) return 0;  // the client went
        if (job.value("op").toString() != "job") return 1;
        Record r;
        std::string why;
        bool ok = false;
        const std::string path = job.value("path").toString();
        if (!path.empty()) {
            FileSource src(path);
            if (!src.ok()) why = "the file couldn't be opened";
            else ok = makeRecord(&src, path, &r, &why);
        } else {
            RemoteSource src(fd, job.value("size").toInteger());
            ok = makeRecord(&src, job.value("name").toString(), &r, &why);
            if (src.failed()) {
                ok = false;
                why = "the file couldn't be read";
            }
        }
        Value reply = ok ? Value::map({{"op", "done"}, {"rec", r.toCbor(true)}}) : Value::map({{"op", "fail"}, {"why", why}});
        if (job.contains("id")) reply.insert("id", job.value("id"));
        if (!sendFrame(fd, reply)) return 0;
    }
}

bool saveFile(const std::string &path, const std::string &bytes) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const bool ok = writeAll(fd, bytes.data(), bytes.size());
    ::close(fd);
    return ok;
}

int tryOne(const std::string &path, const std::string &outDir) {
    FileSource src(path);
    if (!src.ok()) {
        std::fprintf(stderr, "can't open %s\n", path.c_str());
        return 1;
    }
    Record r;
    std::string why;
    const auto t0 = std::chrono::steady_clock::now();
    if (!makeRecord(&src, path, &r, &why)) {
        std::fprintf(stderr, "no thumbnail: %s\n", why.c_str());
        return 1;
    }
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("kind %d  source %dx%d  duration %lld ms  pages %d  (%lld ms)\n", int(r.kind), r.srcW, r.srcH,
                (long long)r.durationMs, r.pages, ms);
    std::printf("hash %d B  poster %dx%d %d B", int(r.hash.size()), r.posterW, r.posterH, int(r.poster.size()));
    if (r.story.valid()) std::printf("  story %s %d B", r.story.layoutString().c_str(), int(r.story.image.size()));
    std::printf("  record %d B\n", int(vault::cbor::encode(r.toCbor(true)).size()));
    if (!outDir.empty()) {
        ::mkdir(outDir.c_str(), 0755);
        saveFile(outDir + "/poster.webp", r.poster);
        if (!r.story.image.empty()) saveFile(outDir + "/story.webp", r.story.image);
        const thumbhash::Rgba blur = thumbhash::decode(r.hash);
        if (!blur.empty()) {
            const SkImageInfo info = SkImageInfo::Make(blur.w, blur.h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
            SkDynamicMemoryWStream out;
            if (SkPngEncoder::Encode(&out, SkPixmap(info, blur.px.data(), size_t(blur.w) * 4), {})) {
                sk_sp<SkData> d = out.detachAsData();
                saveFile(outDir + "/hash.png", std::string(static_cast<const char *>(d->data()), d->size()));
            }
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char *argv[]) {
    // Background work: out of the way of everything interactive, and a runaway decoder can't take the
    // machine's memory (RLIMIT_DATA, not AS: FFmpeg's threads reserve address space up front).
    ::setpriority(PRIO_PROCESS, 0, 10);
    const rlimit mem{rlim_t(3) << 30, rlim_t(3) << 30};
    ::setrlimit(RLIMIT_DATA, &mem);
    ::signal(SIGPIPE, SIG_IGN);
    if (argc == 3 && std::strcmp(argv[1], "--fd") == 0) return serve(std::atoi(argv[2]));
    if (argc >= 2 && std::strncmp(argv[1], "--", 2) != 0) return tryOne(argv[1], argc >= 3 ? argv[2] : "");
    std::fprintf(stderr, "usage: myshell-thumbnailer --fd N | FILE [OUTDIR]\n");
    return 2;
}
