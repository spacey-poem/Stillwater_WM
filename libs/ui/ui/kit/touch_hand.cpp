#include "ui/kit/touch_hand.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace stillwater::ui::kit {
namespace {
constexpr uint64_t kHoldMs = 500;
constexpr double kSlop = 10.0;
constexpr uint64_t kTap2Ms = 300;
constexpr double kPinchPx = 24.0;
constexpr uint64_t kDoubleMs = 400;
constexpr double kDoublePx = 24.0;
constexpr double kGlideTau = 0.325;
constexpr double kGlideFrom = 150.0;
constexpr double kGlideTo = 20.0;
constexpr uint64_t kGlideStepMs = 8;
}  // namespace

double TouchHand::dist(double ax, double ay, double bx, double by) {
    return std::hypot(ax - bx, ay - by);
}

int TouchHand::find(int32_t id) const {
    for (size_t i = 0; i < fingers_.size(); ++i)
        if (fingers_[i].id == id) return int(i);
    return -1;
}

void TouchHand::mid(double &mx, double &my) const {
    mx = my = 0;
    if (fingers_.empty()) return;
    for (const auto &f : fingers_) {
        mx += f.x;
        my += f.y;
    }
    mx /= double(fingers_.size());
    my /= double(fingers_.size());
}

double TouchHand::apart() const {
    if (fingers_.size() < 2) return 1.0;
    return std::max(1.0, dist(fingers_[0].x, fingers_[0].y, fingers_[1].x, fingers_[1].y));
}

void TouchHand::pushTrail(uint64_t nowMs, double x, double y) {
    std::erase_if(trail_, [&](const auto &p) { return nowMs > std::get<0>(p) && nowMs - std::get<0>(p) > 100; });
    trail_.emplace_back(nowMs, x, y);
}

void TouchHand::speed(uint64_t nowMs, double &vx, double &vy) const {
    vx = vy = 0;
    if (trail_.size() < 2) return;
    const auto &[t0, x0, y0] = trail_.front();
    const auto &[t1, x1, y1] = trail_.back();
    if (t1 <= t0 || (nowMs > t1 && nowMs - t1 > 50)) return;
    const double dt = double(t1 - t0) / 1000.0;
    vx = (x1 - x0) / dt;
    vy = (y1 - y0) / dt;
}

void TouchHand::stopGlide(Out &out) {
    if (!gliding_) return;
    gliding_ = false;
    glideVx_ = glideVy_ = 0;
    Action a;
    a.kind = Action::ScrollStop;
    a.x = scrollAtX_;
    a.y = scrollAtY_;
    out.push_back(a);
}

TouchHand::Out TouchHand::down(int32_t id, double x, double y, uint64_t nowMs, uint32_t serial, Grab grab) {
    Out out;
    if (fingers_.empty()) stopGlide(out);
    if (const int old = find(id); old >= 0) fingers_.erase(fingers_.begin() + old);
    fingers_.push_back({id, x, y});
    const size_t n = fingers_.size();
    if (n == 1) {
        firstMs_ = downMs_ = nowMs;
        trail_.clear();
        downX_ = x;
        downY_ = y;
        scrollAtX_ = x;
        scrollAtY_ = y;
        downSerial_ = serial;
        grab_ = grab;
        held_ = false;
        along_ = 0;
        if (hasLastTap_ && nowMs >= lastTapMs_ && nowMs - lastTapMs_ <= kDoubleMs &&
            dist(lastTapX_, lastTapY_, x, y) <= kDoublePx) {
            fromX_ = lastTapX_;
            fromY_ = lastTapY_;
        } else {
            fromX_ = x;
            fromY_ = y;
        }
        hasLastTap_ = false;
        mode_ = Mode::Wait;
        return out;
    }
    if (n == 2 && mode_ == Mode::Wait) {
        held_ = false;
        twoApart_ = apart();
        mid(twoMidX_, twoMidY_);
        scrollAtX_ = twoMidX_;
        scrollAtY_ = twoMidY_;
        mode_ = Mode::Two;
        return out;
    }
    if (n >= 3 && mode_ != Mode::Drag && mode_ != Mode::Ignore) {
        if (mode_ == Mode::Scroll || mode_ == Mode::Scroll2) {
            Action a;
            a.kind = Action::ScrollStop;
            a.x = scrollAtX_;
            a.y = scrollAtY_;
            out.push_back(a);
        } else if (mode_ == Mode::Pinch) {
            Action a;
            a.kind = Action::PinchEnd;
            a.cancelled = true;
            out.push_back(a);
        }
        held_ = false;
        mode_ = Mode::Ignore;
    }
    return out;
}

