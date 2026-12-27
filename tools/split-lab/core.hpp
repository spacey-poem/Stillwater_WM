// The stand-in compositor: windows moving under a bar and a popout of glass. What it draws costs about what the core's own
// frame does (half-size capture, a gaussian across and down, the glass, the canvas over it), the same for every painter.
#pragma once

#include "content.hpp"
#include "painters.hpp"

#include <vector>

namespace splitlab {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
};

class Core {
public:
    int W = 1920, H = 1080;
    float S = 1;

    bool up(int w, int h, float scale);
    Rect at(Canvas c) const;
    // One frame: the canvases' fronts over their glass.
    void draw(const State &s, const Painter &p, bool popout);
    void toWindow(int w, int h);             // the scene onto the window's framebuffer
    std::vector<uint8_t> read();             // the scene's pixels (waits for the GPU)

private:
    void quad(GLuint prog, GLuint fbo, int w, int h, const Rect &r);
    void glass(const Rect &r, float radius, GLuint content);

    GLuint back_ = 0, copy_ = 0, blur_ = 0, glass_ = 0, vao_ = 0;
    GLuint scene_ = 0, sceneFbo_ = 0;
    GLuint half_[2] = {}, halfFbo_[2] = {};
};

// The next frame's state: a slider and a list on the move, the pointer over the rows.
State stateAt(uint32_t frame, double hz);

// --window: the same thing to look at.
int windowMain(Mode mode, float scale);

}  // namespace splitlab
