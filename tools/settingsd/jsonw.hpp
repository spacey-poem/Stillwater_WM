// A tiny JSON writer for the services' state objects.
#pragma once

#include "util/json.hpp"

#include <cmath>
#include <string>
#include <string_view>

namespace settingsd {

class JsonW {
public:
    JsonW &beginObj(std::string_view key = {}) { return open(key, '{'); }
    JsonW &endObj() { return close('}'); }
    JsonW &beginArr(std::string_view key = {}) { return open(key, '['); }
    JsonW &endArr() { return close(']'); }

    JsonW &str(std::string_view key, std::string_view v) { return raw(key, stillwater::json::quote(v)); }
    JsonW &num(std::string_view key, double v) {
        if (!std::isfinite(v)) v = 0;
        return raw(key, stillwater::json::number(v));
    }
    JsonW &boolean(std::string_view key, bool v) { return raw(key, v ? "true" : "false"); }
    JsonW &null(std::string_view key) { return raw(key, "null"); }
    JsonW &raw(std::string_view key, std::string_view json) {
        sep();
        if (!key.empty()) out_ += stillwater::json::quote(key) + ":";
        out_ += json;
        return *this;
    }
    // Array elements (no key).
    JsonW &str(std::string_view v) { return raw({}, stillwater::json::quote(v)); }
    JsonW &num(double v) { return num({}, v); }

    const std::string &done() const { return out_; }

private:
    JsonW &open(std::string_view key, char c) {
        sep();
        if (!key.empty()) out_ += stillwater::json::quote(key) + ":";
        out_ += c;
        first_ = true;
        return *this;
    }
    JsonW &close(char c) {
        out_ += c;
        first_ = false;
        return *this;
    }
    void sep() {
        if (!first_) out_ += ',';
        first_ = false;
    }
    std::string out_;
    bool first_ = true;
};

}  // namespace settingsd
