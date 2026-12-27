// "energy": where the battery goes, per app (the shell's EnergyMonitor).
//
// Three sources, none trustworthy alone:
//   - the battery gauge (/sys/class/power_supply/BAT*): the total, the only
//     thing that sees the screen, Wi-Fi and SSD;
//   - Scaphandre (Prometheus text on 127.0.0.1:8089/metrics): RAPL package
//     power, the iGPU's "uncore" domain and per-process CPU share;
//   - the compositor's window list (pid → app_id) to turn processes into apps.
// Each process gets cpu% / 100 * (package - uncore) W * regulator; the iGPU
// is split by each process's GPU engine time from i915's
// /proc/<pid>/fdinfo; what the package doesn't explain is the screen (once
// the model has learned it) and "System & devices". One line a minute on
// battery goes to energy.jsonl (the shell's data folder) and feeds the model
// (svc/energy_model.hpp).
//
// Sampling runs on its own thread (an HTTP scrape and a /proc walk must
// never hold up the daemon's loop): every 5 s while tracking (the
// telemetry:energy/tracking setting, and not in power saver), else the
// battery alone every 20 s. The loop hands it the window list and takes
// back a finished state through an eventfd.
//
// State: { available, status, trackingEnabled, trackingActive, powerSaver,
//   onBattery, screenOn, batteryWatts, chargeWatts, packageWatts, gpuWatts,
//   appsWatts, unattributedCpuWatts, screenWatts, devicesWatts,
//   remainingHours, projectedHours, averageWatts, capacityWh, sessionHours,
//   sessionWh, logPath, apps: [...], sessionApps: [...], model: {...} }
// DO energy tracking on|off | reset | history <hours> <binMinutes>
// DO energy mode learn|manual | manual <reg> <screen/%> <panel> <baseline>
// DO energy adopt | reset-learning
#include "daemon.hpp"
#include "jsonw.hpp"
#include "owners.hpp"
#include "svc/energy_model.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include "services/sdbus.hpp"
#include "util/json.hpp"

#include <curl/curl.h>
#include <dirent.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace settingsd {

