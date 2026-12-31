// What turns sound into words. Linux has no service for it as it has one for speaking, only engines; this is where one is put in.
// The one here is a program on this computer with whisper.cpp's options (whisper-cli); the sound goes to it as a file in memory, never onto
// the disk nor to the internet. Another kind (a server of the person's own, Vosk) is another class and a line in make().
#pragma once

#include "speech/config.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace stillwater::speech {

class Engine {
public:
    virtual ~Engine() = default;
    // Why it can't be used, "": it can.
    virtual std::string fault() const = 0;
    // What was said in `sound` (16 kHz, one channel); takes as long as it takes. "" with `why` "": nothing.
    virtual std::string hear(const std::vector<int16_t> &sound, std::string &why) = 0;
    static std::unique_ptr<Engine> make(const Config &c);
};

}  // namespace stillwater::speech
