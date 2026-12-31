// Finds what was spoken in a microphone's sound, a sentence or so at a time (16 kHz, one channel). Louder than the room: that is all it
// goes by. No sound system here: tests/speech_test.cpp.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace stillwater::speech {

class Listen {
public:
    static constexpr int kRate = 16000;
    void feed(const int16_t *s, size_t n);
    void finish();  // the microphone is off: what was being said is done
    bool take(std::vector<int16_t> &out);
    bool hearing() const { return speaking_; }

private:
    static constexpr size_t kFrame = kRate / 50;  // 20 ms
    void frame(const int16_t *s);
    void close();
    std::vector<int16_t> rest_, now_;
    std::deque<int16_t> before_;  // the start of a word is soft
    std::deque<std::vector<int16_t>> done_;
    double floor_ = 120;  // how loud the room is
    int loud_ = 0, quiet_ = 0, voiced_ = 0;
    bool speaking_ = false;
};

// A .wav file of it.
std::string wav(const std::vector<int16_t> &s);

// What an engine printed, as text to be typed: one line, none of its notes ("[BLANK_AUDIO]", "(music)"), nothing that is a key.
std::string words(const std::string &printed);

}  // namespace stillwater::speech
