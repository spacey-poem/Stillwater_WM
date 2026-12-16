#pragma once
#include <cmath>
#include <cstdio>
#include <string>

namespace settings {

inline double haversineDistanceMeters(double lat1, double lon1, double lat2, double lon2) {
    constexpr double R = 6371000.0; // Earth radius in meters
    constexpr double toRad = M_PI / 180.0;
    const double dLat = (lat2 - lat1) * toRad;
    const double dLon = (lon2 - lon1) * toRad;
    const double a = std::sin(dLat / 2.0) * std::sin(dLat / 2.0) +
                     std::cos(lat1 * toRad) * std::cos(lat2 * toRad) *
                     std::sin(dLon / 2.0) * std::sin(dLon / 2.0);
    const double c = 2.0 * std::atan2(std::sqrt(a), std::sqrt(1.0 - a));
    return R * c;
}

inline std::string formatCoord(double lat, double lon) {
    char buf[64];
    const char latHem = lat >= 0 ? 'N' : 'S';
    const char lonHem = lon >= 0 ? 'E' : 'W';
    std::snprintf(buf, sizeof(buf), "%.4f° %c,  %.4f° %c", std::abs(lat), latHem, std::abs(lon), lonHem);
    return std::string(buf);
}

inline std::string formatAccuracy(double accMeters) {
    if (accMeters <= 0.0) return "Unknown accuracy";
    if (accMeters >= 1000.0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "± %.1f km", accMeters / 1000.0);
        return std::string(buf);
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "± %.0f m", accMeters);
    return std::string(buf);
}

inline std::string formatDistance(double meters) {
    if (meters >= 1000.0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f km", meters / 1000.0);
        return std::string(buf);
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.0f m", meters);
    return std::string(buf);
}

} // namespace settings
