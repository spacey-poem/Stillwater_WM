#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace stillwater::util {

struct MapProviderInfo {
    std::string id;
    std::string name;
    std::string description;
    std::string tileUrlTemplate;  // uses {z}, {x}, {y}
    std::string attribution;
    int maxZoom = 19;
    bool dark = false;
};

struct TileCoord {
    int z = 0;
    int x = 0;
    int y = 0;
    double fracX = 0.5;  // 0..1 within the tile
    double fracY = 0.5;  // 0..1 within the tile
};

const std::vector<MapProviderInfo> &builtinMapProviders();
const MapProviderInfo &findMapProvider(std::string_view id);

// System-wide map provider persistence ($XDG_CONFIG_HOME/stillwater/location.ini).
std::string locationConfigPath();
std::string loadSystemMapProvider(const std::string &path = {});
bool saveSystemMapProvider(std::string_view id, const std::string &path = {});

// Web Mercator Slippy Map tile math & URL formatting.
TileCoord latLonToTile(double lat, double lon, int zoom);
std::string formatTileUrl(const MapProviderInfo &provider, int z, int x, int y);

}  // namespace stillwater::util
