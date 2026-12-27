// Who paints the interface's canvases, seen from the core's thread:
//   InPlace  on the core's thread, in its GL context (a plugin's canvas_paint)
//   Thread   recorded on the core's thread, drawn by a raster thread with a shared context (the core's async canvases, today)
//   Process  all of it in another process: the core sends the state, gets back a dmabuf it allocated itself and a fence
//   ProcessSafe  the same, but the core takes a picture only once its fence has signalled: a painter that hands over work
//            that takes forever can't hold up the core's GPU queue
#pragma once

#include "content.hpp"

#include <memory>
#include <vector>

namespace splitlab {

enum class Mode { InPlace, Thread, Process, ProcessSafe };
inline constexpr Mode kModes[] = {Mode::InPlace, Mode::Thread, Mode::Process, Mode::ProcessSafe};
const char *modeName(Mode m);
bool modeFrom(const std::string &s, Mode *out);

struct Front {
    GLuint tex = 0;       // what to show (0: nothing yet)
    uint32_t frame = 0;   // the frame it was painted for
};

class Painter {
public:
    static std::unique_ptr<Painter> make(Mode m, const Egl &egl, const stillwater::ui::Theme &theme);
    virtual ~Painter() = default;

    virtual bool canvas(Canvas c, float w, float h, float scale) = 0;
    // Asks for `c` to be painted. Not while one is out (busy()).
    virtual void request(Canvas c, const State &s) = 0;
    bool busy(Canvas c) const { return busy_[c]; }
    bool anyBusy() const { return busy_[0] || busy_[1]; }
    Front front(Canvas c) const { return front_[c]; }
    // What to poll for while a paint is out, and what to call after.
    virtual void waitFds(std::vector<int> &fds) {}
    virtual void drain() {}

    // The painter's side, for the report.
    int64_t paintCpuNs = 0;     // CPU the paints took outside the core's thread
    long paints = 0;
    int restarts = 0;
    virtual long memoryKb() const { return 0; }  // PSS of its process
    virtual void kill() {}

protected:
    bool busy_[kCanvases] = {};
    Front front_[kCanvases];
};

// The painter process (this program run with --painter): its end of the socket is `fd`.
int painterMain(int fd, const std::string &node);

}  // namespace splitlab
