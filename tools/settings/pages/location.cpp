#include "app.hpp"
#include "location_util.hpp"
#include "util/map_provider.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"

#include <curl/curl.h>
#include "net/client.hpp"
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace settings {
using namespace kit;

namespace {

size_t mapTileWriteCb(void *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *buf = static_cast<std::vector<uint8_t> *>(userdata);
    const auto *bytes = static_cast<const uint8_t *>(ptr);
    buf->insert(buf->end(), bytes, bytes + size * nmemb);
    return size * nmemb;
}

int mapTileProgressCb(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool> *>(ud)->load() ? 1 : 0;
}

const stillwater::svc::LocationFix *bestCoarseFix(const stillwater::svc::LocationStatus &loc) {
    if (!loc.coarseEnabled) return nullptr;
    if (loc.google.valid && loc.geoclue.valid) {
        return (loc.google.accuracyMeters > 0.0 &&
                (loc.geoclue.accuracyMeters <= 0.0 || loc.google.accuracyMeters <= loc.geoclue.accuracyMeters))
                   ? &loc.google
                   : &loc.geoclue;
    }
    if (loc.google.valid) return &loc.google;
    if (loc.geoclue.valid) return &loc.geoclue;
    return nullptr;
}

// The address on the person's own tile server for ".../z/x/y".
std::string ownTile(std::string url, const std::string &key) {
    size_t end = key.size();
    for (const char *part : {"{y}", "{x}", "{z}"}) {
        const size_t slash = key.rfind('/', end - 1);
        if (const size_t at = url.find(part); at != std::string::npos) url.replace(at, 3, key, slash + 1, end - slash - 1);
        end = slash;
    }
    return url;
}

}  // namespace

void App::requestMapTiles(const std::string &batchKey,
                          const std::vector<std::pair<std::string, std::string>> &tiles) {
    if (batchKey == mapBatchKey_) return;

    std::vector<std::pair<std::string, std::string>> missing;
    for (const auto &[key, url] : tiles) {
        if (mapTiles_.find(key) == mapTiles_.end() && mapTilesFailed_.find(key) == mapTilesFailed_.end()) {
            missing.emplace_back(key, url);
        }
    }
    mapBatchKey_ = batchKey;
    if (missing.empty()) return;

    mapTileQuit_ = true;
    if (mapTileThread_.joinable()) mapTileThread_.join();
    mapTileQuit_ = false;

    mapTileThread_ = std::thread([this, missing = std::move(missing)]() {
        // A tile server of the person's own (Connections > Stillwater network) stands for all of ours. key: ".../z/x/y".
        const std::string own = stillwater::net::urlFor("maps.tiles", "");
        for (const auto &[key, usual] : missing) {
            if (mapTileQuit_.load()) return;
            const std::string url = own.empty() ? usual : ownTile(own, key);

            std::vector<uint8_t> bytes;
            bool ok = false;
            CURL *curl = curl_easy_init();
            if (curl) {
                curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl, CURLOPT_USERAGENT, "StillwaterSettings/1.0");
                curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, mapTileWriteCb);
                curl_easy_setopt(curl, CURLOPT_WRITEDATA, &bytes);
                curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
                curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, mapTileProgressCb);
                curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &mapTileQuit_);

                const stillwater::net::Via via(curl, "maps.tiles");
                const CURLcode rc = curl_easy_perform(curl);
                via.done(rc);
                long httpCode = 0;
                curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
                ok = (rc == CURLE_OK && httpCode >= 200 && httpCode < 300 && !bytes.empty());
                curl_easy_cleanup(curl);
            }

            if (mapTileQuit_.load()) return;
            {
                std::lock_guard<std::mutex> lk(mapTileMu_);
                mapTileFetched_.push_back({key, std::move(bytes), ok});
            }
            mapTileReady_ = true;
            if (pickerFd_ >= 0) {
                const uint64_t one = 1;
                (void)!::write(pickerFd_, &one, sizeof(one));
            }
        }
    });
}

void App::drainMapTiles() {
    if (!mapTileReady_.exchange(false)) return;

    std::vector<FetchedTile> batch;
    {
        std::lock_guard<std::mutex> lk(mapTileMu_);
        batch.swap(mapTileFetched_);
    }

    for (auto &t : batch) {
        sk_sp<SkImage> img;
        if (t.ok && !t.bytes.empty()) {
            if (sk_sp<SkData> data = SkData::MakeWithCopy(t.bytes.data(), t.bytes.size())) {
                img = SkImages::DeferredFromEncodedData(std::move(data));
            }
        }
        if (img) {
            mapTiles_[t.key] = std::move(img);
            mapTilesFailed_.erase(t.key);
        } else {
            mapTilesFailed_.insert(t.key);
        }
    }
    if (!batch.empty()) dirty_ = true;
}

