// myshell-thumbnailer end to end: ThumbHash, then the helper over its socket on made-up files (a BMP
// read by path and through the client's reads, an SVG, a PDF when poppler's tools are there, a video
// when the ffmpeg program is there, junk) and its FILE DIR mode.
#include "cbor.hpp"
#include "format.hpp"
#include "thumbhash.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
using vault::cbor::Value;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static std::string dir;

static void save(const std::string &path, const std::string &bytes) {
    FILE *f = std::fopen(path.c_str(), "wb");
    std::fwrite(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
}

static std::string load(const std::string &path) {
    std::string out;
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

static void le32(std::string &s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s += char(v >> (8 * i));
}

// A 24-bit BMP, w x h, a gradient
static std::string bmp(int w, int h) {
    const int row = (w * 3 + 3) & ~3;
    std::string s = "BM";
    le32(s, uint32_t(54 + row * h));
    le32(s, 0);
    le32(s, 54);
    le32(s, 40);
    le32(s, uint32_t(w));
    le32(s, uint32_t(h));
    s += char(1), s += char(0), s += char(24), s += char(0);
    le32(s, 0);
    le32(s, uint32_t(row * h));
    le32(s, 2835), le32(s, 2835), le32(s, 0), le32(s, 0);
    for (int y = 0; y < h; ++y) {
        std::string r;
        for (int x = 0; x < w; ++x) r += char(x * 255 / w), r += char(y * 255 / h), r += char(128);
        r.resize(size_t(row), '\0');
        s += r;
    }
    return s;
}

static bool sendFrame(int fd, const Value &m) {
    const std::string body = vault::cbor::encode(m);
    const uint32_t n = uint32_t(body.size());
    const char len[4] = {char(n >> 24), char(n >> 16), char(n >> 8), char(n)};
    return ::write(fd, len, 4) == 4 && ::write(fd, body.data(), body.size()) == ssize_t(body.size());
}

static bool readAll(int fd, char *p, size_t n) {
    while (n) {
        const ssize_t r = ::read(fd, p, n);
        if (r <= 0) return false;
        p += r;
        n -= size_t(r);
    }
    return true;
}

static Value receiveFrame(int fd) {
    char len[4];
    if (!readAll(fd, len, 4)) return {};
    const uint32_t n = (uint32_t(uint8_t(len[0])) << 24) | (uint32_t(uint8_t(len[1])) << 16) |
                       (uint32_t(uint8_t(len[2])) << 8) | uint32_t(uint8_t(len[3]));
    std::string body(n, '\0');
    if (!readAll(fd, body.data(), n)) return {};
    return vault::cbor::decode(body);
}

struct Helper {
    int fd = -1;
    pid_t pid = -1;
    Helper() {
        int sv[2];
        ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, sv[1], 3);
        char *argv[] = {const_cast<char *>(THUMBNAILER), const_cast<char *>("--fd"), const_cast<char *>("3"), nullptr};
        posix_spawn(&pid, THUMBNAILER, &fa, nullptr, argv, environ);
        posix_spawn_file_actions_destroy(&fa);
        ::close(sv[1]);
        fd = sv[0];
    }
    ~Helper() {
        ::close(fd);
        int st;
        ::waitpid(pid, &st, 0);
    }
    Value byPath(const std::string &path, int id) {
        sendFrame(fd, Value::map({{"op", "job"}, {"path", path}, {"id", id}}));
        return receiveFrame(fd);
    }
    // The vault's way: the helper asks for the bytes. *reads counts its asks.
    Value byReads(const std::string &name, const std::string &bytes, int *reads = nullptr) {
        sendFrame(fd, Value::map({{"op", "job"}, {"name", name}, {"size", int64_t(bytes.size())}}));
        for (;;) {
            Value m = receiveFrame(fd);
            if (m.value("op").toString() != "read") return m;
            if (reads) ++*reads;
            const int64_t off = m.value("off").toInteger(), len = m.value("len").toInteger();
            const std::string part = off < int64_t(bytes.size()) ? bytes.substr(size_t(off), size_t(len)) : std::string();
            sendFrame(fd, Value::map({{"op", "data"}, {"b", Value::bytes(part)}}));
        }
    }
};

static bool have(const char *program) {
    const std::string cmd = std::string("command -v ") + program + " >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}

static void testHash() {
    thumbhash::Rgba img;
    img.w = 100;
    img.h = 60;
    img.px.resize(100 * 60 * 4);
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 100; ++x) {
            uint8_t *p = img.px.data() + (y * 100 + x) * 4;
            p[0] = uint8_t(200), p[1] = uint8_t(x * 2), p[2] = uint8_t(40), p[3] = 255;
        }
    const std::string h = thumbhash::encode(img);
    CHECK(h.size() >= 5 && h.size() <= 40);
    const thumbhash::Rgba back = thumbhash::decode(h);
    CHECK(back.w == 32 && back.h > 15 && back.h < 22);  // landscape, about 5:3
    if (!back.empty()) {
        // left reddish, right toward orange (green rises)
        const uint8_t *l = back.px.data() + (back.h / 2 * back.w + 1) * 4;
        const uint8_t *r = back.px.data() + (back.h / 2 * back.w + back.w - 2) * 4;
        CHECK(l[0] > 150 && r[1] > l[1] + 60 && l[3] == 255);
    }
    CHECK(thumbhash::decode("abc").empty());
    thumbhash::Rgba big;
    big.w = 101;
    big.h = 10;
    big.px.resize(101 * 10 * 4);
    CHECK(thumbhash::encode(big).empty());  // over the format's limit
}

static void checkPicture(const Value &m, int w, int h, int pw, int ph) {
    CHECK(m.value("op").toString() == "done");
    const Value &rec = m.value("rec");
    const vault::thumb::Record r = vault::thumb::Record::fromCbor(rec);
    CHECK(r.kind == vault::thumb::Kind::Image);
    CHECK(r.srcW == w && r.srcH == h);
    CHECK(r.posterW == pw && r.posterH == ph);
    CHECK(r.poster.compare(0, 4, "RIFF") == 0 && r.poster.compare(8, 4, "WEBP") == 0);
    CHECK(!r.hash.empty());
}

int main() {
    char tmpl[] = "/tmp/thumbnailer-test-XXXXXX";
    dir = ::mkdtemp(tmpl);
    testHash();

    const std::string picture = bmp(640, 400);
    save(dir + "/gradient.bmp", picture);
    save(dir + "/junk.bin", std::string(5000, 'x'));
    save(dir + "/drawing.svg",
         "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='300'><rect width='120' height='300' fill='#3366ff'/>"
         "<circle cx='60' cy='150' r='50' fill='#ffcc00'/></svg>");
    {
        Helper h;
        Value m = h.byPath(dir + "/gradient.bmp", 7);
        CHECK(m.value("id").toInteger() == 7);
        checkPicture(m, 640, 400, 256, 160);

        int reads = 0;
        m = h.byReads("gradient.bmp", picture, &reads);
        checkPicture(m, 640, 400, 256, 160);
        CHECK(reads >= 1);
        CHECK(!m.contains("id"));

        m = h.byPath(dir + "/drawing.svg", 8);
        checkPicture(m, 120, 300, 103, 256);

        m = h.byPath(dir + "/junk.bin", 9);
        CHECK(m.value("op").toString() == "fail" && !m.value("why").toString().empty());
        CHECK(m.value("id").toInteger() == 9);

        m = h.byPath(dir + "/not-there.png", 10);
        CHECK(m.value("op").toString() == "fail");

        if (have("pdftoppm") && have("pdfinfo")) {
            // A two-page A4 PDF (pdftoppm mends the offsets)
            const std::string page = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 5 0 R >>";
            const std::string content = "0 0 1 rg 50 50 200 300 re f";
            std::string pdf = "%PDF-1.4\n1 0 obj << /Type /Catalog /Pages 2 0 R >> endobj\n"
                              "2 0 obj << /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >> endobj\n"
                              "3 0 obj " + page + " endobj\n4 0 obj " + page + " endobj\n"
                              "5 0 obj << /Length " + std::to_string(content.size()) + " >> stream\n" + content +
                              "\nendstream endobj\ntrailer << /Root 1 0 R >>\n%%EOF\n";
            save(dir + "/paper.pdf", pdf);
            for (int remote = 0; remote < 2; ++remote) {
                m = remote ? h.byReads("paper.pdf", pdf) : h.byPath(dir + "/paper.pdf", 11);
                CHECK(m.value("op").toString() == "done");
                const vault::thumb::Record r = vault::thumb::Record::fromCbor(m.value("rec"));
                CHECK(r.kind == vault::thumb::Kind::Pdf);
                CHECK(r.pages == 2);
                CHECK(r.posterH == 256 && r.posterW > 170 && r.posterW < 190);
            }
        } else {
            std::printf("skip: no pdftoppm/pdfinfo\n");
        }

        if (have("ffmpeg")) {
            const std::string video = dir + "/clip.mp4";
            const std::string cmd = "ffmpeg -loglevel error -f lavfi -i testsrc=duration=40:size=320x180:rate=10 -g 20 "
                                    "-pix_fmt yuv420p '" + video + "' >/dev/null 2>&1";
            if (std::system(cmd.c_str()) == 0) {
                for (int remote = 0; remote < 2; ++remote) {
                    m = remote ? h.byReads("clip.mp4", load(video)) : h.byPath(video, 12);
                    CHECK(m.value("op").toString() == "done");
                    const vault::thumb::Record r = vault::thumb::Record::fromCbor(m.value("rec"));
                    CHECK(r.kind == vault::thumb::Kind::Video);
                    CHECK(r.srcW == 320 && r.srcH == 180);
                    CHECK(r.durationMs > 39000 && r.durationMs < 41000);
                    CHECK(r.posterW == 256 && r.posterH == 144);
                    CHECK(r.story.valid() && r.story.timesMs.size() >= 10);
                    CHECK(r.story.frameW == 192 && r.story.frameH == 108);
                    CHECK(r.story.image.compare(0, 4, "RIFF") == 0);
                    for (size_t i = 1; i < r.story.timesMs.size(); ++i) CHECK(r.story.timesMs[i] > r.story.timesMs[i - 1]);
                }
            } else {
                std::printf("skip: ffmpeg couldn't make a clip\n");
            }
        } else {
            std::printf("skip: no ffmpeg program\n");
        }
    }

    // FILE DIR
    const std::string out = dir + "/out";
    const std::string cmd = std::string(THUMBNAILER) + " '" + dir + "/gradient.bmp' '" + out + "' >'" + dir + "/printed' 2>&1";
    CHECK(std::system(cmd.c_str()) == 0);
    CHECK(load(dir + "/printed").find("poster 256x160") != std::string::npos);
    CHECK(load(out + "/poster.webp").compare(0, 4, "RIFF") == 0);
    CHECK(load(out + "/hash.png").compare(1, 3, "PNG") == 0);

    std::system(("rm -rf '" + dir + "'").c_str());
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("thumbnailer: all passed\n");
    return 0;
}