TouchHand::Out TouchHand::leaveWait(uint64_t nowMs) {
    Out out;
    if (mode_ != Mode::Wait || fingers_.empty()) return out;
    const double x = fingers_[0].x, y = fingers_[0].y;
    const double dx = x - downX_, dy = y - downY_;
    if (std::hypot(dx, dy) <= kSlop) return out;
    const bool titleBar = !held_ && grab_ == Grab::TitleBar;
    const bool drags = held_ || titleBar || grab_ == Grab::Any ||
                       (grab_ == Grab::Sideways && std::abs(dx) > std::abs(dy));
    if (drags) {
        mode_ = Mode::Drag;
        held_ = false;
        Action a;
        a.kind = Action::DragStart;
        a.fromX = fromX_;
        a.fromY = fromY_;
        a.x = x;
        a.y = y;
        a.serial = downSerial_;
        a.titleBar = titleBar;
        out.push_back(a);
        return out;
    }
    along_ = std::abs(dy) > 2.0 * std::abs(dx) ? 1 : (std::abs(dx) > 2.0 * std::abs(dy) ? 2 : 0);
    mode_ = Mode::Scroll;
    pushTrail(nowMs, x, y);
    Action a;
    a.kind = Action::Scroll;
    a.x = scrollAtX_;
    a.y = scrollAtY_;
    a.dx = along_ == 1 ? 0.0 : -dx;
    a.dy = along_ == 2 ? 0.0 : -dy;
    out.push_back(a);
    return out;
}

TouchHand::Out TouchHand::motion(int32_t id, double x, double y, uint64_t nowMs) {
    Out out;
    const int i = find(id);
    if (i < 0) return out;
    const double wx = fingers_[i].x, wy = fingers_[i].y;
    fingers_[i].x = x;
    fingers_[i].y = y;
    const double dx = x - wx, dy = y - wy;
    const double n = double(fingers_.size());
    const bool first = i == 0;
    switch (mode_) {
    case Mode::Wait:
        if (first) return leaveWait(nowMs);
        break;
    case Mode::Scroll:
        if (first) {
            pushTrail(nowMs, x, y);
            Action a;
            a.kind = Action::Scroll;
            a.x = scrollAtX_;
            a.y = scrollAtY_;
            a.dx = along_ == 1 ? 0.0 : -dx;
            a.dy = along_ == 2 ? 0.0 : -dy;
            out.push_back(a);
        }
        break;
    case Mode::Drag:
        if (first) {
            Action a;
            a.kind = Action::DragMove;
            a.x = x;
            a.y = y;
            out.push_back(a);
        }
        break;
    case Mode::Two: {
        const double nowApart = apart();
        double mx = 0, my = 0;
        mid(mx, my);
        if (std::abs(nowApart - twoApart_) > kPinchPx) {
            pinchApart_ = twoApart_;
            mode_ = Mode::Pinch;
            Action b;
            b.kind = Action::PinchBegin;
            b.x = mx;
            b.y = my;
            out.push_back(b);
            Action u;
            u.kind = Action::PinchUpdate;
            u.x = mx;
            u.y = my;
            u.scale = nowApart / pinchApart_;
            out.push_back(u);
        } else if (dist(mx, my, twoMidX_, twoMidY_) > kSlop) {
            mode_ = Mode::Scroll2;
            pushTrail(nowMs, twoMidX_, twoMidY_);
            pushTrail(nowMs, mx, my);
            Action a;
            a.kind = Action::Scroll;
            a.x = scrollAtX_;
            a.y = scrollAtY_;
            a.dx = -(mx - twoMidX_);
            a.dy = -(my - twoMidY_);
            out.push_back(a);
        }
        break;
    }
    case Mode::Scroll2: {
        double mx = 0, my = 0;
        mid(mx, my);
        pushTrail(nowMs, mx, my);
        Action a;
        a.kind = Action::Scroll;
        a.x = scrollAtX_;
        a.y = scrollAtY_;
        a.dx = -dx / n;
        a.dy = -dy / n;
        out.push_back(a);
        break;
    }
    case Mode::Pinch: {
        double mx = 0, my = 0;
        mid(mx, my);
        Action u;
        u.kind = Action::PinchUpdate;
        u.x = mx;
        u.y = my;
        u.dx = dx / n;
        u.dy = dy / n;
        u.scale = apart() / pinchApart_;
        out.push_back(u);
        break;
    }
    case Mode::Rest:
    case Mode::Ignore:
        break;
    }
    return out;
}

