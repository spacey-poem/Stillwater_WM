// What the listener's answers teach. A hidden sound plays, the listener says where it was heard (up, middle or
// down; in front, in the head or behind), and the next one is made with other values of the five things people's
// ears and tastes differ in. Which: a Gaussian process over those five (a smooth guess of how good each choice is,
// and how sure that is); good is in front and at the right height, half each.
//
// All of it is kept in a folder: answers.jsonl, a line an answer (tests too), only ever added to; and model.json,
// the best found so far. The model is worked out again from the answers at each start.
#pragma once

#include "engine.hpp"

#include <array>
#include <random>
#include <string>
#include <vector>

namespace audiolab {

constexpr int kDims = 5;
using Point = std::array<double, kDims>;  // each 0..1 of its range

struct Dim {
    const char *name;
    float Settings::*field;
    float min, max;
};
const std::array<Dim, kDims> &dims();
Point pointOf(const Settings &s);
void put(const Point &p, Settings &s);

struct Answer {
    Point at{};
    int truth = 0;   // where it was: 1 up, 0 middle, -1 down
    int height = 0;  // where it was heard
    int front = 0;   // 1 in front, 0 in the head, -1 behind
};

class Learner {
public:
    void add(const Answer &a) { answers_.push_back(a), fitted_ = false; }
    size_t count() const { return answers_.size(); }
    Point next(std::mt19937 &rng);  // what to try: something promising, or something little is known of
    Point best();                   // what to keep
    double guess(const Point &p, double *unsure = nullptr);

private:
    void fit();
    std::vector<Answer> answers_;
    std::vector<Point> at_;
    std::vector<double> chol_, weights_;  // lower triangle, row by row
    bool fitted_ = false;
};

// The folder: $XDG_DATA_HOME/stillwater-audio-lab unless another is given.
class Diary {
public:
    explicit Diary(std::string folder);
    void answer(const std::string &kind, const std::string &model, size_t go, const Answer &a, double seconds, const Settings &s, const std::string &sound, const std::string &ears);
    void note(const std::string &kind, const std::string &json);  // {"kind":..., and what is given}
    void model(const Settings &s, size_t answers, const std::string &ears);
    std::vector<Answer> taught(const std::string &ears) const;
    bool forget();  // the answers so far are set aside under another name
    const std::string &folder() const { return folder_; }
    bool failed = false;

private:
    void line(const std::string &s);
    std::string folder_, session_;
};

}  // namespace audiolab
