// One settings file as text, edited in place: what it holds as key → raw
// value, and a set or a removal that touches only that key's line (comments,
// order and every other line stay as they were).
//
// Two formats:
//   Ini  QSettings' IniFormat (TelemetryService.conf, player.conf). A key in
//        [General] is "key"; one in [Section] is "Section/key", and a nested
//        group (QSettings writes "Sub\key" inside the section) is
//        "Section/Sub/key". Values are kept raw: QSettings' quoting
//        ("a, b" is a list; @Variant(...)) is the writer's business.
//   Env  KEY=VALUE lines (power.conf, startup.conf, input.conf), '#' comments.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace settingsd {

class ConfFile {
public:
    enum Format { Ini, Env };

    explicit ConfFile(Format f = Ini) : fmt_(f) {}

    void parse(const std::string &text);
    std::string text() const;
    const std::map<std::string, std::string> &values() const { return values_; }

    void set(const std::string &key, const std::string &value);
    bool remove(const std::string &key);

    // A key is usable in this format (no line breaks; Ini: no '[' or '=' in
    // the key, no empty path parts; Env: no '=' or space).
    bool validKey(const std::string &key) const;

private:
    struct Line {
        std::string text;
        std::string section;  // Ini: the section it is in ("" before any)
        std::string key;      // the full key ("" for not a key line)
    };
    std::string fullKey(const std::string &section, const std::string &k) const;
    void split(const std::string &key, std::string &section, std::string &k) const;

    Format fmt_;
    std::vector<Line> lines_;
    std::map<std::string, std::string> values_;
};

}  // namespace settingsd