namespace {

namespace sdbus = stillwater::svc::sdbus;

constexpr int kPollMs = 5000;
constexpr int kIdlePollMs = 20000;
constexpr double kMaxGapSeconds = 30.0;
constexpr int64_t kMaxLogBytes = 5 * 1024 * 1024;
constexpr int kDrmRescanPolls = 6;

const char *kCpuIdleKey = "_cpu_idle";
const char *kScreenKey = "_screen";
const char *kDevicesKey = "_devices";

double r3(double v) { return std::round(v * 1000) / 1000; }

size_t onCurlData(char *p, size_t size, size_t n, void *ud) {
    static_cast<std::string *>(ud)->append(p, size * n);
    return size * n;
}

std::vector<std::string> listDir(const std::string &dir) {
    std::vector<std::string> out;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (dirent *e = ::readdir(d))
            if (e->d_name[0] != '.') out.emplace_back(e->d_name);
        ::closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// The {k="v",...} labels of a Prometheus line from the '{'; quote-aware
// (Scaphandre's cmdline label may hold braces). The index past the '}'.
size_t parseLabels(const std::string &line, size_t pos, std::unordered_map<std::string, std::string> &out) {
    const size_t n = line.size();
    ++pos;
    while (pos < n && line[pos] != '}') {
        const size_t eq = line.find('=', pos);
        if (eq == std::string::npos || eq + 1 >= n || line[eq + 1] != '"') return n;
        const std::string key = trim(line.substr(pos, eq - pos));
        std::string value;
        size_t i = eq + 2;
        for (; i < n && line[i] != '"'; ++i) {
            if (line[i] == '\\' && i + 1 < n) ++i;
            value += line[i];
        }
        out[key] = value;
        pos = i + 1;
        if (pos < n && line[pos] == ',') ++pos;
    }
    return pos + 1;
}

// The sampler: everything here runs on the energy thread.
class Sampler {
public:
    struct Inputs {
        WindowApps windows;
        WmClient::CoreGpu coreGpu;
        bool tracking = true, powerSaver = false;
        std::deque<std::vector<std::string>> commands;
    };

    Sampler(std::string logPath, std::string modelPath) : logPath_(std::move(logPath)), model_(std::move(modelPath)) {}

    // One poll; returns the interval until the next.
    int poll(Inputs &in) {
        for (auto &c : in.commands) apply(c);
        in.commands.clear();
        tracking_ = in.tracking;
        powerSaver_ = in.powerSaver;
        model_.reloadIfChanged();

        readBattery();
        readScreen();
        double dt = lastMs_ >= 0 ? (monoMs() - lastMs_) / 1000.0 : 0.0;
        if (dt > kMaxGapSeconds) dt = 0;  // a suspend or a stall: integrating across it would invent energy
        lastMs_ = monoMs();

        if (!trackingActive()) {
            available_ = false;
            status_ = powerSaver_ ? "Paused in power saver" : "Per-app tracking is off";
            batteryOnly(dt);
            return kIdlePollMs;
        }
        std::string body, err;
        if (!scrape(body, err)) {
            available_ = false;
            status_ = "Scaphandre unreachable: " + err;
            batteryOnly(dt);
            return kPollMs;
        }
        std::vector<Sample> procs;
        double pkg = 0, uncore = 0;
        parseMetrics(body, procs, pkg, uncore);
        packageW_ = pkg;
        uncoreW_ = std::min(uncore, pkg);
        available_ = true;
        status_.clear();
        attribute(procs, dt, in.windows, in.coreGpu);
        return kPollMs;
    }

    std::string state() const {
        JsonW j;
        j.beginObj().boolean("available", available_).str("status", status_).boolean("trackingEnabled", tracking_)
            .boolean("trackingActive", trackingActive()).boolean("powerSaver", powerSaver_).boolean("onBattery", onBattery_)
            .boolean("screenOn", screenOn_).num("batteryWatts", r3(batteryW_)).num("chargeWatts", r3(chargeW_))
            .num("packageWatts", r3(packageW_)).num("gpuWatts", r3(gpuW_)).num("appsWatts", r3(appsW_))
            .num("unattributedCpuWatts", r3(unattributedW_)).num("screenWatts", r3(screenW_)).num("devicesWatts", r3(devicesW_))
            .num("remainingHours", r3(remainingHours())).num("projectedHours", r3(projectedHours()))
            .num("averageWatts", r3(averageWatts())).num("capacityWh", r3(capacityWh_))
            .num("sessionHours", r3(sessionSeconds_ / 3600.0)).num("sessionWh", r3(sessionWh_)).str("logPath", logPath_);
        j.beginArr("apps");
        for (const auto &a : apps_) {
            j.beginObj().str("key", a.owner.key).str("name", a.owner.name).str("appId", a.owner.appId)
                .str("iconName", a.owner.iconName).num("watts", r3(a.watts)).num("cpuWatts", r3(a.cpuW))
                .num("gpuWatts", r3(a.gpuW)).num("cpuPercent", r3(a.cpu)).num("gpuPercent", r3(a.gpu * 100.0))
                .num("processCount", a.count).endObj();
        }
        j.endArr().beginArr("sessionApps");
        double total = 0;
        for (const auto &[k, e] : session_) total += e.wh;
        std::vector<std::pair<std::string, SessionEntry>> rows(session_.begin(), session_.end());
        std::sort(rows.begin(), rows.end(), [](auto &a, auto &b) { return a.second.wh > b.second.wh; });
        for (const auto &[k, e] : rows) {
            j.beginObj().str("key", k).str("name", e.name).str("appId", e.appId).str("iconName", e.icon)
                .num("energyWh", r3(e.wh)).num("share", total > 0 ? r3(e.wh / total) : 0).endObj();
        }
        j.endArr().raw("model", model_.json()).endObj();
        return j.done();
    }

private:
    struct Sample {
        int pid = 0;
        std::string exe;
        double cpu = 0;
    };
    struct Agg {
        Owner owner;
        double cpu = 0, gpu = 0, watts = 0, cpuW = 0, gpuW = 0;
        int count = 0;
    };
    struct SessionEntry {
        std::string name, appId, icon;
        double wh = 0;
    };
    struct Minute {
        double seconds = 0, batteryWs = 0, packageWs = 0, uncoreWs = 0, screenWs = 0, devicesWs = 0, idleWs = 0, appsWs = 0;
        double brightnessSum = 0, panelOnSum = 0;
        int samples = 0;
        std::map<std::string, double> appWs;
        std::map<std::string, std::string> appNames;
    };

    bool trackingActive() const { return tracking_ && !powerSaver_; }

    void apply(const std::vector<std::string> &c) {
        if (c.empty()) return;
        if (c[0] == "reset") resetSession();
        else if (c[0] == "mode" && c.size() > 1) model_.setMode(c[1]);
        else if (c[0] == "manual" && c.size() > 4)
            model_.setManual(std::atof(c[1].c_str()), std::atof(c[2].c_str()), std::atof(c[3].c_str()), std::atof(c[4].c_str()));
        else if (c[0] == "adopt") model_.adoptLearned();
        else if (c[0] == "reset-learning") model_.resetLearning();
    }

    bool scrape(std::string &body, std::string &err) {
        if (!curl_) curl_ = curl_easy_init();
        if (!curl_) return err = "curl", false;
        curl_easy_reset(curl_);
        curl_easy_setopt(curl_, CURLOPT_URL, envOr("MYSHELL_SCAPHANDRE_URL", "http://127.0.0.1:8089/metrics").c_str());
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT_MS, 3000L);
        curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, onCurlData);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &body);
        const CURLcode r = curl_easy_perform(curl_);
        long code = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &code);
        if (r != CURLE_OK) return err = curl_easy_strerror(r), false;
        if (code != 200) return err = "HTTP " + std::to_string(code), false;
        return true;
    }

    void parseMetrics(const std::string &body, std::vector<Sample> &procs, double &pkg, double &uncore) const {
        static const std::string kSocket = "scaph_socket_power_microwatts";
        static const std::string kDomain = "scaph_domain_power_microwatts";
        static const std::string kCpu = "scaph_process_cpu_usage_percentage";
        size_t i = 0;
        while (i < body.size()) {
            size_t j = body.find('\n', i);
            if (j == std::string::npos) j = body.size();
            const std::string line = body.substr(i, j - i);
            i = j + 1;
            if (line.empty() || line[0] == '#') continue;
            const bool isSocket = line.rfind(kSocket, 0) == 0;
            const bool isDomain = line.rfind(kDomain, 0) == 0;
            const bool isCpu = !isSocket && !isDomain && line.rfind(kCpu, 0) == 0;
            if (!isSocket && !isDomain && !isCpu) continue;
            std::unordered_map<std::string, std::string> labels;
            size_t pos = line.find('{');
            pos = pos != std::string::npos ? parseLabels(line, pos, labels) : line.find(' ');
            if (pos == std::string::npos || pos >= line.size()) continue;
            char *end = nullptr;
            const std::string num = trim(line.substr(pos));
            const double value = std::strtod(num.c_str(), &end);
            if (end == num.c_str()) continue;
            if (isSocket) pkg += value / 1e6;
            else if (isDomain) {
                if (labels["domain_name"] == "uncore") uncore += value / 1e6;
            } else if (value > 0) {
                Sample s;
                s.pid = std::atoi(labels["pid"].c_str());
                s.exe = labels["exe"];
                s.cpu = value;
                if (s.pid > 0) procs.push_back(s);
            }
        }
    }

    void readBattery() {
        const bool was = onBattery_;
        std::string name;
        bool ac = false;
        for (const std::string &e : listDir("/sys/class/power_supply")) {
            const std::string p = "/sys/class/power_supply/" + e + "/";
            const std::string type = lower(readLine(p + "type"));
            if ((type == "mains" || type == "usb") && readLine(p + "online") == "1") ac = true;
            if ((type == "battery" || lower(e).rfind("bat", 0) == 0) && lower(readLine(p + "scope")) != "device" && name.empty())
                name = e;
        }
        if (name.empty()) {
            onBattery_ = false;
            batteryW_ = chargeW_ = 0;
            percent_ = 0;
            return;
        }
        const std::string dir = "/sys/class/power_supply/" + name + "/";
        const std::string status = readLine(dir + "status");
        onBattery_ = status == "Discharging" && !ac;
        percent_ = std::atoi(readLine(dir + "capacity").c_str());
        // This EC has current/voltage/charge, not power/energy: both.
        const std::string pnow = readLine(dir + "power_now");
        double watts = !pnow.empty() ? std::abs(std::atof(pnow.c_str())) / 1e6
                                     : std::abs(std::atof(readLine(dir + "current_now").c_str())) *
                                           std::atof(readLine(dir + "voltage_now").c_str()) / 1e12;
        batteryW_ = onBattery_ ? watts : 0;
        chargeW_ = status == "Charging" ? watts : 0;
        const std::string full = readLine(dir + "energy_full");
        capacityWh_ = !full.empty() ? std::atof(full.c_str()) / 1e6
                                    : std::atof(readLine(dir + "charge_full").c_str()) *
                                          std::atof(readLine(dir + "voltage_min_design").c_str()) / 1e12;
        if (onBattery_ && !was) resetSession();
    }

    void readScreen() {
        if (panelDir_.empty() || !exists(panelDir_)) {
            panelDir_.clear();
            for (const std::string &e : listDir("/sys/class/drm"))
                if (e.find("-eDP-") != std::string::npos || e.find("-LVDS-") != std::string::npos ||
                    e.find("-DSI-") != std::string::npos) {
                    panelDir_ = "/sys/class/drm/" + e;
                    break;
                }
        }
        if (backlightDir_.empty() || !exists(backlightDir_)) {
            const auto bl = listDir("/sys/class/backlight");
            backlightDir_ = bl.empty() ? std::string() : "/sys/class/backlight/" + bl.front();
        }
        bool dark = false;
        if (!panelDir_.empty()) {
            dark |= readLine(panelDir_ + "/dpms") == "Off";
            dark |= readLine(panelDir_ + "/enabled") == "disabled";
        }
        brightness_ = 0;
        if (!backlightDir_.empty()) {
            const std::string blp = readLine(backlightDir_ + "/bl_power");
            dark |= !blp.empty() && blp != "0";
            const double mx = std::atof(readLine(backlightDir_ + "/max_brightness").c_str());
            const double cur = std::atof(readLine(backlightDir_ + "/actual_brightness").c_str());
            brightness_ = mx > 0 ? std::round(cur / mx * 100.0) : 0;
        }
        for (const std::string &lid : listDir("/proc/acpi/button/lid")) {
            const std::string s = readLine("/proc/acpi/button/lid/" + lid + "/state");
            dark |= s.size() >= 6 && s.compare(s.size() - 6, 6, "closed") == 0;
        }
        screenOn_ = !dark;
    }

    void rescanDrmFds() {
        drmFds_.clear();
        for (const std::string &p : listDir("/proc")) {
            const int pid = std::atoi(p.c_str());
            if (pid <= 0) continue;
            const std::string fdDir = "/proc/" + p + "/fd";
            for (const std::string &fd : listDir(fdDir)) {
                char buf[256];
                const ssize_t n = ::readlink((fdDir + "/" + fd).c_str(), buf, sizeof buf - 1);
                if (n > 9 && std::string(buf, size_t(n)).rfind("/dev/dri/", 0) == 0) drmFds_.emplace_back(pid, fd);
            }
        }
    }

    // Engine-busy time per pid since the last poll as a fraction of wall time.
    std::unordered_map<int, double> sampleGpuBusy(double dt) {
        if (++pollsSinceRescan_ >= kDrmRescanPolls) {
            rescanDrmFds();
            pollsSinceRescan_ = 0;
        }
        std::unordered_map<uint64_t, std::pair<int, uint64_t>> clients;
        for (const auto &[pid, fd] : drmFds_) {
            std::ifstream f("/proc/" + std::to_string(pid) + "/fdinfo/" + fd);
            if (!f) continue;
            uint64_t id = 0, ns = 0;
            bool haveId = false;
            std::string line;
            while (std::getline(f, line)) {
                if (line.rfind("drm-client-id:", 0) == 0) {
                    id = std::strtoull(line.c_str() + 14, nullptr, 10);
                    haveId = true;
                } else if (line.rfind("drm-engine-", 0) == 0 && line.rfind("drm-engine-capacity", 0) != 0) {
                    const size_t colon = line.find(':');
                    if (colon != std::string::npos) ns += std::strtoull(line.c_str() + colon + 1, nullptr, 10);
                }
            }
            if (haveId) clients[id] = {pid, ns};
        }
        std::unordered_map<int, double> busy;
        std::unordered_map<uint64_t, uint64_t> next;
        for (const auto &[id, v] : clients) {
            next[id] = v.second;
            auto last = lastClientNs_.find(id);
            if (dt > 0 && last != lastClientNs_.end() && v.second > last->second)
                busy[v.first] += double(v.second - last->second) / (dt * 1e9);
        }
        lastClientNs_ = std::move(next);
        return busy;
    }

    void attribute(const std::vector<Sample> &procs, double dt, const WindowApps &windows, const WmClient::CoreGpu &core) {
        auto gpuBusy = sampleGpuBusy(dt);
        if (core.pid > 0 && !gpuBusy.count(core.pid)) gpuBusy[core.pid] = core.busy;
        std::map<std::string, Agg> byOwner;
        std::map<int, int> ppids;
        double totalCpu = 0, totalGpu = 0;
        std::set<int> seen;
        for (const Sample &s : procs) {
            const Owner o = owners_.forPid(s.pid, s.exe, windows, ppids);
            Agg &a = byOwner[o.key];
            a.owner = o;
            a.cpu += s.cpu;
            const double g = gpuBusy.count(s.pid) ? gpuBusy.at(s.pid) : 0;
            a.gpu += g;
            a.count++;
            totalCpu += s.cpu;
            totalGpu += g;
            seen.insert(s.pid);
        }
        for (const auto &[pid, g] : gpuBusy) {  // GPU clients with no CPU this round
            if (seen.count(pid) || g <= 0) continue;
            const Owner o = owners_.forPid(pid, procExe(pid), windows, ppids);
            Agg &a = byOwner[o.key];
            a.owner = o;
            a.gpu += g;
            a.count++;
            totalGpu += g;
        }
        const double regulator = model_.regulator();
        const double cpuSideW = (packageW_ - uncoreW_) * regulator;
        const double cpuShare = std::min(totalCpu / 100.0, 1.0);
        const double cpuScale = totalCpu > 0 ? cpuShare / (totalCpu / 100.0) : 0.0;
        const double gpuSideW = uncoreW_ * regulator;
        const double gpuShare = std::min(totalGpu, 1.0);
        const double gpuScale = totalGpu > 0 ? gpuShare / totalGpu : 0.0;
        gpuW_ = gpuSideW * gpuShare;
        appsW_ = cpuSideW * cpuShare + gpuW_;
        unattributedW_ = cpuSideW + gpuSideW - appsW_;
        const double brightness = screenOn_ ? brightness_ : 0;
        const double outsideW = onBattery_ ? std::max(0.0, batteryW_ - packageW_ * regulator) : 0.0;
        screenW_ = model_.screenModelled() ? std::min(outsideW, model_.screenWatts(screenOn_, brightness)) : 0.0;
        devicesW_ = outsideW - screenW_;

        apps_.clear();
        for (auto &[k, a] : byOwner) {
            a.cpuW = a.cpu / 100.0 * cpuScale * cpuSideW;
            a.gpuW = a.gpu * gpuScale * gpuSideW;
            a.watts = a.cpuW + a.gpuW;
            apps_.push_back(a);
        }
        std::sort(apps_.begin(), apps_.end(), [](const Agg &a, const Agg &b) { return a.watts > b.watts; });

        if (!onBattery_ || dt <= 0) {
            if (!onBattery_) minute_ = Minute{};
            return;
        }
        for (const Agg &a : apps_) {
            accumulate(a.owner.key, a.owner, a.watts, dt);
            minute_.appWs[a.owner.key] += a.watts * dt;
            minute_.appsWs += a.watts * dt;
            minute_.appNames[a.owner.key] = a.owner.name;
        }
        accumulate(kCpuIdleKey, {kCpuIdleKey, "Unattributed CPU & GPU", {}, {}}, unattributedW_, dt);
        if (screenW_ > 0) accumulate(kScreenKey, {kScreenKey, "Screen", {}, {}}, screenW_, dt);
        accumulate(kDevicesKey, {kDevicesKey, model_.screenModelled() ? "System & devices" : "Screen & devices", {}, {}},
                   devicesW_, dt);
        sessionSeconds_ += dt;
        sessionWh_ += batteryW_ * dt / 3600.0;

        minute_.seconds += dt;
        minute_.batteryWs += batteryW_ * dt;
        minute_.packageWs += packageW_ * dt;
        minute_.uncoreWs += uncoreW_ * dt;
        minute_.screenWs += screenW_ * dt;
        minute_.devicesWs += devicesW_ * dt;
        minute_.idleWs += unattributedW_ * dt;
        minute_.brightnessSum += brightness;
        minute_.panelOnSum += screenOn_ ? 1.0 : 0.0;
        minute_.samples++;
        if (minute_.seconds >= 60.0) {
            appendLog();
            // Skip the first two minutes after unplugging: the gauge is still settling.
            if (minute_.seconds < 90.0 && sessionSeconds_ > 120.0) {
                const double s = minute_.seconds;
                model_.observe(minute_.packageWs / s, minute_.panelOnSum / minute_.samples,
                               minute_.brightnessSum / minute_.samples, minute_.batteryWs / s);
            }
            minute_ = Minute{};
        }
    }

    void batteryOnly(double dt) {
        packageW_ = uncoreW_ = gpuW_ = appsW_ = unattributedW_ = screenW_ = devicesW_ = 0;
        apps_.clear();
        if (onBattery_ && dt > 0) {
            sessionSeconds_ += dt;
            sessionWh_ += batteryW_ * dt / 3600.0;
        }
    }

    void accumulate(const std::string &key, const Owner &o, double watts, double dt) {
        SessionEntry &e = session_[key];
        e.name = o.name;
        e.appId = o.appId;
        e.icon = o.iconName;
        e.wh += watts * dt / 3600.0;
    }

    void resetSession() {
        session_.clear();
        sessionSeconds_ = sessionWh_ = 0;
        minute_ = Minute{};
    }

    double averageWatts() const { return sessionSeconds_ < 60.0 ? 0 : sessionWh_ / (sessionSeconds_ / 3600.0); }
    double remainingHours() const {
        if (!onBattery_) return 0;
        const double drain = averageWatts() > 0 ? averageWatts() : batteryW_;
        return drain > 0 && capacityWh_ > 0 ? capacityWh_ * percent_ / 100.0 / drain : 0;
    }
    double projectedHours() const {
        const double avg = averageWatts();
        return avg > 0 && capacityWh_ > 0 ? capacityWh_ / avg : 0;
    }

    // One line a minute on battery: the minute's averages and its top apps.
    void appendLog() {
        const double s = minute_.seconds;
        if (s <= 0) return;
        std::vector<std::pair<std::string, double>> top(minute_.appWs.begin(), minute_.appWs.end());
        std::sort(top.begin(), top.end(), [](auto &a, auto &b) { return a.second > b.second; });
        JsonW j;
        j.beginObj().str("t", isoNow()).num("s", std::round(s)).num("bat", r3(minute_.batteryWs / s))
            .num("pkg", r3(minute_.packageWs / s)).num("gpu", r3(minute_.uncoreWs / s)).num("screen", r3(minute_.screenWs / s))
            .num("devices", r3(minute_.devicesWs / s)).num("apps_total", r3(minute_.appsWs / s)).num("cpu_idle", r3(minute_.idleWs / s))
            .num("bright", minute_.samples ? std::round(minute_.brightnessSum / minute_.samples) : -1)
            .num("screen_on", minute_.samples ? r3(minute_.panelOnSum / minute_.samples) : -1);
        j.beginArr("apps");
        for (size_t i = 0; i < top.size() && i < 10; ++i)
            j.beginObj().str("n", minute_.appNames[top[i].first]).num("w", r3(top[i].second / s)).endObj();
        j.endArr().endObj();
        mkdirs(dirName(logPath_));
        struct stat st{};
        if (::stat(logPath_.c_str(), &st) == 0 && st.st_size > kMaxLogBytes) ::rename(logPath_.c_str(), (logPath_ + ".1").c_str());
        std::ofstream f(logPath_, std::ios::app);
        f << j.done() << '\n';
    }

    std::string logPath_;
    EnergyModel model_;
    Owners owners_;
    CURL *curl_ = nullptr;
    bool tracking_ = true, powerSaver_ = false, available_ = false, onBattery_ = false, screenOn_ = true;
    std::string status_ = "Waiting for Scaphandre";
    std::string panelDir_, backlightDir_;
    double batteryW_ = 0, chargeW_ = 0, packageW_ = 0, uncoreW_ = 0, gpuW_ = 0, appsW_ = 0, unattributedW_ = 0;
    double screenW_ = 0, devicesW_ = 0, capacityWh_ = 0, brightness_ = 0;
    int percent_ = 0;
    int64_t lastMs_ = -1;
    std::vector<Agg> apps_;
    std::vector<std::pair<int, std::string>> drmFds_;
    std::unordered_map<uint64_t, uint64_t> lastClientNs_;
    int pollsSinceRescan_ = 1 << 20;
    std::map<std::string, SessionEntry> session_;
    double sessionSeconds_ = 0, sessionWh_ = 0;
    Minute minute_;
};

