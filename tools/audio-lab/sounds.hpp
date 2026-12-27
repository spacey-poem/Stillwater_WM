// What the lab plays: loops of 48 kHz stereo, made here or read from a file by ffmpeg.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace audiolab {

using Loop = std::shared_ptr<const std::vector<float>>;
Loop noiseBursts();  // every frequency at once: the easiest to place, up and down too
Loop plucks();       // a tune in stereo: bass in the middle, shaker left, strings right
Loop leftRight();    // a wooden knock left, a bell right, then a drum in both
Loop dullVoice();    // nothing over 1 kHz: height can hardly be heard in it
Loop fromFile(const std::string &path, std::string &error);  // the first ten minutes
bool writeWav(const std::string &path, const std::vector<float> &stereo);

}  // namespace audiolab
