#pragma once

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>

namespace stillwater::timefmt {

// Refreshes glibc's timezone state via tzset() when /etc/localtime changes.
// Throttled to at most once per second unless force == true.
void syncTimezone(bool force = false);

// Calls syncTimezone() then localtime_r(&t, &out).
void localTimeOf(std::time_t t, std::tm &out);

// Whether the user prefers 12-hour (AM/PM) clock display.
// Reads [Time] format=12h|24h from TelemetryService.conf (cached, mtime-checked).
bool is12Hour();

// Persists [Time] format=12h|24h to TelemetryService.conf and updates the cache.
bool set12Hour(bool use12h);

// Test hook: overrides is12Hour() without touching TelemetryService.conf.
void setOverride12Hour(std::optional<bool> overrideValue);

// Formats a broken-down local time as "HH:MM" (24h) or "H:MM AM/PM" (12h).
std::string formatTm(const std::tm &tm, bool use12h);

// Formats an epoch-ms timestamp in the current local time zone.
std::string formatTime(int64_t epochMs);
std::string formatTime(int64_t epochMs, bool use12h);

// Formats the current local wall-clock time.
std::string formatTimeNow();

// Formats minutes from midnight [0, 1440) as "HH:MM" or "H:MM AM/PM".
std::string formatMinutes(int minutes);
std::string formatMinutes(int minutes, bool use12h);

// Formats an epoch-ms timestamp with abbreviated weekday: "Tue 14:30" or "Tue 2:30 PM".
std::string formatWeekdayTime(int64_t epochMs);

}  // namespace stillwater::timefmt