class Energy : public Service {
public:
    explicit Energy(Daemon &d) : Service(d) {}
    ~Energy() override { stop(); }
    const char *name() const override { return "energy"; }

    void start() override {
        logPath_ = telemetryDataDir() + "/energy.jsonl";
        const std::string modelPath = configHome().empty() ? std::string() : configHome() + "/myshell/energy.json";
        in_.tracking = d_.store.getBool("telemetry", "energy/tracking", true);
        d_.store.listen([this](const std::string &dom, const std::string &key, const std::string *v) {
            if (dom != "telemetry" || key != "energy/tracking") return;
            post([&](Sampler::Inputs &in) { in.tracking = v ? parseBool(*v, true) : true; });
        });
        watchPowerProfile();
        outFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (outFd_ < 0) return;
        d_.loop.watch(outFd_, POLLIN, [this](short) {
            uint64_t n;
            while (::read(outFd_, &n, sizeof n) == sizeof n) {}
            {
                std::lock_guard<std::mutex> l(mu_);
                state_ = out_;
            }
            changed();
        });
        // The window list: handed over every 5 s (asking keeps the wm client polling it).
        d_.loop.timer(0, [this] { feedWindows(); });
        d_.loop.timer(kPollMs, [this] { feedWindows(); }, kPollMs);
        thread_ = std::thread([this, modelPath] { run(modelPath); });
    }

