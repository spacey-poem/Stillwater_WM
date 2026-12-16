#include "stillwater/desktop_widget.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "util/json.hpp"

#include <curl/curl.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

namespace stillwater::sdk {

namespace desktop = stillwater::desktop;
namespace kit = stillwater::ui::kit;

namespace {

struct WeatherData {
    bool valid = false;
    double tempC = 0.0;
    double feelsLikeC = 0.0;
    double windKmh = 0.0;
    double highC = 0.0;
    double lowC = 0.0;
    int wmoCode = 0;
    bool isDay = true;
    std::string locationLabel;
    std::string condition;
    std::string icon;
};

std::pair<std::string, std::string> decodeWmo(int code, bool isDay) {
    if (code == 0) return {"Clear sky", isDay ? "sunny" : "clear_night"};
    if (code == 1 || code == 2) return {"Partly cloudy", isDay ? "partly_cloudy_day" : "partly_cloudy_night"};
    if (code == 3) return {"Overcast", "cloud"};
    if (code == 45 || code == 48) return {"Fog", "foggy"};
    if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return {"Rain", "rainy"};
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return {"Snow", "weather_snowy"};
    if (code >= 95 && code <= 99) return {"Thunderstorm", "thunderstorm"};
    return {"Cloudy", "cloud"};
}

size_t curlWriteCb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *out = static_cast<std::string *>(userdata);
    const size_t n = size * nmemb;
    if (out->size() + n > 262144) return 0; // cap at 256 KB
    out->append(ptr, n);
    return n;
}

bool fetchOpenMeteo(double lat, double lon, const std::string &locLabel, WeatherData &out, std::string &err) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        err = "curl_easy_init failed";
        return false;
    }
    char url[512];
    std::snprintf(url, sizeof url,
                  "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                  "&current=temperature_2m,apparent_temperature,weather_code,wind_speed_10m,is_day"
                  "&daily=temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto",
                  lat, lon);
    std::string body;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "StillwaterWeatherWidget/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    const CURLcode rc = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK || httpCode < 200 || httpCode >= 300) {
        err = "Weather request failed";
        return false;
    }

    auto j = stillwater::json::parse(body);
    const auto *cur = j.isObject() ? j.get("current") : nullptr;
    if (!cur || !cur->isObject()) {
        err = "Invalid weather response";
        return false;
    }
    out.tempC = cur->num("temperature_2m");
    out.feelsLikeC = cur->num("apparent_temperature");
    out.windKmh = cur->num("wind_speed_10m");
    out.wmoCode = int(cur->num("weather_code"));
    out.isDay = cur->num("is_day", 1) != 0;
    if (const auto *d = j.get("daily"); d && d->isObject()) {
        if (const auto *mx = d->get("temperature_2m_max"); mx && mx->isArray() && !mx->a.empty()) {
            out.highC = mx->a[0].n;
        }
        if (const auto *mn = d->get("temperature_2m_min"); mn && mn->isArray() && !mn->a.empty()) {
            out.lowC = mn->a[0].n;
        }
    }
    auto [cond, icon] = decodeWmo(out.wmoCode, out.isDay);
    out.condition = cond;
    out.icon = icon;
    out.locationLabel = locLabel;
    out.valid = true;
    return true;
}

} // namespace

class WeatherDesktopWidget final : public desktop::DesktopWidgetPlugin {
public:
    ~WeatherDesktopWidget() override {
        if (worker_.joinable()) worker_.join();
    }

    std::string id() const override { return "weather"; }
    std::string version() const override { return "1.0.0"; }

    desktop::DesktopWidgetSpec spec() const override {
        return {
            .id = "weather",
            .title = "Weather",
            .iconName = "partly_cloudy_day",
            .defaultCellsW = 3,
            .defaultCellsH = 2,
            .minCellsW = 2,
            .minCellsH = 2,
        };
    }

    void init(desktop::DesktopWidgetHost &host) override {
        DesktopWidgetPlugin::init(host);
        cachePath_ = host.storageDir().empty() ? std::string{} : (host.storageDir() + "/weather_cache.json");
        loadCache();
        nextFetchMs_ = 1; // Trigger initial fetch on first tick
    }

    uint64_t nextTickMs() const override { return nextFetchMs_; }

    void tick(uint64_t nowMs) override {
        if (!host_ || fetching_.load()) return;
        if (nextFetchMs_ == 0 || nowMs >= nextFetchMs_) {
            startFetch(nowMs);
        }
    }

