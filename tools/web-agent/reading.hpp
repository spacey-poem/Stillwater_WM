// What the agent has read of one page, also what is scrolled out of view: each thing where it is on the page, by the name the interface gave it.
// So a scroll adds to what was read instead of replacing it, words can be looked for, and the way back to a place is a number of px. No interface
// here, no model: tested by web_agent_reading_test.
#pragma once

#include "util/json.hpp"

#include <map>
#include <string>
#include <vector>

namespace reading {

std::string lower(std::string s);
// Letters and digits only: OCR and the model put the rest differently.
std::string bare(const std::string &s);

// How well `text` has the words of `wanted`, 0 to 100: as they stand; each of them; each with a letter that OCR took for another.
int fits(const std::string &wanted, const std::string &text);

struct Line {
    std::string id, kind, text, looks;  // id: the interface's, another one when it comes into view again
    std::string name;                   // the first one it had: what the model calls it
    double x = 0, y = 0, w = 0, h = 0;  // on the page: 0 is the window's top as the page was first seen. Of what stays (a header): the window's
    double sure = 100;
    bool stays = false, inView = true;
    std::string words() const { return text.empty() ? looks : text; }
};

class Page {
public:
    enum Edge { Unknown, More, End };

    // An answer of the interface's: what the window shows now. `asked`: the px it was to scroll (0: it wasn't).
    void take(const stillwater::json::Value &page, double asked = 0);

    const std::vector<Line> &lines() const { return lines_; }  // top to bottom
    const Line *find(const std::string &name) const;
    // The best place with these words (one line, or it and the next one below it) between two y of the page, the highest of those as good; nothing: null.
    // `how`: how sure, 0 to 100. Under kSure it may be something else.
    const Line *has(const std::string &wanted, double from = -1e9, double to = 1e9, int *how = nullptr) const;
    static constexpr int kSure = 60;
    bool large(const Line &l) const;  // a headline, next to the rest

    Edge below() const;
    Edge above() const;
    double at() const { return at_; }          // how far the window's top is below where it began
    double highest() const { return least_; }  // ... and how far up and down it was
    double lowest() const { return most_; }
    double height() const { return high_; }    // the window's
    double paneTop() const { return top_; }    // what scrolls, in the window: all of it until a scroll showed what stays
    double pane() const { return bottom_ > top_ ? bottom_ - top_ : high_; }
    bool paneKnown() const { return known_; }
    int pages() const { return pages_; }       // how many there were: one more each time all is another
    bool scrolled() const { return moved_; }   // this one was
    // The last scroll went too far to tell how far (what was read before is kept, and joined on when some of it is seen again), or moved nothing at all.
    bool lost() const { return lost_; }
    bool still() const { return still_; }

private:
    std::vector<Line> lines_;
    double at_ = 0, high_ = 0, top_ = 0, bottom_ = 0, least_ = 0, most_ = 0;
    double endBelow_ = 1e18, endAbove_ = -1e18;
    bool known_ = false, moved_ = false, lost_ = false, still_ = false;
    int pages_ = 0;
    std::string title_;
    struct Before {
        std::vector<Line> lines;
        double at = 0, least = 0, most = 0, endBelow = 1e18, endAbove = -1e18;
    } before_;  // what was read before one that went too far
};

}  // namespace reading
