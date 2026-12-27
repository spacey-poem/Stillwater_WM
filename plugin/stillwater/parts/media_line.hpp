// How far what plays is, for the bottom bar's one line of it: handed to the bar as "position 0 was at"
// (shell_ui/bar/topbar.hpp's BarMedia), which stays put while the song runs, so the model doesn't change with
// every reading; and the timer that moves the line, a pixel or so at a time.
#ifndef STILLWATER_PARTS_MEDIA_LINE_HPP
#define STILLWATER_PARTS_MEDIA_LINE_HPP

#ifdef MYSHELL_HAVE_SKIA

#include "services/ui_service.hpp"
#include "stillwater/plugin.hpp"
#include "shell_ui/bar/topbar.hpp"

#include <algorithm>
#include <cstdlib>

namespace stillwater::iface {

class MediaLine {
public:
    explicit MediaLine(const Host &host) : host_(host) {}

    void fill(ui::BarMedia &m, const svc::Player &p) {
        m.lengthMs = std::max<int64_t>(0, p.lengthUs / 1000);
        m.rate = p.playing() ? p.rate > 0 ? p.rate : 1 : 0;
        m.atMs = p.positionUs / 1000;
        m.stampMs = int64_t(p.positionStamp) + int64_t(host_.timeMs()) - int64_t(svc::monoMs());  // the bar's own clock
        // A new reading that says what the last one led to expect is no news (players round theirs).
        const bool same = last_.lengthMs == m.lengthMs && last_.rate == m.rate && last_.title == m.title && last_.artist == m.artist;
        if (same && std::llabs(last_.positionAt(m.stampMs) - m.atMs) < 900) m.atMs = last_.atMs, m.stampMs = last_.stampMs;
        last_ = m;
    }

    // `m` is what the bar shows; `seen`: there is a line and it can be seen.
    void sync(const ui::BarMedia &m, bool seen) {
        const uint32_t every = seen && m.shown && m.rate > 0 && m.lengthMs > 0 ? uint32_t(std::clamp<int64_t>(m.lengthMs / 250, 2000, 30000)) : 0;
        if (every == every_) return;
        stop();
        every_ = every;
        if (every) timer_ = host_.timerStart(every, true);
    }
    void stop() {
        if (timer_) host_.timerCancel(timer_);
        timer_ = 0, every_ = 0;
    }
    bool timer(ms_handle t) const { return t && t == timer_; }

private:
    const Host &host_;
    ui::BarMedia last_;
    ms_handle timer_ = 0;
    uint32_t every_ = 0;
};

}  // namespace stillwater::iface

#endif
#endif
