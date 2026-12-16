// What svc/timezone.cpp decides from text alone (tested in tests/settingsd_test.cpp).
#pragma once

#include <string>
#include <string_view>

namespace settingsd::tz {

// The zone systemd-timedated reports when nobody has chosen one: none at all, or the UTC that
// installers and images leave behind.
inline bool unset(std::string_view zone) {
    return zone.empty() || zone == "n/a" || zone == "UTC" || zone == "Etc/UTC" || zone == "Universal" || zone == "Etc/Universal" || zone == "UCT" ||
           zone == "Etc/UCT" || zone == "Zulu" || zone == "Etc/Zulu";
}

// A zone name's shape (Area/City...), nothing that could leave the zoneinfo folder.
inline bool wellFormed(std::string_view zone) {
    if (zone.empty() || zone.size() > 64 || zone.front() == '/' || zone.back() == '/' || zone.find('/') == std::string_view::npos) return false;
    if (zone.find("..") != std::string_view::npos || zone.find("//") != std::string_view::npos) return false;
    for (const char c : zone)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '+')) return false;
    return true;
}

// The zone in a GeoIP answer: Fedora's JSON ("time_zone": "Asia/Kolkata") or Ubuntu's XML
// (<TimeZone>Asia/Kolkata</TimeZone>). "" when there is none, or it isn't a zone's name.
inline std::string fromReply(std::string_view body) {
    auto clean = [](std::string_view z) { return wellFormed(z) && !unset(z) ? std::string(z) : std::string(); };
    if (const size_t k = body.find("\"time_zone\""); k != std::string_view::npos) {
        size_t i = k + 11;
        while (i < body.size() && (body[i] == ' ' || body[i] == ':')) ++i;
        if (i >= body.size() || body[i] != '"') return {};
        const size_t e = body.find('"', i + 1);
        return e == std::string_view::npos ? std::string() : clean(body.substr(i + 1, e - i - 1));
    }
    if (const size_t k = body.find("<TimeZone>"); k != std::string_view::npos) {
        const size_t e = body.find('<', k + 10);
        return e == std::string_view::npos ? std::string() : clean(body.substr(k + 10, e - k - 10));
    }
    return {};
}

// "Asia/Kolkata" -> "Kolkata (Asia)", "America/Argentina/Buenos_Aires" -> "Buenos Aires (America)".
inline std::string pretty(std::string_view zone) {
    std::string city(zone.substr(zone.rfind('/') + 1));
    for (char &c : city)
        if (c == '_') c = ' ';
    const size_t s = zone.find('/');
    return s == std::string_view::npos ? city : city + " (" + std::string(zone.substr(0, s)) + ")";
}

}  // namespace settingsd::tz