void App::location(float x, float &y, float w) {
    const auto &loc = status_.location;
    const auto &P = ui_.pal();
    constexpr float kPad = 16.f;

    section("location", "Location Services", x, y, w);

    // ── Master Switch Card ──
    card({x, y, w, 72});
    std::string masterSub = "Positioning disabled";
    if (loc.enabled) {
        if (loc.gps.present && loc.gps.enabled && loc.gps.hasFix) {
            masterSub = "Active (Fine GPS positioning)";
        } else if (loc.updating) {
            masterSub = "Updating position…";
        } else if (loc.coarseEnabled) {
            masterSub = "Active (Coarse positioning)";
        } else {
            masterSub = "Enabled · No positioning sources active";
        }
    }
    const PillSpec refreshSpec{
        .text = "Refresh",
        .icon = "refresh",
        .variant = PillVariant::Tonal,
        .zoomHover = true
    };
    const float refreshW = loc.enabled ? pillWidth(ui_, refreshSpec) : 0.f;
    const float trailW = loc.enabled ? (64.f + 12.f + refreshW) : 76.f;
    listRow(ui_, "loc/toggle", {x + 4, y + 4, w - 8, 64}, {
        .icon = loc.enabled ? "location_on" : "location_off",
        .text = "Location Services",
        .supportingText = masterSub,
        .zoomHover = true,
        .trailingWidth = trailW
    });
    toggleSwitch(ui_, "loc/toggle/switch", x + w - 64, y + 22, loc.enabled, true, false);
    if (loc.enabled) {
        pillButton(ui_, "loc/refresh", x + w - 64 - 12 - refreshW, y + 20, refreshSpec);
    }
    y += 88;

    const auto *coarseFix = bestCoarseFix(loc);

    if (!loc.enabled) {
        card({x, y, w, 76});
        row("loc/off_msg", "Location is turned off",
            "Positioning and location access for apps are currently disabled.",
            "location_disabled", x, y, w);
        y += 92;
    } else {
        // ── Coarse Positioning (single switch) ──
        section("coarse", "Coarse Positioning", x, y, w);
        card({x, y, w, 76});
        std::string coarseSub = "Approximate location using Wi-Fi networks and IP address";
        if (!loc.coarseEnabled) {
            coarseSub = "Disabled · Network and Wi-Fi positioning is off";
        } else if (coarseFix) {
            coarseSub = formatCoord(coarseFix->latitude, coarseFix->longitude) +
                        " · " + formatAccuracy(coarseFix->accuracyMeters);
        } else if (loc.updating) {
            coarseSub = "Locating via Wi-Fi and network…";
        }
        listRow(ui_, "loc/coarse", {x + 4, y + 4, w - 8, 68}, {
            .icon = "wifi_find",
            .text = "Coarse positioning",
            .supportingText = coarseSub,
            .zoomHover = true,
            .trailingWidth = 76.f
        });
        toggleSwitch(ui_, "loc/coarse/switch", x + w - 64, y + 24, loc.coarseEnabled, true, false);
        y += 92;

        // ── Fine Positioning (GPS / GNSS) ──
        section("fine", "Fine Positioning", x, y, w);
        if (!loc.gps.present) {
            card({x, y, w, 80});
            row("loc/fine_missing", "No GPS radio present",
                "This device does not have a built-in or connected GPS/GNSS radio. Fine satellite positioning is unavailable.",
                "gps_off", x, y, w);
            y += 96;
        } else {
            const float fineH = loc.gps.enabled ? 132.f : 76.f;
            card({x, y, w, fineH});
            const std::string devInfo = loc.gps.device + (loc.gps.driver.empty() ? "" : " (" + loc.gps.driver + ")");
            listRow(ui_, "loc/fine", {x + 4, y + 4, w - 8, 68}, {
                .icon = loc.gps.enabled ? "gps_fixed" : "gps_not_fixed",
                .text = "Fine positioning (GPS / GNSS)",
                .supportingText = devInfo,
                .zoomHover = true,
                .trailingWidth = 76.f
            });
            toggleSwitch(ui_, "loc/fine/switch", x + w - 64, y + 24, loc.gps.enabled, true, false);

            if (loc.gps.enabled) {
                std::string fixTitle = "Searching for satellites…";
                std::string fixSub = loc.gps.satellitesVisible > 0
                                         ? (std::to_string(loc.gps.satellitesVisible) + " satellites in view")
                                         : "Waiting for GNSS fix";
                if (loc.gps.hasFix && loc.gps.fix.valid) {
                    fixTitle = formatCoord(loc.gps.fix.latitude, loc.gps.fix.longitude);
                    fixSub = formatAccuracy(loc.gps.fix.accuracyMeters) +
                             " · " + std::to_string(loc.gps.satellites) + " satellites" +
                             " · Alt " + std::to_string(static_cast<int>(std::round(loc.gps.altitudeMeters))) + " m";
                }
                listRow(ui_, "loc/fine_fix", {x + 12, y + 74, w - 24, 50}, {
                    .icon = loc.gps.hasFix ? "satellite_alt" : "radar",
                    .text = fixTitle,
                    .supportingText = fixSub,
                    .flags = kNoHover
                });
            }
            y += fineH + 16;
        }
    }

    // ── System Map Service Provider & Initial Preview ──
    section("map_provider", "Map Service", x, y, w);

    const auto &providers = stillwater::util::builtinMapProviders();
    const auto &activeProvider = stillwater::util::findMapProvider(mapProviderId_);

    std::vector<std::pair<std::string, ChipSpec>> chips;
    chips.reserve(providers.size());
    for (const auto &p : providers) {
        chips.push_back({p.id, {
            .text = p.name,
            .checkable = true,
            .selected = (p.id == activeProvider.id),
            .enabled = !readOnly_,
        }});
    }
    const float inner = std::max(120.f, w - 2 * kPad);
    const float chipsH = chipRows(ui_, "", chips, 0, 0, inner, false);
    const float selectorH = 60.f + chipsH + 14.f;

    card({x, y, w, selectorH});
    label(ui_, "System map provider", {x + kPad, y + 12, inner, 22}, type::titleSmall, P.colorOnSurface);
    label(ui_, activeProvider.description + " · Used across Stillwater apps and widgets",
          {x + kPad, y + 34, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
    chipRows(ui_, "loc/map/", chips, x + kPad, y + 58, inner, true);
    y += selectorH + 14.f;

    // ── Initial Map Preview Card ──
    constexpr float kMapH = 200.f;
    constexpr float kTileSize = 256.f;
    card({x, y, w, kMapH});

    double previewLat = 51.5074;
    double previewLon = -0.1278;
    int previewZoom = 11;
    bool hasLiveFix = false;
    if (loc.enabled && loc.gps.enabled && loc.gps.hasFix && loc.gps.fix.valid) {
        previewLat = loc.gps.fix.latitude;
        previewLon = loc.gps.fix.longitude;
        previewZoom = 14;
        hasLiveFix = true;
    } else if (loc.enabled && coarseFix) {
        previewLat = coarseFix->latitude;
        previewLon = coarseFix->longitude;
        previewZoom = 11;
        hasLiveFix = true;
    }
    previewZoom = std::min(previewZoom, activeProvider.maxZoom);

    const auto tile = stillwater::util::latLonToTile(previewLat, previewLon, previewZoom);
    const SkRect mapRect = SkRect::MakeXYWH(x + 6, y + 6, w - 12, kMapH - 12);
    const float originX = mapRect.centerX() - static_cast<float>(tile.fracX) * kTileSize;
    const float originY = mapRect.centerY() - static_cast<float>(tile.fracY) * kTileSize;
    const int minDx = static_cast<int>(std::floor((mapRect.left() - originX) / kTileSize));
    const int maxDx = static_cast<int>(std::floor((mapRect.right() - originX) / kTileSize));
    const int minDy = static_cast<int>(std::floor((mapRect.top() - originY) / kTileSize));
    const int maxDy = static_cast<int>(std::floor((mapRect.bottom() - originY) / kTileSize));
    const int nTiles = 1 << tile.z;

    struct VisibleTile {
        std::string key;
        SkRect dst;
    };
    std::vector<VisibleTile> visibleTiles;
    std::vector<std::pair<std::string, std::string>> neededTiles;
    for (int dy = minDy; dy <= maxDy; ++dy) {
        const int ty = tile.y + dy;
        if (ty < 0 || ty >= nTiles) continue;
        for (int dx = minDx; dx <= maxDx; ++dx) {
            const int tx = ((tile.x + dx) % nTiles + nTiles) % nTiles;
            const std::string key = activeProvider.id + "/" + std::to_string(tile.z) + "/" +
                                    std::to_string(tx) + "/" + std::to_string(ty);
            const std::string url = stillwater::util::formatTileUrl(activeProvider, tile.z, tx, ty);
            const SkRect dst = SkRect::MakeXYWH(originX + dx * kTileSize, originY + dy * kTileSize,
                                                kTileSize, kTileSize);
            visibleTiles.push_back({key, dst});
            neededTiles.emplace_back(key, url);
        }
    }

    const std::string batchKey = activeProvider.id + "/" + std::to_string(tile.z) + "/" +
                                 std::to_string(tile.x) + "/" + std::to_string(tile.y) +
                                 "#" + std::to_string(minDx) + "," + std::to_string(maxDx);
    requestMapTiles(batchKey, neededTiles);

    bool anyLoaded = false;
    bool allFailed = !visibleTiles.empty();
    for (const auto &vt : visibleTiles) {
        if (mapTiles_.find(vt.key) != mapTiles_.end()) {
            anyLoaded = true;
            allFailed = false;
        } else if (mapTilesFailed_.find(vt.key) == mapTilesFailed_.end()) {
            allFailed = false;
        }
    }

    if (SkCanvas *c = ui_.canvas()) {
        const SkRRect mapRRect = SkRRect::MakeRectXY(mapRect, 14.f, 14.f);
        c->save();
        c->clipRRect(mapRRect, true);

        // Background + placeholder grid behind tiles (visible while loading or offline)
        SkPaint bg;
        bg.setColor(activeProvider.dark ? SkColorSetARGB(255, 24, 28, 34)
                                        : SkColorSetARGB(255, 226, 232, 238));
        c->drawRect(mapRect, bg);

        SkPaint grid;
        grid.setColor(activeProvider.dark ? SkColorSetARGB(40, 255, 255, 255)
                                        : SkColorSetARGB(36, 0, 0, 0));
        grid.setStrokeWidth(1.f);
        for (float gx = mapRect.left() + 32.f; gx < mapRect.right(); gx += 32.f) {
            c->drawLine(gx, mapRect.top(), gx, mapRect.bottom(), grid);
        }
        for (float gy = mapRect.top() + 32.f; gy < mapRect.bottom(); gy += 32.f) {
            c->drawLine(mapRect.left(), gy, mapRect.right(), gy, grid);
        }

        // Draw all loaded tiles covering the full preview viewport
        for (const auto &vt : visibleTiles) {
            auto it = mapTiles_.find(vt.key);
            if (it != mapTiles_.end() && it->second) {
                c->drawImageRect(it->second, vt.dst,
                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            }
        }

        // Location marker at center
        if (hasLiveFix) {
            const float cx = mapRect.centerX();
            const float cy = mapRect.centerY();
            SkPaint halo;
            halo.setAntiAlias(true);
            halo.setColor(SkColorSetARGB(56, 66, 133, 244));
            c->drawCircle(cx, cy, 22.f, halo);

            SkPaint border;
            border.setAntiAlias(true);
            border.setColor(SK_ColorWHITE);
            c->drawCircle(cx, cy, 8.f, border);

            SkPaint dot;
            dot.setAntiAlias(true);
            dot.setColor(SkColorSetARGB(255, 26, 115, 232));
            c->drawCircle(cx, cy, 5.5f, dot);
        }

        c->restore();
    }

    // Bottom-left status badge & bottom-right attribution badge
    std::string statusBadge;
    if (hasLiveFix) {
        statusBadge = activeProvider.name + " · " + formatCoord(previewLat, previewLon);
    } else if (allFailed && !anyLoaded) {
        statusBadge = activeProvider.name + " · Offline preview";
    } else {
        statusBadge = activeProvider.name + " · Default preview";
    }
    const PillSpec leftSpec{.text = statusBadge, .compact = true, .enabled = false, .flags = 0};
    const float lw = std::min(w - 32.f, pillWidth(ui_, leftSpec));
    rect(ui_, {x + 16, y + kMapH - 36, lw, 24}, 12, P.surfaceContainerHigh);
    label(ui_, statusBadge, {x + 24, y + kMapH - 36, lw - 16, 24}, type::labelSmall, P.colorOnSurface);

    const PillSpec rightSpec{.text = activeProvider.attribution, .compact = true, .enabled = false, .flags = 0};
    const float rw = pillWidth(ui_, rightSpec);
    if (lw + rw + 48.f <= w) {
        const float rx = x + w - 16 - rw;
        rect(ui_, {rx, y + kMapH - 36, rw, 24}, 12, P.surfaceContainerHigh);
        label(ui_, activeProvider.attribution, {rx, y + kMapH - 36, rw, 24},
              type::labelSmall, P.colorOnSurfaceVariant, Align::Center);
    }

    y += kMapH + 16;
}

}  // namespace settings