TouchHand::Out TouchHand::up(int32_t id, uint64_t nowMs) {
    Out out;
    const int i = find(id);
    if (i < 0) return out;
    const double lx = fingers_[i].x, ly = fingers_[i].y;
    fingers_.erase(fingers_.begin() + i);
    bool rest = false;
    switch (mode_) {
    case Mode::Wait: {
        Action a;
        a.x = fromX_;
        a.y = fromY_;
        a.serial = downSerial_;
        if (held_) {
            a.kind = Action::RightClick;
        } else {
            hasLastTap_ = true;
            lastTapMs_ = nowMs;
            lastTapX_ = fromX_;
            lastTapY_ = fromY_;
            a.kind = Action::Tap;
        }
        held_ = false;
        out.push_back(a);
        rest = true;
        break;
    }
    case Mode::Scroll:
        if (i == 0) {
            double vx = 0, vy = 0;
            speed(nowMs, vx, vy);
            if (along_ == 1) vx = 0;
            else if (along_ == 2) vy = 0;
            if (std::hypot(vx, vy) > kGlideFrom) {
                gliding_ = true;
                glideVx_ = vx;
                glideVy_ = vy;
                glideLastMs_ = nowMs;
            } else {
                Action a;
                a.kind = Action::ScrollStop;
                a.x = scrollAtX_;
                a.y = scrollAtY_;
                out.push_back(a);
            }
            rest = true;
        }
        break;
    case Mode::Scroll2: {
        double vx = 0, vy = 0;
        speed(nowMs, vx, vy);
        if (std::hypot(vx, vy) > kGlideFrom) {
            gliding_ = true;
            glideVx_ = vx;
            glideVy_ = vy;
            glideLastMs_ = nowMs;
        } else {
            Action a;
            a.kind = Action::ScrollStop;
            a.x = scrollAtX_;
            a.y = scrollAtY_;
            out.push_back(a);
        }
        rest = true;
        break;
    }
    case Mode::Drag:
        if (i == 0) {
            Action a;
            a.kind = Action::DragEnd;
            a.x = lx;
            a.y = ly;
            out.push_back(a);
            rest = true;
        }
        break;
    case Mode::Two:
        if (nowMs >= firstMs_ && nowMs - firstMs_ <= kTap2Ms) {
            Action a;
            a.kind = Action::RightClick;
            a.x = fromX_;
            a.y = fromY_;
            a.serial = downSerial_;
            out.push_back(a);
        }
        rest = true;
        break;
    case Mode::Pinch: {
        Action a;
        a.kind = Action::PinchEnd;
        out.push_back(a);
        rest = true;
        break;
    }
    case Mode::Rest:
    case Mode::Ignore:
        break;
    }
    if (rest) mode_ = fingers_.empty() ? Mode::Rest : Mode::Ignore;
    else if (fingers_.empty()) mode_ = Mode::Rest;
    return out;
}

TouchHand::Out TouchHand::cancel() {
    Out out;
    fingers_.clear();
    trail_.clear();
    hasLastTap_ = false;
    held_ = false;
    const Mode was = mode_;
    mode_ = Mode::Rest;
    if (was == Mode::Drag) {
        Action a;
        a.kind = Action::DragEnd;
        a.cancelled = true;
        out.push_back(a);
    } else if (was == Mode::Scroll || was == Mode::Scroll2) {
        Action a;
        a.kind = Action::ScrollStop;
        a.x = scrollAtX_;
        a.y = scrollAtY_;
        out.push_back(a);
    } else if (was == Mode::Pinch) {
        Action a;
        a.kind = Action::PinchEnd;
        a.cancelled = true;
        out.push_back(a);
    }
    stopGlide(out);
    return out;
}

TouchHand::Out TouchHand::tick(uint64_t nowMs) {
    Out out;
    if (mode_ == Mode::Wait && !held_ && nowMs >= downMs_ + kHoldMs) {
        held_ = true;
    }
    if (gliding_ && nowMs >= glideLastMs_ + kGlideStepMs) {
        const double dt = std::min(0.05, double(nowMs - glideLastMs_) / 1000.0);
        glideLastMs_ = nowMs;
        Action a;
        a.kind = Action::Scroll;
        a.x = scrollAtX_;
        a.y = scrollAtY_;
        a.dx = -glideVx_ * dt;
        a.dy = -glideVy_ * dt;
        out.push_back(a);
        const double k = std::exp(-dt / kGlideTau);
        glideVx_ *= k;
        glideVy_ *= k;
        if (std::hypot(glideVx_, glideVy_) < kGlideTo) stopGlide(out);
    }
    return out;
}

uint64_t TouchHand::nextMs() const {
    if (gliding_) return glideLastMs_ + kGlideStepMs;
    if (mode_ == Mode::Wait && !held_) return downMs_ + kHoldMs;
    return 0;
}

}  // namespace stillwater::ui::kit
