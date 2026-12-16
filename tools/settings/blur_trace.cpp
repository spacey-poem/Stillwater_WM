#include "blur_trace.hpp"

#include "pointer_prefs.hpp"
#include "util/json.hpp"

#include <cstdio>
#include <sys/socket.h>
#include <unistd.h>

namespace settings {

bool startBlurTrace(double secs) {
    const int fd = connectWm();
    if (fd < 0) return false;
    char line[64];
    std::snprintf(line, sizeof line, "BLUR_TRACE %.2f\n", secs);
    const bool ok = sendLine(fd, line);
    ::close(fd);
    return ok;
}

BlurTrace fetchBlurTrace() {
    const int fd = connectWm();
    if (fd < 0) return BlurTrace{.state = "unreachable"};
    static const std::string kTag = "EVENT:BLUR_TRACE ";
    std::string got;
    if (sendLine(fd, "GET_BLUR_TRACE\n")) {
        char buf[16384];
        // Other events may be broadcast first; read until our line is whole.
        for (int i = 0; i < 256; ++i) {
            const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            got.append(buf, size_t(n));
            const size_t at = got.find(kTag);
            if (at != std::string::npos && got.find('\n', at) != std::string::npos) break;
        }
    }
    ::close(fd);
    const size_t at = got.find(kTag);
    if (at == std::string::npos) return BlurTrace{.state = "unreachable"};
    const size_t end = got.find('\n', at);
    return parseBlurTrace(got.substr(at + kTag.size(), end == std::string::npos ? std::string::npos : end - at - kTag.size()));
}

BlurTrace parseBlurTrace(const std::string &text) {
    const stillwater::json::Value v = stillwater::json::parse(text);
    BlurTrace t;
    if (!v.isObject()) return BlurTrace{.state = "unreachable"};
    t.state = v.str("state", "idle");
    t.secs = v.num("secs");
    t.frames = int(v.num("frames"));
    t.calls = int(v.num("calls"));
    t.totalMs = v.num("total_ms");
    t.leftMs = uint64_t(v.num("left_ms"));
    if (const auto *groups = v.get("groups"); groups && groups->isArray()) {
        for (const auto &g : groups->a) {
            BlurTraceGroup out;
            out.func = g.str("func");
            out.chain = g.str("chain");
            out.who = g.str("who");
            out.count = int(g.num("count"));
            out.totalMs = g.num("total_ms");
            out.maxMs = g.num("max_ms");
            out.avgArea = long(g.num("avg_area"));
            out.avgWork = g.get("avg_work") ? long(g.num("avg_work")) : -1;
            if (const auto *os = g.get("outcomes"); os && os->isArray()) {
                for (const auto &o : os->a) {
                    if (!o.isArray() || o.a.size() != 2) continue;
                    if (!out.outcomes.empty()) out.outcomes += ", ";
                    out.outcomes += o.a[0].s + " " + std::to_string(int(o.a[1].n));
                }
            }
            t.groups.push_back(std::move(out));
        }
    }
    if (const auto *first = v.get("first"); first && first->isArray()) {
        for (const auto &c : first->a) {
            t.first.push_back({c.num("at_ms"), c.num("ms"), c.str("func"), c.str("chain"), c.str("who"), c.str("outcome")});
        }
    }
    return t;
}

}  // namespace settings
