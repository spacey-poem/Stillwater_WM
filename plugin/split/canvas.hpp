// The interface's canvases in its own process: a GL context on the core's GPU, and for each canvas a
// few buffers of that GPU's memory the core can draw from (ms_host.canvas_buffer). The plugin paints as
// it does in the core (canvas_paint, its raster thread too): this stands where the core's
// plugin_paint_canvases() and plugin_paint_async() do, and follows them.
//
//   - A paint goes into a buffer the core doesn't read: the damage then is what changed since that
//     buffer was the newest. canvas_show hands it over; canvas_shown gives the one before it back.
//   - One paint for a frame of the core's: the next waits for canvas_shown.
//   - finish() gives a fence for all of it: the relay keeps the COMMIT until the GPU is done.
#ifndef STILLWATER_SPLIT_CANVAS_HPP
#define STILLWATER_SPLIT_CANVAS_HPP

#include "stillwater/plugin.h"

#include <deque>
#include <map>
#include <string>
#include <vector>

struct gbm_device;

namespace split {

class Canvases {
public:
    // `host` is the plugin's: canvas_buffer and canvas_show go out through it.
    bool up(ms_host &host, const ms_module &module, const std::string &node, std::vector<uint64_t> layouts, std::string &why);
    // Fills in what the core would do itself.
    void fill(ms_host &host);

    void shown(ms_handle node, uint32_t shown, uint32_t freed, int fence);
    void gone(ms_handle node);
    // SNAPSHOT nodes' pictures, the core's (ms_host.node_share): made a texture here, kept until the
    // node has another. Takes the fence.
    bool picture(ms_handle node, const ms_shared_texture &t);
    bool picture(ms_handle node, ms_texture &t) const;
    void unpicture(ms_handle node);
    // All that is damaged and may be painted now. True: something is on its way to the core.
    bool paint();
    // A sync_file for what was drawn until now, the caller's; -1: it is done.
    int finish();

private:
    struct Buffer {
        uint32_t id = 0;
        uint32_t texture = 0, fbo = 0;
        void *image = nullptr;
        uint64_t age = 0;     // the generation it holds (0: nothing yet)
        bool out = false;     // the core's: shown, or on its way there
        int fence = -1;       // the core reads it until then
    };
    struct Canvas {
        int32_t w = 0, h = 0;
        bool opaque = false, async = false, compose = false;
        std::vector<Buffer> buffers;
        uint32_t newest = 0;  // shown last (an id)
        bool waits = false;   // for the frame that shows it
        bool painted = false, whole = true, hard = false;
        std::vector<ms_rect> dirty;
        uint64_t generation = 0;
        std::deque<std::pair<uint64_t, std::vector<ms_rect>>> history;
        // A paint of the raster thread's that is out.
        bool flying = false;
        uint32_t flyingId = 0;
        std::vector<ms_rect> flyingRects;
        uint64_t flyingSync = 0;
    };

    int size(ms_handle node, int32_t w, int32_t h, uint32_t flags);
    int damage(ms_handle node, const ms_rect *r);
    int async(ms_handle node, bool on);
    int ready(ms_handle node, uint32_t texture, uint64_t sync);
    bool paintOne(ms_handle node);
    void show(ms_handle node, Canvas &c, Buffer &b, std::vector<ms_rect> rects);
    bool make(ms_handle node, Canvas &c);
    void drop(Buffer &b);
    void clear(Canvas &c);
    void waitFor(int &fence);

    ms_host *host_ = nullptr;
    const ms_module *module_ = nullptr;
    int (*send_size_)(void *, ms_handle, int32_t, int32_t, uint32_t) = nullptr;
    gbm_device *gbm_ = nullptr;
    void *dpy_ = nullptr, *ctx_ = nullptr;
    std::vector<uint64_t> layouts_;
    std::map<ms_handle, Canvas> canvases_;
    struct Picture {
        ms_texture t{};
        void *image = nullptr;
    };
    std::map<ms_handle, Picture> pictures_;
    std::map<uint64_t, void *> workers_;
    uint32_t nextId_ = 1;
    uint64_t nextWorker_ = 1;
    bool sent_ = false;
};

}  // namespace split

#endif
