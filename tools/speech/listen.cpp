#include "listen.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace stillwater::speech {

namespace {
constexpr int kStart = 4;                          // loud frames near each other: somebody speaks
constexpr int kPause = 40;                         // 0.8 s of quiet: they paused
constexpr int kLeast = 10;                         // less than that of voice was a click
constexpr size_t kBefore = Listen::kRate * 3 / 10;
constexpr size_t kLongest = Listen::kRate * 28;    // whisper hears 30 s at once
constexpr double kOver = 3.0, kLeastLoud = 220;
}  // namespace

void Listen::feed(const int16_t *s, size_t n) {
    rest_.insert(rest_.end(), s, s + n);
    size_t at = 0;
    for (; at + kFrame <= rest_.size(); at += kFrame) frame(rest_.data() + at);
    rest_.erase(rest_.begin(), rest_.begin() + long(at));
}

void Listen::frame(const int16_t *s) {
    double sum = 0;
    for (size_t i = 0; i < kFrame; ++i) sum += double(s[i]) * s[i];
    const double level = std::sqrt(sum / double(kFrame));
    const bool loud = level > std::max(kLeastLoud, floor_ * kOver);
    // Down with the room at once, up slowly: a fan that starts is heard as speech for a moment only.
    floor_ = level < floor_ ? floor_ * 0.8 + level * 0.2 : floor_ * (loud ? 1.002 : 1.01);
    if (!speaking_) {
        before_.insert(before_.end(), s, s + kFrame);
        while (before_.size() > kBefore) before_.pop_front();
        loud_ = loud ? loud_ + 1 : std::max(0, loud_ - 1);
        if (loud_ < kStart) return;
        speaking_ = true, quiet_ = 0, voiced_ = loud_;
        now_.assign(before_.begin(), before_.end());
        before_.clear();
        return;
    }
    now_.insert(now_.end(), s, s + kFrame);
    voiced_ += loud;
    quiet_ = loud ? 0 : quiet_ + 1;
    if (quiet_ >= kPause || now_.size() >= kLongest) close();
}

void Listen::close() {
    if (speaking_ && voiced_ >= kLeast) done_.push_back(std::move(now_));
    now_.clear();
    speaking_ = false, loud_ = 0;
}

void Listen::finish() { close(); }

bool Listen::take(std::vector<int16_t> &out) {
    if (done_.empty()) return false;
    out = std::move(done_.front());
    done_.pop_front();
    return true;
}

std::string wav(const std::vector<int16_t> &s) {
    std::string o;
    const auto put = [&](uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) o += char(v >> (8 * i) & 0xff);
    };
    const uint32_t bytes = uint32_t(s.size() * 2);
    o += "RIFF", put(36 + bytes, 4), o += "WAVEfmt ";
    put(16, 4), put(1, 2), put(1, 2), put(Listen::kRate, 4), put(Listen::kRate * 2, 4), put(2, 2), put(16, 2);
    o += "data", put(bytes, 4);
    for (const int16_t v : s) put(uint16_t(v), 2);
    return o;
}

std::string words(const std::string &printed) {
    std::string o;
    char until = 0;
    for (const char c : printed) {
        if (until) {
            if (c == until || c == '\n') until = 0;
            continue;
        }
        if (c == '[' || c == '(' || c == '*') {
            until = c == '[' ? ']' : c == '(' ? ')' : '*';
            continue;
        }
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7f) {
            if (!o.empty() && o.back() != ' ') o += ' ';
        } else if (o.size() < 4000) o += c;
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

}  // namespace stillwater::speech
