#pragma once
// Generic declarative model for right-click item pages returned by off-thread WASM plugins
// (archives today; packages, Windows programs, and folder insights can reuse the exact same model
// and renderer without adding more hardcoded *Box structs to files::App).
#include <string>
#include <vector>

namespace files {

struct InspectorStat {
    std::string label;
    std::string value;
};

struct InspectorRow {
    std::string label;
    std::string value;
    std::string tone;  // "normal" | "ok" | "warn" | "error"
};

struct InspectorAction {
    std::string id;
    std::string label;
    std::string icon;
    bool primary = false;
};

struct InspectorCard {
    std::string title;
    std::string icon;
    std::string tone;  // "normal" | "ok" | "warn" | "error"
    std::string body;
    std::vector<InspectorRow> rows;
    std::vector<InspectorAction> actions;
};

struct InspectorDoc {
    std::string format;
    std::string subtitle;
    std::vector<InspectorStat> stats;
    std::vector<InspectorCard> cards;
    std::vector<InspectorAction> actions;
};

}  // namespace files
