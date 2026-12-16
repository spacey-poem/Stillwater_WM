#include "conf_file.hpp"
#include "util.hpp"

#include <algorithm>

namespace settingsd {

namespace {
const std::string kGeneral = "General";
}

std::string ConfFile::fullKey(const std::string &section, const std::string &k) const {
    if (fmt_ == Env) return k;
    std::string key = k;
    std::replace(key.begin(), key.end(), '\\', '/');
    if (section.empty() || section == kGeneral) return key;
    return section + "/" + key;
}

void ConfFile::split(const std::string &key, std::string &section, std::string &k) const {
    if (fmt_ == Env) {
        section.clear();
        k = key;
        return;
    }
    const size_t slash = key.find('/');
    if (slash == std::string::npos) {
        section = kGeneral;
        k = key;
        return;
    }
    section = key.substr(0, slash);
    k = key.substr(slash + 1);
    std::replace(k.begin(), k.end(), '/', '\\');
}

bool ConfFile::validKey(const std::string &key) const {
    if (key.empty() || key.find_first_of("\n\r=") != std::string::npos) return false;
    if (fmt_ == Env) return key.find_first_of(" \t#") == std::string::npos;
    if (key.find_first_of("[]") != std::string::npos || key.front() == '/' || key.back() == '/') return false;
    return key.find("//") == std::string::npos && key.front() != ';' && key.front() != '#';
}

void ConfFile::parse(const std::string &text) {
    lines_.clear();
    values_.clear();
    std::string section;
    size_t i = 0;
    while (i < text.size()) {
        size_t j = text.find('\n', i);
        if (j == std::string::npos) j = text.size();
        std::string raw = text.substr(i, j - i);
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        i = j + 1;

        Line line{raw, section, {}};
        const std::string s = trim(raw);
        if (fmt_ == Ini && s.size() >= 2 && s.front() == '[' && s.back() == ']') {
            section = trim(s.substr(1, s.size() - 2));
            line.section = section;
        } else if (!s.empty() && s[0] != '#' && s[0] != ';') {
            const size_t eq = s.find('=');
            if (eq != std::string::npos && eq > 0) {
                line.key = fullKey(section, trim(s.substr(0, eq)));
                values_[line.key] = trim(s.substr(eq + 1));
            }
        }
        lines_.push_back(std::move(line));
    }
}

std::string ConfFile::text() const {
    std::string out;
    for (const Line &l : lines_) {
        out += l.text;
        out += '\n';
    }
    return out;
}

void ConfFile::set(const std::string &key, const std::string &value) {
    std::string section, k;
    split(key, section, k);
    const std::string newText = k + "=" + value;
    values_[key] = value;

    // Replace the existing line (the last wins on read, so edit the last).
    for (auto it = lines_.rbegin(); it != lines_.rend(); ++it) {
        if (it->key == key) {
            it->text = newText;
            return;
        }
    }
    if (fmt_ == Env) {
        lines_.push_back(Line{newText, {}, key});
        return;
    }
    // After the last key line of its section; [General] keys may also sit
    // before any header.
    int insertAt = -1, header = -1;
    for (size_t n = 0; n < lines_.size(); ++n) {
        const Line &l = lines_[n];
        const bool inSection = l.section == section || (section == kGeneral && l.section.empty());
        if (!inSection) continue;
        if (!l.key.empty()) insertAt = int(n) + 1;
        else if (header < 0) {
            const std::string t = trim(l.text);
            if (!t.empty() && t.front() == '[') header = int(n);
        }
    }
    if (insertAt < 0 && header >= 0) insertAt = header + 1;
    if (insertAt >= 0) {
        lines_.insert(lines_.begin() + insertAt, Line{newText, section, key});
        return;
    }
    // A new section at the end, a blank line before it (QSettings' style).
    if (!lines_.empty() && !trim(lines_.back().text).empty()) lines_.push_back(Line{"", lines_.back().section, {}});
    lines_.push_back(Line{"[" + section + "]", section, {}});
    lines_.push_back(Line{newText, section, key});
}

bool ConfFile::remove(const std::string &key) {
    if (!values_.erase(key)) return false;
    lines_.erase(std::remove_if(lines_.begin(), lines_.end(), [&](const Line &l) { return l.key == key; }), lines_.end());
    return true;
}

}  // namespace settingsd
