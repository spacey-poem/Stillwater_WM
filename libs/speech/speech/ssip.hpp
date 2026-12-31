// Speech Dispatcher's protocol (SSIP): lines ending in CR LF both ways, an answer "NNN-more" ... "NNN last". Only the words of it: the
// socket is speaker.cpp's.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::speech::ssip {

struct Answer {
    int code = 0;                    // 2xx: done, 3xx: a command that couldn't be done, 4xx and 5xx: the client's fault, 7xx: something happened
    std::vector<std::string> lines;  // without the codes
    bool good() const { return code >= 200 && code < 300; }
    bool event() const { return code >= 700; }
};

// The first whole answer at the start of `in`, taken off it. False: not all there yet. Broken lines are dropped.
bool take(std::string &in, Answer &out);

// What SPEAK is followed by: `text` as valid UTF-8 with no control characters, a dot alone on its line told as one that is said, and the
// end. At most `most` bytes of it, cut between words.
std::string body(std::string_view text, size_t most = 8000);

// A name in a command: one line, no quotes. "" if nothing is left.
std::string word(std::string_view s);

}  // namespace stillwater::speech::ssip