    void stop() override {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> l(mu_);
            quit_ = true;
        }
        cv_.notify_all();
        thread_.join();
        if (outFd_ >= 0) ::close(outFd_);
        outFd_ = -1;
    }

    std::string state() const override {
        std::lock_guard<std::mutex> l(mu_);
        return state_.empty() ? std::string("{\"available\":false,\"status\":\"Starting\"}") : state_;
    }

    bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) override {
        if (verb == "tracking")
            return d_.store.set("telemetry", "energy/tracking", parseBool(args, true) ? "true" : "false", &err);
        if (verb == "history") {
            const auto p = splitOn(args, ' ');
            reply = history(p.size() > 0 ? std::atoi(p[0].c_str()) : 24, p.size() > 1 ? std::atoi(p[1].c_str()) : 60);
            return true;
        }
        std::vector<std::string> cmd{verb};
        for (const std::string &a : splitOn(args, ' ')) cmd.push_back(a);
        if (verb == "reset" || verb == "adopt" || verb == "reset-learning" || (verb == "mode" && cmd.size() == 2) ||
            (verb == "manual" && cmd.size() == 5)) {
            post([&](Sampler::Inputs &in) { in.commands.push_back(cmd); }, true);
            return true;
        }
        err = "unknown verb (tracking|reset|history|mode|manual|adopt|reset-learning)";
        return false;
    }

