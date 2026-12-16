#include "util/map_provider.hpp"
#include "util/config.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::util {

namespace {

void replaceAll(std::string &s, std::string_view from, std::string_view to) {
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

}  // namespace

const std::vector<MapProviderInfo> &builtinMapProviders() {
    static const std::vector<MapProviderInfo> kProviders = {
        {
            "osm",
            "OpenStreetMap",
            "Standard community-maintained street map",
            "https://tile.openstreetmap.org/{z}/{x}/{y}.png",
            "© OpenStreetMap contributors",
            19,
            false,
        },
        {
            "carto_light",
            "Carto Positron",
            "Clean light basemap for overlays and UI",
            "https://basemaps.cartocdn.com/light_all/{z}/{x}/{y}.png",
            "© OpenStreetMap · © CARTO",
            19,
            false,
        },
        {
            "carto_dark",
            "Carto Dark Matter",
            "Low-glare dark basemap for night & dark themes",
            "https://basemaps.cartocdn.com/dark_all/{z}/{x}/{y}.png",
            "© OpenStreetMap · © CARTO",
            19,
            true,
        },
        {
            "topo",
            "OpenTopoMap",
            "Topographic map with terrain contours and elevation",
            "https://tile.opentopomap.org/{z}/{x}/{y}.png",
            "© OpenStreetMap · © OpenTopoMap",
            17,
            false,
        },
    };
    return kProviders;
}

const MapProviderInfo &findMapProvider(std::string_view id) {
    const auto &list = builtinMapProviders();
    for (const auto &p : list) {
        if (p.id == id) return p;
    }
    return list.front();
}

std::string locationConfigPath() {
    return stillwater::iface::configPath("location.ini");
}

std::string loadSystemMapProvider(const std::string &path) {
    const std::string p = path.empty() ? locationConfigPath() : path;
    if (p.empty()) return "osm";
    const std::string val = stillwater::qs::textValue(p, "MapService", "provider");
    if (val.empty()) return "osm";
    return findMapProvider(val).id;
}

bool saveSystemMapProvider(std::string_view id, const std::string &path) {
    const std::string p = path.empty() ? locationConfigPath() : path;
    if (p.empty()) return false;
    const std::string normalized = findMapProvider(id).id;
    return stillwater::qs::setRaw(p, "MapService", "provider", stillwater::qs::escapeString(normalized));
}

TileCoord latLonToTile(double lat, double lon, int zoom) {
    const int z = std::clamp(zoom, 0, 19);
    const double latClamped = std::clamp(lat, -85.05112878, 85.05112878);
    const double n = std::pow(2.0, z);
    const double lonNorm = std::fmod(std::fmod(lon + 180.0, 360.0) + 360.0, 360.0) / 360.0;
    const double xExact = lonNorm * n;

    const double latRad = latClamped * (M_PI / 180.0);
    const double yExact = (1.0 - std::asinh(std::tan(latRad)) / M_PI) * 0.5 * n;

    const int maxTile = static_cast<int>(n) - 1;
    const int tx = std::clamp(static_cast<int>(std::floor(xExact)), 0, maxTile);
    const int ty = std::clamp(static_cast<int>(std::floor(yExact)), 0, maxTile);

    return {
        .z = z,
        .x = tx,
        .y = ty,
        .fracX = std::clamp(xExact - tx, 0.0, 1.0),
        .fracY = std::clamp(yExact - ty, 0.0, 1.0),
    };
}

std::string formatTileUrl(const MapProviderInfo &provider, int z, int x, int y) {
    std::string url = provider.tileUrlTemplate;
    replaceAll(url, "{z}", std::to_string(z));
    replaceAll(url, "{x}", std::to_string(x));
    replaceAll(url, "{y}", std::to_string(y));
    return url;
}

}  // namespace stillwater::util
