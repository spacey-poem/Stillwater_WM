#include "learn.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace audiolab {

const std::array<Dim, kDims> &dims() {
    static const std::array<Dim, kDims> d = {{{"earSize", &Settings::earSize, 0.8f, 1.25f},
                                              {"forward", &Settings::forwardAmount, 0, 2},
                                              {"room", &Settings::roomAmount, 0.1f, 1},
                                              {"toneDb", &Settings::toneDb, 0, 12},
                                              {"taller", &Settings::taller, 0, 3.5f}}};
    return d;
}
Point pointOf(const Settings &s) {
    Point p;
    for (size_t i = 0; i < kDims; ++i) p[i] = std::clamp(double((s.*dims()[i].field - dims()[i].min) / (dims()[i].max - dims()[i].min)), 0.0, 1.0);
    return p;
}
void put(const Point &p, Settings &s) {
    for (size_t i = 0; i < kDims; ++i) s.*dims()[i].field = float(dims()[i].min + p[i] * (dims()[i].max - dims()[i].min));
}

namespace {

// How alike two choices are expected to turn out: by how near they are in all five, and a little by each alone.
// These numbers, and next()'s and best()'s, are the best of a dozen tried on made-up listeners (check.cpp's kind).
double alike(const Point &a, const Point &b) {
    double sum = 0.5, all = 0;
    for (size_t i = 0; i < kDims; ++i) {
        const double d = (a[i] - b[i]) / 0.6, e = d * d / 2;
        sum += 0.05 * std::exp(-e), all += e;
    }
    return sum + 0.5 * std::exp(-all);
}
constexpr double kNoise = 0.6;  // the same sound is heard elsewhere the next time

double worth(const Answer &a) {
    const double height = a.truth ? double(a.truth * a.height) : (a.height ? -0.3 : 0.6);  // "middle" for everything earns nothing
    return (a.front + height) / 2;
}

}  // namespace

void Learner::fit() {
    if (fitted_) return;
    fitted_ = true;
    const size_t from = answers_.size() > 400 ? answers_.size() - 400 : 0, n = answers_.size() - from;
    at_.clear(), chol_.assign(n * n, 0), weights_.assign(n, 0);
    for (size_t i = 0; i < n; ++i) at_.push_back(answers_[from + i].at), weights_[i] = worth(answers_[from + i]);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j <= i; ++j) {
            double v = alike(at_[i], at_[j]) + (i == j ? kNoise : 0);
            for (size_t k = 0; k < j; ++k) v -= chol_[i * n + k] * chol_[j * n + k];
            chol_[i * n + j] = i == j ? std::sqrt(v) : v / chol_[j * n + j];
        }
    for (size_t i = 0; i < n; ++i) {
        for (size_t k = 0; k < i; ++k) weights_[i] -= chol_[i * n + k] * weights_[k];
        weights_[i] /= chol_[i * n + i];
    }
    for (size_t i = n; i-- > 0;) {
        for (size_t k = i + 1; k < n; ++k) weights_[i] -= chol_[k * n + i] * weights_[k];
        weights_[i] /= chol_[i * n + i];
    }
}

double Learner::guess(const Point &p, double *unsure) {
    fit();
    const size_t n = at_.size();
    std::vector<double> k(n);
    double mean = 0;
    for (size_t i = 0; i < n; ++i) k[i] = alike(p, at_[i]), mean += k[i] * weights_[i];
    if (unsure) {
        double left = alike(p, p);
        for (size_t i = 0; i < n; ++i) {
            for (size_t j = 0; j < i; ++j) k[i] -= chol_[i * n + j] * k[j];
            k[i] /= chol_[i * n + i], left -= k[i] * k[i];
        }
        *unsure = std::sqrt(std::max(0.0, left));
    }
    return mean;
}

Point Learner::next(std::mt19937 &rng) {
    const Point start = pointOf(Settings{});
    if (answers_.empty()) return start;
    std::uniform_real_distribution<double> u(0, 1);
    std::normal_distribution<double> n(0, 0.12);
    // Every third is what is thought best, to be sure of it; the others look for better.
    const Point kept = best();
    if (answers_.size() % 3 == 0) return kept;
    Point top = kept;
    double most = -1e9;
    for (int i = 0; i < 300; ++i) {
        Point p;
        for (size_t d = 0; d < kDims; ++d) p[d] = i % 2 ? u(rng) : std::clamp(kept[d] + n(rng), 0.0, 1.0);
        double unsure;
        const double v = guess(p, &unsure) + 1.1 * unsure;
        if (v > most) most = v, top = p;
    }
    return top;
}

Point Learner::best() {
    // Not the highest guess alone: what little is known of has to look better by more.
    auto value = [this](const Point &p) {
        double unsure;
        const double g = guess(p, &unsure);
        return g - unsure;
    };
    Point top = pointOf(Settings{});
    if (answers_.empty()) return top;
    double most = value(top);
    std::mt19937 rng(1);
    std::uniform_real_distribution<double> u(0, 1);
    for (int i = 0; i < 300; ++i) {
        Point p;
        for (double &v : p) v = u(rng);
        if (const double v = value(p); v > most) most = v, top = p;
    }
    for (double step = 0.15; step > 0.01; step /= 2)
        for (size_t d = 0; d < kDims; ++d)
            for (double by : {-step, step}) {
                Point p = top;
                p[d] = std::clamp(p[d] + by, 0.0, 1.0);
                if (const double v = value(p); v > most) most = v, top = p;
            }
    return top;
}