private:
    template <class F>
    void post(F fn, bool wakeNow = false) {
        {
            std::lock_guard<std::mutex> l(mu_);
            fn(in_);
            if (wakeNow) wake_ = true;
        }
        if (wakeNow) cv_.notify_all();
    }

    void feedWindows() {
        if (!d_.wm) return;
        WindowApps w = d_.wm->windowApps();
        post([&, gpu = d_.wm->coreGpu()](Sampler::Inputs &in) {
            in.windows = std::move(w);
            in.coreGpu = gpu;
        });
    }

    void watchPowerProfile() {
        if (!d_.system || !*d_.system) return;
        auto apply = [this](const std::string &profile) {
            post([&](Sampler::Inputs &in) { in.powerSaver = profile == "power-saver"; }, true);
        };
        // power-profiles-daemon (or tuned-ppd) under either name.
        for (const char *svc : {"net.hadess.PowerProfiles", "org.freedesktop.UPower.PowerProfiles"}) {
            const std::string path = std::string("/") + svc;
            std::string p = path;
            for (char &c : p) if (c == '.') c = '/';
            sdbus::Var v;
            if (sdbus::get(d_.system->get(), svc, p.c_str(), svc, "ActiveProfile", v)) apply(v.s);
            const std::string iface = svc;
            d_.system->onSignal(svc, p.c_str(), "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                [apply, iface](sd_bus_message *m) {
                                    const char *i = nullptr;
                                    if (sd_bus_message_read(m, "s", &i) < 0 || !i || iface != i) return;
                                    sdbus::readDict(m, [&](const char *n, const sdbus::Var &val) {
                                        if (std::string(n) == "ActiveProfile") apply(val.s);
                                    });
                                });
        }
    }

    void run(const std::string &modelPath) {
        Sampler s(logPath_, modelPath);
        for (;;) {
            Sampler::Inputs in;
            {
                std::lock_guard<std::mutex> l(mu_);
                if (quit_) return;
                in.windows = in_.windows;
                in.tracking = in_.tracking;
                in.powerSaver = in_.powerSaver;
                in.commands.swap(in_.commands);
            }
            const int next = s.poll(in);
            const std::string st = s.state();
            {
                std::lock_guard<std::mutex> l(mu_);
                out_ = st;
            }
            const uint64_t one = 1;
            if (::write(outFd_, &one, sizeof one) < 0) {}
            std::unique_lock<std::mutex> l(mu_);
            cv_.wait_for(l, std::chrono::milliseconds(next), [this] { return quit_ || wake_; });
            wake_ = false;
            if (quit_) return;
        }
    }

    // The per-minute log averaged into bins of binMinutes over the last
    // `hours`, oldest first: [{t (ms, bin start), minutes, battery, apps,
    // unattributed, screen, devices}] in watts.
    std::string history(int hours, int binMinutes) const {
        hours = std::clamp(hours, 1, 24 * 7);
        binMinutes = std::clamp(binMinutes, 1, 24 * 60);
        const int64_t binMs = int64_t(binMinutes) * 60000;
        const int64_t end = (wallMs() / binMs + 1) * binMs;
        const int64_t start = end - int64_t(hours) * 3600000;
        const int nBins = int((end - start) / binMs);
        struct Bin { int minutes = 0; double battery = 0, apps = 0, unattributed = 0, screen = 0, devices = 0; };
        std::vector<Bin> bins(size_t(std::max(nBins, 0)));
        for (const std::string &path : {logPath_ + ".1", logPath_}) {
            std::ifstream f(path);
            std::string line;
            while (std::getline(f, line)) {
                const auto o = stillwater::json::parse(line);
                if (!o.isObject()) continue;
                const int64_t t = parseIsoLocal(o.str("t"));
                if (t < start || t >= end) continue;
                Bin &b = bins[size_t((t - start) / binMs)];
                b.minutes++;
                b.battery += o.num("bat");
                b.unattributed += o.num("cpu_idle");
                b.screen += o.num("screen");
                if (o.get("devices")) b.devices += o.num("devices");
                else {  // before the screen/devices split "screen" held both
                    b.devices += o.num("screen");
                    b.screen -= o.num("screen");
                }
                double apps = o.get("apps_total") ? o.num("apps_total") : -1;
                if (apps < 0) {
                    apps = 0;
                    if (const auto *a = o.get("apps"); a && a->isArray())
                        for (const auto &e : a->a) apps += e.num("w");
                }
                b.apps += apps;
            }
        }
        JsonW j;
        j.beginArr();
        for (int i = 0; i < nBins; ++i) {
            const Bin &b = bins[size_t(i)];
            const double n = b.minutes > 0 ? b.minutes : 1;
            j.beginObj().num("t", double(start + i * binMs)).num("minutes", b.minutes).num("battery", r3(b.battery / n))
                .num("apps", r3(b.apps / n)).num("unattributed", r3(b.unattributed / n)).num("screen", r3(b.screen / n))
                .num("devices", r3(b.devices / n)).endObj();
        }
        j.endArr();
        return j.done();
    }

    std::string logPath_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    Sampler::Inputs in_;
    std::string out_, state_;
    bool quit_ = false, wake_ = false;
    int outFd_ = -1;
    std::thread thread_;
};

}  // namespace

std::unique_ptr<Service> makeEnergy(Daemon &d) { return std::make_unique<Energy>(d); }

}  // namespace settingsd
