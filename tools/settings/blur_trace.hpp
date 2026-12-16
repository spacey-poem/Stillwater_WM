// Experiments > Blur call trace: the core records every call of its blur
// functions for a few seconds (crates/compositor/src/render/blur_trace.rs);
// asked over myshell-wm.sock, which the plugin forwards to the core:
//   BLUR_TRACE <secs>  -> starts it
//   GET_BLUR_TRACE     -> EVENT:BLUR_TRACE <one line of JSON>
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace settings {

// One function called from one chain of callers for one owner.
struct BlurTraceGroup {
    std::string func, chain, who, outcomes;  // outcomes: "redone 3, held 177"
    int count = 0;
    double totalMs = 0, maxMs = 0;
    long avgArea = 0;  // physical px
    long avgWork = -1; // redrawn physical px per call; -1: not reported
};

// One call, in order.
struct BlurTraceCall {
    double atMs = 0, ms = 0;
    std::string func, chain, who, outcome;
};

struct BlurTrace {
    std::string state = "idle";  // idle | recording | done | unreachable
    double secs = 0, totalMs = 0;
    int frames = 0, calls = 0;
    uint64_t leftMs = 0;
    std::vector<BlurTraceGroup> groups;
    std::vector<BlurTraceCall> first;
};

bool startBlurTrace(double secs);
BlurTrace fetchBlurTrace();
// The JSON after "EVENT:BLUR_TRACE " (exposed for the test).
BlurTrace parseBlurTrace(const std::string &json);

}  // namespace settings