namespace {
std::string stamp(const char *format) {
    char s[40];
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    std::strftime(s, sizeof s, format, &tm);
    return s;
}
std::string inQuotes(const std::string &s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        o += static_cast<unsigned char>(c) < 32 ? ' ' : c;
    }
    return o + "\"";
}
std::string number(double v) {
    char s[32];
    std::snprintf(s, sizeof s, "%.4g", v);
    return s;
}
std::string settingsJson(const Settings &s) {
    std::string o = "{";
    auto flag = [&](const char *n, bool v) { o += std::string("\"") + n + "\":" + (v ? "true," : "false,"); };
    auto num = [&](const char *n, double v) { o += std::string("\"") + n + "\":" + number(v) + ","; };
    flag("hrtf", s.hrtf), flag("flat", s.flat), flag("forward", s.forward), flag("tone", s.tone), flag("distance", s.distance), flag("room", s.room);
    num("distanceCm", s.distanceCm), num("widthCm", s.widthCm), num("wider", s.wider), num("window", s.window), num("stereo", s.stereo), num("volume", s.volume);
    for (const Dim &d : dims()) num((std::string(d.name) + (d.field == &Settings::forwardAmount || d.field == &Settings::roomAmount ? "Amount" : "")).c_str(), s.*d.field);
    o.back() = '}';
    return o;
}
}  // namespace

Diary::Diary(std::string folder) : folder_(std::move(folder)), session_(stamp("%Y%m%d-%H%M%S")) {
    if (folder_.empty()) {
        const char *data = std::getenv("XDG_DATA_HOME"), *home = std::getenv("HOME");
        folder_ = (data && *data == '/' ? std::string(data) : std::string(home ? home : ".") + "/.local/share") + "/stillwater-audio-lab";
    }
    std::error_code e;
    std::filesystem::create_directories(folder_, e);
}

void Diary::line(const std::string &s) {
    std::ofstream f(folder_ + "/answers.jsonl", std::ios::app);
    f << s << '\n';
    f.close();
    if (!f && !failed) failed = true, std::fprintf(stderr, "can't write to %s\n", folder_.c_str());
}

void Diary::note(const std::string &kind, const std::string &json) {
    line("{\"kind\":" + inQuotes(kind) + ",\"time\":" + inQuotes(stamp("%Y-%m-%dT%H:%M:%S")) + ",\"session\":" + inQuotes(session_) + (json.empty() ? "" : "," + json) + "}");
}

void Diary::answer(const std::string &kind, const std::string &model, size_t go, const Answer &a, double seconds, const Settings &s, const std::string &sound, const std::string &ears) {
    std::string at;
    for (double v : a.at) at += (at.empty() ? "" : ",") + number(v);
    note(kind, "\"ears\":" + inQuotes(ears) + ",\"at\":[" + at + "],\"truth\":" + std::to_string(a.truth) + ",\"height\":" + std::to_string(a.height) + ",\"front\":" + std::to_string(a.front) +
                   ",\"model\":" + inQuotes(model) + ",\"go\":" + std::to_string(go) + ",\"seconds\":" + number(seconds) + ",\"sound\":" + inQuotes(sound) + ",\"settings\":" + settingsJson(s));
}

void Diary::model(const Settings &s, size_t answers, const std::string &ears) {
    const std::string path = folder_ + "/model.json";
    {
        std::ofstream f(path + ".new");
        f << "{\"time\":" << inQuotes(stamp("%Y-%m-%dT%H:%M:%S")) << ",\"answers\":" << answers << ",\"ears\":" << inQuotes(ears) << ",\"settings\":" << settingsJson(s) << "}\n";
    }
    std::error_code e;
    std::filesystem::rename(path + ".new", path, e);
}

std::vector<Answer> Diary::taught(const std::string &ears) const {
    std::vector<Answer> out;
    std::ifstream f(folder_ + "/answers.jsonl");
    const std::string whose = "\"ears\":" + inQuotes(ears) + ",\"at\":[";
    for (std::string l; std::getline(f, l);) {
        if (l.rfind("{\"kind\":\"teach\"", 0) != 0) continue;
        const size_t at = l.find(whose);
        Answer a;
        if (at == std::string::npos || std::sscanf(l.c_str() + at + whose.size(), "%lf,%lf,%lf,%lf,%lf],\"truth\":%d,\"height\":%d,\"front\":%d", &a.at[0], &a.at[1], &a.at[2], &a.at[3], &a.at[4], &a.truth, &a.height, &a.front) != 8) continue;
        bool fine = std::abs(a.truth) <= 1 && std::abs(a.height) <= 1 && std::abs(a.front) <= 1;
        for (double v : a.at) fine &= v >= 0 && v <= 1;
        if (fine) out.push_back(a);
    }
    return out;
}

bool Diary::forget() {
    std::error_code e;
    std::filesystem::rename(folder_ + "/answers.jsonl", folder_ + "/answers-until-" + stamp("%Y%m%d-%H%M%S") + ".jsonl", e);
    if (e) return false;
    std::filesystem::remove(folder_ + "/model.json", e);
    return true;
}

}  // namespace audiolab
