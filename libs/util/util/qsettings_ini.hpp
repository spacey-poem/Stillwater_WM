#pragma once
// Writing QSettings INI files without Qt, for the keys the plugin now owns in
// the shell's settings (~/.config/MyShell/TelemetryService.conf: launch
// counts, the dock's pins, quick access, the bar's pinned actions).
//
// The value encodings are QSettingsPrivate's (iniEscapedString,
// iniEscapedStringList, iniEscapedKey, and a QVariantMap of strings as
// `@Variant(...)`, QDataStream Qt_4_0), so telemetry-service, the Skia
// Settings app and myshell-settingsd keep reading what we write. A write
// edits one key's line, leaves the rest of the file as it was and replaces
// the file by rename (QSettings and settingsd both re-read a file that
// changed under them, and merge their own pending keys onto it).

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::qs {

// ~/.config/MyShell/TelemetryService.conf ($XDG_CONFIG_HOME honoured).
std::string shellConfPath();

// What QSettings writes for a QString (UTF-8 bytes pass through as they are).
std::string escapeString(const std::string &s);
// For a QStringList: the items joined by ", "; an empty list is @Invalid().
std::string escapeList(const std::vector<std::string> &items);
// For a QVariantMap<QString, QString>: @Variant(...) with the blob escaped.
std::string encodeStringMap(const std::map<std::string, std::string> &m);
// A key as QSettings spells it in the file (%XX for what isn't [A-Za-z0-9_.-]).
std::string escapeKey(const std::string &key);

// The raw text after `key=` in [section], if the line exists. `key` is unescaped.
std::optional<std::string> rawValue(const std::string &path, const std::string &section, const std::string &key);
// A QString value back: the raw text with QSettings' quoting and escapes undone ("..." and
// @ByteArray(...); \" \\ \n \t \xNN). Empty when the line is missing.
std::string textValue(const std::string &path, const std::string &section, const std::string &key);
// A QStringList value back (the inverse of escapeList, empty items kept).
std::vector<std::string> parseList(const std::string &raw);

// Sets [section] key=raw (raw is already escaped), adding the section or the
// line if missing. False if the file couldn't be written.
bool setRaw(const std::string &path, const std::string &section, const std::string &key, const std::string &raw);

}  // namespace stillwater::qs
