#pragma once

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

struct GnssDevice {
    bool present = false;
    std::string devNode;
    std::string driver;
};

struct NmeaFixUpdate {
    bool valid = false;
    bool hasPosition = false;
    double latitude = 0.0;
    double longitude = 0.0;
    bool hasSatellites = false;
    int satellites = 0;
    bool hasSatellitesVisible = false;
    int satellitesVisible = 0;
    bool hasHdop = false;
    double hdop = 0.0;
    bool hasAltitude = false;
    double altitudeMeters = 0.0;
    bool hasSpeed = false;
    double speedMps = 0.0;
};

inline GnssDevice detectGnssSysfs(const std::string &sysClassGnss = "/sys/class/gnss",
                                    const std::string &devRoot = "/dev") {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(sysClassGnss, ec) || !fs::is_directory(sysClassGnss, ec)) return {};

    for (const auto &entry : fs::directory_iterator(sysClassGnss, ec)) {
        if (ec) break;
        const std::string name = entry.path().filename().string();
        if (name.rfind("gnss", 0) != 0) continue;

        const std::string devNode = devRoot.empty() ? ("/dev/" + name) : (devRoot + "/" + name);
        if (!devRoot.empty() && !fs::exists(devNode, ec)) continue;

        std::string driver = "GNSS";
        std::ifstream tf(entry.path() / "type");
        if (tf.is_open()) {
            std::string t;
            std::getline(tf, t);
            while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back();
            if (!t.empty()) driver = t;
        }
        return {true, devNode, driver};
    }
    return {};
}

namespace detail {

inline bool verifyNmeaChecksum(std::string_view line, std::string_view &bodyOut) {
    if (line.empty() || line.front() != '$') return false;
    const size_t star = line.find('*');
    if (star == std::string_view::npos) {
        bodyOut = line.substr(1);
        return true;
    }
    if (star + 3 > line.size()) return false;
    unsigned char calc = 0;
    for (size_t i = 1; i < star; ++i) {
        calc ^= static_cast<unsigned char>(line[i]);
    }
    char hexBuf[3] = {line[star + 1], line[star + 2], '\0'};
    char *endp = nullptr;
    const long expected = std::strtol(hexBuf, &endp, 16);
    if (endp != hexBuf + 2 || expected != calc) return false;
    bodyOut = line.substr(1, star - 1);
    return true;
}

inline std::vector<std::string_view> splitCsv(std::string_view s) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (true) {
        const size_t comma = s.find(',', start);
        if (comma == std::string_view::npos) {
            out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, comma - start));
        start = comma + 1;
    }
    return out;
}

inline bool parseNmeaCoord(std::string_view dm, std::string_view hemi, bool isLon, double &degOut) {
    if (dm.empty() || hemi.empty()) return false;
    const size_t degDigits = isLon ? 3 : 2;
    if (dm.size() < degDigits + 2) return false;
    try {
        const double deg = std::stod(std::string(dm.substr(0, degDigits)));
        const double min = std::stod(std::string(dm.substr(degDigits)));
        double val = deg + min / 60.0;
        if (hemi[0] == 'S' || hemi[0] == 'W') val = -val;
        else if (hemi[0] != 'N' && hemi[0] != 'E') return false;
        degOut = val;
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace detail

inline NmeaFixUpdate parseNmeaSentence(std::string_view sentence) {
    while (!sentence.empty() && (sentence.back() == '\r' || sentence.back() == '\n' || sentence.back() == ' ')) {
        sentence.remove_suffix(1);
    }
    std::string_view body;
    if (!detail::verifyNmeaChecksum(sentence, body)) return {};

    const auto f = detail::splitCsv(body);
    if (f.empty() || f[0].size() < 5) return {};
    const std::string_view type = f[0].substr(2);  // strip talker ID (GP, GN, GL, GA, BD)

    NmeaFixUpdate upd;
    if (type == "GGA" && f.size() >= 10) {
        int quality = 0;
        try { quality = f[6].empty() ? 0 : std::stoi(std::string(f[6])); } catch (...) {}
        if (quality > 0) {
            double lat = 0.0, lon = 0.0;
            if (detail::parseNmeaCoord(f[2], f[3], false, lat) &&
                detail::parseNmeaCoord(f[4], f[5], true, lon)) {
                upd.hasPosition = true;
                upd.latitude = lat;
                upd.longitude = lon;
            }
        }
        if (!f[7].empty()) {
            try {
                upd.satellites = std::stoi(std::string(f[7]));
                upd.hasSatellites = true;
            } catch (...) {}
        }
        if (!f[8].empty()) {
            try {
                upd.hdop = std::stod(std::string(f[8]));
                upd.hasHdop = true;
            } catch (...) {}
        }
        if (!f[9].empty()) {
            try {
                upd.altitudeMeters = std::stod(std::string(f[9]));
                upd.hasAltitude = true;
            } catch (...) {}
        }
        upd.valid = upd.hasPosition || upd.hasSatellites || upd.hasHdop;
    } else if (type == "RMC" && f.size() >= 8) {
        if (f[2] == "A") {
            double lat = 0.0, lon = 0.0;
            if (detail::parseNmeaCoord(f[3], f[4], false, lat) &&
                detail::parseNmeaCoord(f[5], f[6], true, lon)) {
                upd.hasPosition = true;
                upd.latitude = lat;
                upd.longitude = lon;
            }
            if (!f[7].empty()) {
                try {
                    upd.speedMps = std::stod(std::string(f[7])) * 0.514444;
                    upd.hasSpeed = true;
                } catch (...) {}
            }
            upd.valid = upd.hasPosition;
        }
    } else if (type == "GSV" && f.size() >= 4) {
        if (!f[3].empty()) {
            try {
                upd.satellitesVisible = std::stoi(std::string(f[3]));
                upd.hasSatellitesVisible = true;
                upd.valid = true;
            } catch (...) {}
        }
    }
    return upd;
}

}  // namespace stillwater::svc
