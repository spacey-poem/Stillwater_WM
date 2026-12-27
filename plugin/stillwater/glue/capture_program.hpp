// stillwater-capture (crates/capture, Rust): whatever is done with the pixels of windows and the screen is done by it, a
// program of its own started for each thing to do. This is how the interface starts one and speaks to it: a
// socket pair, its end the program's standard input, a line of text a packet, pictures as files in memory beside it
// (crates/capture/src/wire.rs, still.rs: the words). What it says is checked as a stranger's would be: hostile pixels may
// have taken it over.
//
// Its users: glue/screenshot_glue.cpp (a job: one packet each way, Interface::captureJob), glue/scroll_capture_glue.cpp
// (a talk), glue/screencast_glue.cpp (the core starts that one, for the frames).
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <utility>

#ifdef MYSHELL_HAVE_SKIA
#include "include/core/SkImage.h"
#endif

struct ms_capture;

namespace stillwater::iface::capture {

inline constexpr const char *kProgram = "stillwater-capture";
inline constexpr size_t kFiles = 4;  // the most beside a packet

// A descriptor, closed with it.
struct Fd {
    int fd = -1;
    Fd() = default;
    explicit Fd(int f) : fd(f) {}
    Fd(Fd &&o) noexcept : fd(std::exchange(o.fd, -1)) {}
    Fd &operator=(Fd &&o) noexcept {
        if (this != &o) reset(), fd = std::exchange(o.fd, -1);
        return *this;
    }
    ~Fd() { reset(); }
    void reset();
    explicit operator bool() const { return fd >= 0; }
};

// A picture file mapped to be read.
struct Pixels {
    const uint8_t *px = nullptr;
    size_t size = 0;
    ~Pixels();
};

// RGBA (premultiplied), `stride` bytes from row to row: the file it is in, and where it is mapped.
struct Picture {
    std::shared_ptr<Fd> file;
    std::shared_ptr<Pixels> map;
    int w = 0, h = 0;
    size_t stride = 0;
    explicit operator bool() const { return map && w > 0 && h > 0; }
    size_t bytes() const { return size_t(h - 1) * stride + size_t(w) * 4; }
};

// A packet of its.
struct Heard {
    enum What { None, Line, Gone, TooLong } what = None;
    std::string line;
    Fd files[kFiles];
};

// Whether the file can't shrink any more (so no page of it goes away under a read), and its size.
bool sealed(int fd, off_t &size);
// The program's picture in `file` (sealed, or it is none); the mapping of `was` again while it is the same file and long enough.
Picture mapped(std::shared_ptr<Fd> file, long long w, long long h, long long stride, const Picture *was = nullptr);
// The core's: taken over from `cap`, which has no file any more.
Picture mapped(const ms_capture &cap);
// Bytes as a file for the program.
Fd fileOf(const void *data, size_t size);
// What the file has, up to `most` bytes; "" if there is more.
std::string bytesOf(const Fd &file, size_t most);

// Words of the program's for a log or the screen: one line, not too long.
std::string plain(std::string_view s);

// Where a save went: `dir` and the name it says, if it is one it may give (NAME.png or FOLDER/NAME.png, nothing hidden); "" else.
std::string savedIn(const std::string &dir, const Heard &h);

// Starts it; `sock` is our end. "" or why not. With `tools` it finds other programs (tesseract), else its environment is empty.
std::string start(Fd &sock, pid_t &pid, bool tools, const char *program = kProgram);
// False: it is gone, or doesn't read.
bool say(const Fd &sock, const std::string &line, std::initializer_list<int> files = {});
Heard hear(const Fd &sock);

#ifdef MYSHELL_HAVE_SKIA
// The picture as an image, where it lies: the image keeps it.
sk_sp<SkImage> imageOf(const Picture &p);
#endif

}  // namespace stillwater::iface::capture
