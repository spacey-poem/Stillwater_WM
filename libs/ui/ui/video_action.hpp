#pragma once

#include <string>

namespace stillwater::ui {

struct VideoActionItem {
    std::string id;       // Unique ID sent to the app on click
    std::string icon;     // Material icon glyph name
    std::string label;    // Optional tooltip / label
    bool checked = false; // Whether the toggle is active / highlighted
};

struct VideoSubtitleChoice {
    std::string id;
    std::string name;
    std::string lang;
    std::string url;
    bool active = false;
};

struct VideoChapter {
    double start = 0;
    double end = 0;
    std::string title;
};

struct VideoInfoDetails {
    std::string description;
    std::string channel;
    uint64_t views = 0;
    uint64_t likes = 0;
    std::string published;
    bool live = false;
};

struct VideoTrackCard {
    std::string title;
    std::string subtitle;
    std::string thumb;  // local file path or URL to artwork
    std::string label;  // "Restart", "Press again", "Previous", "Up next"
    std::string icon;   // e.g. "replay"
};

}  // namespace stillwater::ui
