// QSettings' INI value encoding, the one case the timers need: a
// QVariantMap of ints (Stay awake's four idle timeouts) stored as
// `@Variant(...)`, a QDataStream blob escaped into the line. The Qt shell's
// SettingsTimerManager wrote that file (~/.config/MyShell/SettingsTimers.conf)
// and the wlroots session still does, so both have to read each other.
//
// The blob (QDataStream::Qt_4_0, so no null flags): quint32 type
// (8 = QVariantMap), quint32 count, then per entry a QString key (quint32
// byte length, UTF-16BE) and a QVariant (quint32 type, value; 2 = qint32).
// All big-endian.
//
// The escaping (QSettingsPrivate::iniEscapedString): \0, \a..\v, \" and \\,
// other control bytes as \xNN, a hex digit right after a \0 or \xNN escaped
// too (the reader's hex/octal runs are greedy), and the whole value quoted
// when it holds ';' ',' or '='.
#pragma once

#include <map>
#include <string>

namespace settingsd::qv {

// A raw INI value (as ConfFile keeps it) → the string QSettings would read.
// Bytes come back as code points 0..255 (a code point above 255 fails).
bool unescape(const std::string &raw, std::string &out);
// The reverse: what QSettings writes for this (byte) string.
std::string escape(const std::string &bytes);

// `@Variant(...)` holding a map of numbers → the map. Values of another type
// are left out; false when it isn't such a value at all.
bool decodeIntMap(const std::string &raw, std::map<std::string, int> &out);
std::string encodeIntMap(const std::map<std::string, int> &m);

}  // namespace settingsd::qv
