#include "services/accelerometer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <memory>
#include <sstream>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>
#include <vector>

#ifdef MYSHELL_HAVE_SDBUS
#include <systemd/sd-bus.h>
#endif

namespace stillwater::svc::accel {

namespace {

constexpr double kG = 9.81;
constexpr auto kEvery = std::chrono::milliseconds(400), kAgain = std::chrono::milliseconds(200);

std::string line(const std::string &path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    return s;
}

bool number(const std::string &path, double &v) {
    std::istringstream in(line(path));
    in.imbue(std::locale::classic());
    double d = 0;
    if (!(in >> d) || !std::isfinite(d)) return false;
    v = d;
    return true;
}

bool there(const std::string &path) { return ::access(path.c_str(), R_OK) == 0; }

// What udev knows of a device: "E:KEY=value" lines, in a file named by its number or, without one, by its name.
std::string udevSays(const std::string &udev, const std::string &dir, const std::string &id, const std::string &key) {
    std::vector<std::string> files;
    if (const std::string dev = line(dir + "/dev"); !dev.empty()) files.push_back(udev + "/c" + dev);
    files.push_back(udev + "/+iio:" + id);
    for (const auto &path : files) {
        std::ifstream f(path);
        const std::string want = "E:" + key + "=";
        for (std::string l; std::getline(f, l);)
            if (l.rfind(want, 0) == 0) return l.substr(want.size());
    }
    return {};
}

}  // namespace

bool parseMatrix(const std::string &text, double m[3][3]) {
    std::string t = text;
    std::replace_if(t.begin(), t.end(), [](char c) { return c == ',' || c == ';'; }, ' ');
    std::istringstream in(t);
    in.imbue(std::locale::classic());
    double v[9], sum = 0;
    for (double &d : v) {
        if (!(in >> d) || !std::isfinite(d)) return false;
        sum += std::fabs(d);
    }
    if (sum == 0) return false;
    for (int i = 0; i < 9; ++i) m[i / 3][i % 3] = v[i];
    return true;
}

std::optional<Sensor> find(const std::string &devices, const std::string &udev) {
    std::vector<std::string> ids;
    if (DIR *d = ::opendir(devices.c_str())) {
        while (const dirent *e = ::readdir(d))
            if (e->d_name[0] != '.') ids.emplace_back(e->d_name);
        ::closedir(d);
    }
    std::sort(ids.begin(), ids.end());
    std::optional<Sensor> best;
    bool bestNamed = false;
    for (const auto &id : ids) {
        Sensor s;
        s.dir = devices + "/" + id;
        for (int i = 0; i < 3; ++i) {
            const std::string axis = s.dir + "/in_accel_" + char('x' + i);
            // "input" is in m/s2 already.
            if (there(axis + "_raw")) {
                s.file[i] = axis + "_raw";
                if (!number(axis + "_scale", s.scale[i])) number(s.dir + "/in_accel_scale", s.scale[i]);
                if (!number(axis + "_offset", s.offset[i])) number(s.dir + "/in_accel_offset", s.offset[i]);
            } else if (there(axis + "_input")) {
                s.file[i] = axis + "_input";
            }
            s.axes += !s.file[i].empty();
        }
        if (s.axes < 2) continue;
        const std::string label = line(s.dir + "/label"), place = line(s.dir + "/location"), said = udevSays(udev, s.dir, id, "ACCEL_LOCATION");
        if (label == "accel-base" || place == "base" || said == "base") continue;
        const bool known = parseMatrix(udevSays(udev, s.dir, id, "ACCEL_MOUNT_MATRIX"), s.mount) || parseMatrix(line(s.dir + "/in_accel_mount_matrix"), s.mount) ||
                           parseMatrix(line(s.dir + "/in_mount_matrix"), s.mount);
        // Two axes nobody says the place of are the screen's plane, whatever the sensor calls them.
        if (!known && s.axes == 2)
            for (int i = 0; i < 2; ++i)
                if (s.file[i].empty()) std::swap(s.file[i], s.file[2]), std::swap(s.scale[i], s.scale[2]), std::swap(s.offset[i], s.offset[2]);
        s.name = line(s.dir + "/name");
        if (s.name.empty()) s.name = id;
        const bool named = label == "accel-display" || place == "lid" || said == "display";
        if (!best || (named && !bestNamed)) best = s, bestNamed = named;
    }
    return best;
}

bool read(const Sensor &s, double out[3]) {
    double v[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        if (s.file[i].empty()) continue;
        if (!number(s.file[i], v[i])) return false;
        v[i] = (v[i] + s.offset[i]) * s.scale[i];
    }
    for (int i = 0; i < 3; ++i) out[i] = s.mount[i][0] * v[0] + s.mount[i][1] * v[1] + s.mount[i][2] * v[2];
    return true;
}

Side judge(const double v[3], bool third) {
    const double plane = std::hypot(v[0], v[1]), all = third ? std::hypot(plane, v[2]) : plane;
    if (all > 1.5 * kG || (third && all < 0.5 * kG)) return Unsure;  // shaken, dropped
    if (plane < 0.5 * kG) return Unsure;                             // within 30 degrees of flat
    if (std::max(std::fabs(v[0]), std::fabs(v[1])) < 0.82 * plane) return Unsure;  // within 10 degrees of a corner
    // The way the kernel's drivers have it: standing upright y is -1 g.
    if (std::fabs(v[0]) > std::fabs(v[1])) return v[0] > 0 ? LeftUp : RightUp;
    return v[1] > 0 ? BottomUp : TopUp;
}

Side corrected(Side told, int up, bool mirrored) {
    if (told == Unsure) return told;
    return Side(((mirrored ? up - told : told - up) % 4 + 4) % 4);
}

namespace {

// iio-sensor-proxy, asked for the side only. It reads its sensor while somebody has claimed it.
class Proxy {
public:
    ~Proxy() {
#ifdef MYSHELL_HAVE_SDBUS
        sd_bus_flush_close_unref(bus_);  // (which lets go of the sensor)
#endif
    }
    bool open() {
#ifdef MYSHELL_HAVE_SDBUS
        if (sd_bus_open_system(&bus_) < 0) return false;
        sd_bus_set_method_call_timeout(bus_, 1'000'000);
        if (sd_bus_get_name_creds(bus_, kName, 0, nullptr) < 0) return false;  // (asking for more would start it)
        int has = 0;
        return sd_bus_get_property_trivial(bus_, kName, kPath, kName, "HasAccelerometer", nullptr, 'b', &has) >= 0 && has;
#else
        return false;
#endif
    }
    bool claim(bool on) {
#ifdef MYSHELL_HAVE_SDBUS
        if (on == claimed_) return true;
        if (sd_bus_call_method(bus_, kName, kPath, kName, on ? "ClaimAccelerometer" : "ReleaseAccelerometer", nullptr, nullptr, "") < 0) return false;
        claimed_ = on;
#endif
        return true;
    }
    bool side(Side &s) {
#ifdef MYSHELL_HAVE_SDBUS
        char *text = nullptr;
        if (sd_bus_get_property_string(bus_, kName, kPath, kName, "AccelerometerOrientation", nullptr, &text) < 0) return false;
        const std::string t = text ? text : "";
        std::free(text);
        s = t == "normal" ? TopUp : t == "left-up" ? LeftUp : t == "bottom-up" ? BottomUp : t == "right-up" ? RightUp : Unsure;
        return true;
#else
        return false;
#endif
    }

private:
#ifdef MYSHELL_HAVE_SDBUS
    static constexpr const char *kName = "net.hadess.SensorProxy", *kPath = "/net/hadess/SensorProxy";
    sd_bus *bus_ = nullptr;
    bool claimed_ = false;
#endif
};

std::string folder(const char *env, const char *usual) {
    const char *e = std::getenv(env);
    return e && *e ? e : usual;
}

}  // namespace

Reader::Reader() {
    efd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    thread_ = std::thread([this] { run(); });
}

Reader::~Reader() {
    {
        std::lock_guard l(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
    if (efd_ >= 0) ::close(efd_);
}

bool Reader::drain() {
    uint64_t n = 0;
    while (::read(efd_, &n, sizeof n) > 0) {}
    std::lock_guard l(mu_);
    if (posted_ == state_) return false;
    state_ = posted_;
    return true;
}

void Reader::watch(bool on) {
    {
        std::lock_guard l(mu_);
        if (watch_ == on) return;
        watch_ = on;
    }
    cv_.notify_all();
}

void Reader::look() {
    {
        std::lock_guard l(mu_);
        look_ = true;
    }
    cv_.notify_all();
}

void Reader::post(const State &s) {
    {
        std::lock_guard l(mu_);
        if (posted_ == s) return;
        posted_ = s;
    }
    const uint64_t one = 1;
    [[maybe_unused]] const auto n = ::write(efd_, &one, sizeof one);
}

void Reader::run() {
    const std::string devices = folder("STILLWATER_IIO_DEVICES", "/sys/bus/iio/devices"), udev = folder("STILLWATER_UDEV_DATA", "/run/udev/data");
    std::optional<Sensor> sensor;
    std::unique_ptr<Proxy> proxy;
    State now;
    Side seen = Unsure;  // what the last reading said, not yet told: two alike make it so
    int failed = 0;
    const auto useProxy = [&] {
        proxy = std::make_unique<Proxy>();
        if (!proxy->open()) proxy.reset();
        return proxy != nullptr;
    };
    std::unique_lock l(mu_);
    while (!stop_) {
        if (std::exchange(look_, false) && !sensor && !proxy) {
            l.unlock();
            failed = 0;
            sensor = find(devices, udev);
            now = {};
            now.looked = true;
            if (sensor) now.name = sensor->name, now.axes = sensor->axes;
            else if (useProxy()) now.name = "iio-sensor-proxy";
            post(now);
            l.lock();
            continue;
        }
        if (!watch_ || (!sensor && !proxy)) {
            if (now.side != Unsure) {  // what it was isn't what it will be
                now.side = Unsure;
                l.unlock();
                post(now);
                l.lock();
                continue;
            }
            if (proxy) {
                l.unlock();
                proxy->claim(false);
                l.lock();
                if (stop_ || watch_ || look_) continue;
            }
            seen = Unsure;
            cv_.wait(l);
            continue;
        }
        l.unlock();
        Side s = Unsure;
        bool ok = false;
        if (sensor) {
            double v[3];
            ok = read(*sensor, v);
            if (ok) s = judge(v, sensor->axes == 3);
        } else {
            ok = proxy->claim(true) && proxy->side(s);
        }
        failed = ok ? 0 : failed + 1;
        if (failed == 3 && sensor && useProxy()) {  // held by a buffer: whoever does that is the one to ask
            sensor.reset();
            now.name = "iio-sensor-proxy", now.axes = 0;
        } else if (failed >= 10) {  // gone
            sensor.reset(), proxy.reset();
            now = {};
            now.looked = true;
            post(now);
        }
        if (ok && s != Unsure && s == seen) now.side = s, post(now);
        const bool wait = s != Unsure && s != now.side;
        seen = s;
        l.lock();
        if (!stop_ && watch_) cv_.wait_for(l, wait ? kAgain : kEvery);
    }
}

}  // namespace stillwater::svc::accel