    void render(kit::Ui &ui, kit::Box bounds) override {
        const auto &P = ui.pal();
        const float op = host_ ? host_->widgetOpacity() : 1.f;
        kit::rect(ui, bounds, 18.f, kit::fade(P.surfaceContainer, 0.85f * op), 1.f,
                  kit::fade(P.outlineVariant, 0.45f));

        WeatherData w;
        std::string err;
        {
            std::lock_guard<std::mutex> lk(mu_);
            w = data_;
            err = lastError_;
        }

        constexpr float kPad = 16.f;
        const float x = bounds.x + kPad;
        const float y = bounds.y + kPad;
        const float innerW = std::max(80.f, bounds.w - 2 * kPad);

        kit::iconButton(ui, "weather/refresh", bounds.right() - kPad - 28.f, y - 2.f, {
            .icon = "refresh", .size = 28.f, .iconSize = 16.f, .enabled = !fetching_.load(), .tip = "Refresh weather"
        });

        if (!w.valid) {
            kit::glyph(ui, "partly_cloudy_day", x + 16.f, y + 20.f, 28.f, P.primary);
            kit::label(ui, fetching_.load() ? "Updating weather…" : (err.empty() ? "Waiting for location…" : err),
                       {x + 42.f, y + 6.f, innerW - 76.f, 28.f}, kit::type::bodyMedium, P.colorOnSurfaceVariant);
            return;
        }

        kit::glyph(ui, w.icon, x + 18.f, y + 26.f, 34.f, P.primary);
        char tempBuf[32];
        std::snprintf(tempBuf, sizeof tempBuf, "%.0f°", w.tempC);
        kit::label(ui, tempBuf, {x + 52.f, y + 2.f, 96.f, 44.f}, kit::Font{34, 600}, P.colorOnSurface);

        kit::label(ui, w.condition, {x, y + 52.f, innerW, 22.f}, kit::type::titleSmall, P.colorOnSurface);
        kit::label(ui, w.locationLabel.empty() ? "Current location" : w.locationLabel,
                   {x, y + 74.f, innerW, 18.f}, kit::type::bodySmall, P.colorOnSurfaceVariant);

        char metaBuf[96];
        std::snprintf(metaBuf, sizeof metaBuf, "H %.0f° · L %.0f° · Wind %.0f km/h", w.highC, w.lowC, w.windKmh);
        kit::label(ui, metaBuf, {x, bounds.bottom() - kPad - 18.f, innerW, 18.f},
                   kit::type::labelSmall, P.colorOnSurfaceVariant);
    }

    bool handleEvent(const kit::Event &e) override {
        if (e.is("weather/refresh") && !fetching_.load()) {
            nextFetchMs_ = 1;
            if (host_) host_->wake();
            return true;
        }
        return false;
    }

private:
    void startFetch(uint64_t nowMs) {
        if (!host_) return;
        const auto fix = host_->location();
        if (!fix.valid) {
            nextFetchMs_ = nowMs + 15000; // Retry in 15s until location fix arrives
            return;
        }
        if (worker_.joinable()) worker_.join();
        fetching_ = true;
        nextFetchMs_ = nowMs + 30ULL * 60ULL * 1000ULL; // Refresh every 30 minutes
        const std::string label = fix.description.empty() ? "Current location" : fix.description;
        worker_ = std::thread([this, lat = fix.latitude, lon = fix.longitude, label] {
            WeatherData fetched;
            std::string err;
            const bool ok = fetchOpenMeteo(lat, lon, label, fetched, err);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (ok) {
                    data_ = fetched;
                    lastError_.clear();
                    saveCache(fetched);
                } else {
                    lastError_ = err;
                }
            }
            fetching_ = false;
            if (host_) host_->wake();
        });
    }

    void loadCache() {
        if (cachePath_.empty()) return;
        std::ifstream in(cachePath_);
        if (!in) return;
        std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        auto j = stillwater::json::parse(s);
        if (!j.isObject() || j.num("valid") == 0) return;
        std::lock_guard<std::mutex> lk(mu_);
        data_.valid = true;
        data_.tempC = j.num("tempC");
        data_.feelsLikeC = j.num("feelsLikeC");
        data_.windKmh = j.num("windKmh");
        data_.highC = j.num("highC");
        data_.lowC = j.num("lowC");
        data_.wmoCode = int(j.num("wmoCode"));
        data_.isDay = j.num("isDay", 1) != 0;
        data_.locationLabel = j.str("locationLabel");
        auto [cond, icon] = decodeWmo(data_.wmoCode, data_.isDay);
        data_.condition = cond;
        data_.icon = icon;
    }

    void saveCache(const WeatherData &d) {
        if (cachePath_.empty()) return;
        stillwater::json::Value obj;
        obj.kind = stillwater::json::Value::Object;
        auto addNum = [&](const char *k, double v) {
            stillwater::json::Value val;
            val.kind = stillwater::json::Value::Number;
            val.n = v;
            obj.o.emplace_back(k, std::move(val));
        };
        auto addStr = [&](const char *k, const std::string &v) {
            stillwater::json::Value val;
            val.kind = stillwater::json::Value::String;
            val.s = v;
            obj.o.emplace_back(k, std::move(val));
        };
        addNum("valid", d.valid ? 1.0 : 0.0);
        addNum("tempC", d.tempC);
        addNum("feelsLikeC", d.feelsLikeC);
        addNum("windKmh", d.windKmh);
        addNum("highC", d.highC);
        addNum("lowC", d.lowC);
        addNum("wmoCode", double(d.wmoCode));
        addNum("isDay", d.isDay ? 1.0 : 0.0);
        addStr("locationLabel", d.locationLabel);
        std::ofstream out(cachePath_, std::ios::trunc);
        if (out) out << stillwater::json::dump(obj);
    }

    std::string cachePath_;
    std::mutex mu_;
    WeatherData data_;
    std::string lastError_;
    std::atomic<bool> fetching_{false};
    uint64_t nextFetchMs_ = 0;
    std::thread worker_;
};

} // namespace stillwater::sdk

STILLWATER_DESKTOP_WIDGET_PLUGIN(stillwater::sdk::WeatherDesktopWidget)
