#include "sounds.hpp"
#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <random>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace audiolab {
namespace {
constexpr double kTau = 6.283185307179586;
}

Loop noiseBursts() {
    auto out = std::make_shared<std::vector<float>>(size_t(kRate * 2 * 1.6), 0.f);
    std::mt19937 rng(7);
    std::normal_distribution<float> n(0, 0.16f);
    for (int b = 0; b < 4; ++b) {
        const int at = int(kRate * 0.4) * b, len = int(kRate * 0.16);
        for (int i = 0; i < len; ++i) {
            const float t = float(i) / float(len), e = std::min(1.f, t * 20) * std::pow(1 - t, 1.5f);
            const float v = n(rng) * e;
            (*out)[size_t(at + i) * 2] = (*out)[size_t(at + i) * 2 + 1] = v;
        }
    }
    return out;
}

Loop plucks() {
    static const int notes[] = {0, 7, 12, 16, 14, 12, 7, 4, -3, 4, 9, 12, 16, 12, 9, 4, -7, 0, 5, 9, 12, 9, 5, 0, -5, 2, 7, 11, 14, 11, 7, 2};
    const int step = kRate / 5, count = int(std::size(notes)), length = step * count;
    auto out = std::make_shared<std::vector<float>>(size_t(length) * 2, 0.f);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> u(-1, 1);
    for (int k = 0; k < count; ++k) {
        const double hz = 220 * std::pow(2.0, notes[k] / 12.0);
        std::vector<float> s(size_t(kRate / hz));
        for (float &v : s) v = u(rng);
        const float pan = 0.8f + 0.2f * float(std::sin(k * 1.7));
        size_t p = 0;
        for (int i = 0; i < int(kRate * 1.2); ++i) {  // a string: a delay that loses its treble as it goes round
            const float v = s[p], next = s[(p + 1) % s.size()];
            s[p] = 0.997f * (0.72f * v + 0.28f * next);
            p = (p + 1) % s.size();
            const float a = 0.3f * v * std::min(1.f, float(i) / 40) * std::min(1.f, float(int(kRate * 1.2) - i) / 4000);
            const size_t at = size_t((k * step + i) % length) * 2;
            (*out)[at] += a * (1 - pan), (*out)[at + 1] += a * pan;
        }
    }
    std::normal_distribution<float> hiss(0, 0.06f);
    static const int bass[] = {-24, -27, -31, -29};
    float old = 0;
    for (int i = 0; i < length; ++i) {
        const int k = i / step, in = i % step;
        const float n = hiss(rng), shake = (n - std::exchange(old, n)) * std::exp(-float(in) / 1500) * std::min(1.f, float(in) / 60);
        const int note = i % (step * 4);
        const double hz = 220 * std::pow(2.0, bass[k / 8] / 12.0);
        const float env = std::exp(-float(note) / 22000) * std::min(1.f, float(note) / 200) * std::min(1.f, float(step * 4 - note) / 1500);
        const float low = 0.2f * env * float(std::sin(kTau * hz * note / kRate) + 0.5 * std::sin(2 * kTau * hz * note / kRate) + 0.2 * std::sin(3 * kTau * hz * note / kRate));
        (*out)[size_t(i) * 2] += shake + low, (*out)[size_t(i) * 2 + 1] += low;
    }
    return out;
}

Loop leftRight() {
    auto out = std::make_shared<std::vector<float>>(size_t(kRate * 2 * 2.4), 0.f);
    auto hit = [&](double at, double hz, double fade, float left, float right, double bend) {
        const int from = int(at * kRate);
        double phase = 0;
        for (int i = 0; i < int(kRate * 0.55); ++i) {
            const double t = double(i) / kRate;
            phase += hz * (1 + bend * std::exp(-t * 40)) / kRate;
            const float v = 0.4f * float((std::sin(kTau * phase) + 0.4 * std::sin(kTau * phase * 2.76) + 0.2 * std::sin(kTau * phase * 5.4)) * std::exp(-t / fade)) * std::min(1.f, float(i) / 40) * std::min(1.f, float(int(kRate * 0.55) - i) / 2000);
            (*out)[size_t(from + i) * 2] += v * left, (*out)[size_t(from + i) * 2 + 1] += v * right;
        }
    };
    hit(0, 620, 0.035, 1, 0, 0), hit(0.25, 620, 0.035, 1, 0, 0);
    hit(0.8, 1180, 0.18, 0, 0.8f, 0), hit(1.05, 1180, 0.18, 0, 0.8f, 0);
    hit(1.6, 85, 0.12, 0.8f, 0.8f, 1.2), hit(1.85, 85, 0.12, 0.8f, 0.8f, 1.2);
    return out;
}

Loop dullVoice() {
    const int length = kRate * 4;
    auto out = std::make_shared<std::vector<float>>(size_t(length) * 2, 0.f);
    double phase = 0;
    float a = 0, b = 0, c = 0;
    for (int i = 0; i < length; ++i) {
        const double t = double(i) / kRate, word = std::fmod(t, 1.0) / 0.8, syllable = word < 1 ? std::pow(std::fabs(std::sin(word * kTau * 1.5)), 0.6) * std::sin(word * kTau / 2) : 0;
        phase += (105 + 18 * std::sin(t * kTau * 0.5) + 8 * std::sin(t * kTau * 1.5)) / kRate;
        const float saw = float(2 * (phase - std::floor(phase)) - 1), k = 1 - std::exp(-float(kTau) * (450 + 250 * float(std::sin(t * kTau * 0.75))) / kRate);
        a += (saw - a) * k, b += (a - b) * k, c += (b - c) * k;
        (*out)[size_t(i) * 2] = (*out)[size_t(i) * 2 + 1] = 0.7f * c * float(syllable);
    }
    return out;
}

Loop fromFile(const std::string &path, std::string &error) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC)) return error = "no pipe", nullptr;
    const std::string input = "file:" + path;  // a name is never an option or an address
    const pid_t pid = fork();
    if (pid == 0) {
        dup2(fd[1], 1);
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-v", "error", "-i", input.c_str(), "-vn", "-t", "600", "-ac", "2", "-ar", "48000", "-f", "f32le", "-", nullptr);
        _exit(127);
    }
    close(fd[1]);
    auto out = std::make_shared<std::vector<float>>();
    std::vector<float> part(1 << 16);
    size_t held = 0;
    for (ssize_t n; pid > 0 && (n = read(fd[0], reinterpret_cast<char *>(part.data()) + held, part.size() * 4 - held)) > 0;) {
        held += size_t(n);
        const size_t whole = held / 4;
        out->insert(out->end(), part.begin(), part.begin() + long(whole));
        std::copy_n(reinterpret_cast<char *>(part.data()) + whole * 4, held - whole * 4, reinterpret_cast<char *>(part.data()));
        held -= whole * 4;
    }
    close(fd[0]);
    int status = 1;
    if (pid > 0) waitpid(pid, &status, 0);
    if (status || out->size() < 2) return error = "ffmpeg can't read " + path, nullptr;
    out->resize(out->size() / 2 * 2);
    return out;
}

bool writeWav(const std::string &path, const std::vector<float> &s) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint32_t bytes = uint32_t(s.size() * 2);
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fputs("RIFF", f), u32(36 + bytes), std::fputs("WAVEfmt ", f), u32(16), u16(1), u16(2), u32(kRate), u32(kRate * 4), u16(4), u16(16), std::fputs("data", f), u32(bytes);
    for (float v : s) u16(uint16_t(int16_t(std::lround(std::clamp(v, -1.f, 1.f) * 32767))));
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok;
}

}  // namespace audiolab
