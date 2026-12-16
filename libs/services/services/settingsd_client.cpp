#include "services/settingsd_client.hpp"

#include "util/json.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <ctime>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::settingsd {

namespace {

constexpr uint64_t kRetryMs = 2000;

uint64_t nowMono() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec / 1000000);
}

std::string socketPath() {
    if (const char *e = std::getenv("MYSHELL_SETTINGS_SOCKET"); e && *e) return e;
    const char *dir = std::getenv("XDG_RUNTIME_DIR");
    return std::string(dir && *dir ? dir : "/tmp") + "/myshell-settings.sock";
}

// The protocol's rest-of-line unescaping (\\ \n \r \s; \0 = empty).
std::string unescape(const std::string &s) {
    if (s == "\\0") return {};
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) {
            o += s[i];
            continue;
        }
        switch (const char e = s[++i]) {
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 's': o += ' '; break;
        case '0': break;
        default: o += e; break;  // \\ and anything unknown
        }
    }
    return o;
}

std::string formatSeconds(int s) {
    if (s <= 0) return "Never";
    if (s < 60) return std::to_string(s) + " sec";
    if (s % 3600 == 0) return std::to_string(s / 3600) + " h";
    if (s % 60 == 0) return std::to_string(s / 60) + " min";
    return std::to_string(s / 60) + "m " + std::to_string(s % 60) + "s";
}

bool boolOf(const stillwater::json::Value &o, const char *key, bool fallback) {
    const auto *v = o.get(key);
    return v && v->kind == stillwater::json::Value::Bool ? v->b : fallback;
}

}  // namespace

std::string TimerSetting::label(int value) const {
    for (const auto &o : options)
        if (o.value == value) return o.label;
    return formatSeconds(value);
}

const TimerSetting *TimersState::setting(const std::string &key) const {
    for (const auto &s : catalog)
        if (s.key == key) return &s;
    return nullptr;
}

const TimerRun *TimersState::timerFor(const std::string &key) const {
    for (const auto &t : timers)
        if (t.key == key) return &t;
    return nullptr;
}

TimerSlot timerSlot(const TimersState &s, const std::string &key) {
    TimerSlot t;
    t.key = key;
    const TimerSetting *set = s.setting(key);
    t.label = set ? set->name : key;
    t.available = s.connected && set;
    if (!t.available) {
        t.note = "Setting timers need myshell-settingsd (the core session)";
        return t;
    }
    if (const TimerRun *run = s.timerFor(key)) {
        t.active = true;
        t.badgeText = "Until " + run->endLabel;
        t.note = run->valueLabel + " until " + run->endLabel + ", then " + run->restoreLabel;
    } else {
        t.note = "Change " + t.label + " for a while, then put it back";
    }
    return t;
}

bool parseTimersState(const std::string &json, TimersState &out) {
    using stillwater::json::Value;
    const Value root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    TimersState s;
    s.connected = true;
    if (const Value *c = root.get("catalog"); c && c->isArray())
        for (const Value &o : c->a) {
            TimerSetting t;
            t.key = o.str("key");
            t.name = o.str("name");
            t.category = o.str("category");
            t.icon = o.str("icon");
            t.description = o.str("description");
            t.currentLabel = o.str("currentLabel");
            t.timerId = o.str("timerId");
            t.suggested = int(o.num("suggested"));
            if (const Value *cur = o.get("current"); cur && cur->kind == Value::Number) t.current = int(cur->n);
            if (const Value *opts = o.get("options"); opts && opts->isArray())
                for (const Value &op : opts->a) t.options.push_back({int(op.num("value")), op.str("label")});
            if (!t.key.empty()) s.catalog.push_back(std::move(t));
        }
    if (const Value *ts = root.get("timers"); ts && ts->isArray())
        for (const Value &o : ts->a) {
            TimerRun t;
            t.id = o.str("id");
            t.key = o.str("key");
            t.name = o.str("name");
            t.icon = o.str("icon");
            t.valueLabel = o.str("valueLabel");
            t.restoreLabel = o.str("restoreLabel");
            t.endLabel = o.str("endLabel");
            t.scheduleId = o.str("scheduleId");
            t.value = int(o.num("value"));
            t.startMs = int64_t(o.num("startMs"));
            t.endMs = int64_t(o.num("endMs"));
            if (!t.id.empty()) s.timers.push_back(std::move(t));
        }
    if (const Value *ss = root.get("schedules"); ss && ss->isArray())
        for (const Value &o : ss->a) {
            TimerSchedule t;
            t.id = o.str("id");
            t.key = o.str("key");
            t.name = o.str("name");
            t.icon = o.str("icon");
            t.valueLabel = o.str("valueLabel");
            t.summary = o.str("summary");
            t.nextLabel = o.str("nextLabel");
            t.value = int(o.num("value"));
            t.days = int(o.num("days", 127));
            t.startMin = int(o.num("startMin"));
            t.durationMin = int(o.num("durationMin", 60));
            t.enabled = boolOf(o, "enabled", true);
            t.active = boolOf(o, "active", false);
            t.skipped = boolOf(o, "skipped", false);
            if (!t.id.empty()) s.schedules.push_back(std::move(t));
        }
    out = std::move(s);
    return true;
}

bool parseStartupState(const std::string &json, StartupState &out) {
    using stillwater::json::Value;
    const Value root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    StartupState s;
    s.connected = true;
    if (const Value *es = root.get("entries"); es && es->isArray())
        for (const Value &o : es->a) {
            StartupEntry e;
            e.id = o.str("id");
            e.title = o.str("title");
            e.description = o.str("description");
            e.icon = o.str("icon");
            e.available = boolOf(o, "available", false);
            e.enabled = boolOf(o, "enabled", false);
            if (!e.id.empty()) s.entries.push_back(std::move(e));
        }
    out = std::move(s);
    return true;
}

bool parseFanState(const std::string &json, FanState &out) {
    using stillwater::json::Value;
    const Value root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    FanState st;
    st.connected = true;
    st.available = (root.get("available") && root.get("available")->kind == Value::Bool) ? root.get("available")->b : false;
    st.lastError = root.str("lastError");
    st.live = (root.get("live") && root.get("live")->kind == Value::Bool) ? root.get("live")->b : false;
    const Value *props = root.get("props");
    if (props && props->isObject()) {
        auto num = [&](const char *k, double fb = 0) {
            const Value *v = props->get(k);
            return v && v->kind == Value::Number ? v->n : fb;
        };
        auto str = [&](const char *k, const std::string &fb = {}) {
            const Value *v = props->get(k);
            return v && v->kind == Value::String ? v->s : fb;
        };
        auto boolean = [&](const char *k, bool fb = false) {
            const Value *v = props->get(k);
            return v && v->kind == Value::Bool ? v->b : fb;
        };
        st.mode = str("Mode");
        st.savedMode = str("SavedMode");
        st.fanStep = int(num("FanStep"));
        st.cpuStep = int(num("CpuStep"));
        st.temperature = num("Temperature", -1);
        st.rpm = num("Rpm");
        st.power = num("Power", -1);
        st.pl1 = num("Pl1");
        st.pl1Default = num("Pl1Default");
        st.targetRpm = num("TargetRpm");
        st.duty = num("Duty");
        st.temperatureLimit = num("TemperatureLimit");
        st.turboEnabled = boolean("TurboEnabled", true);
        st.clampBursts = boolean("ClampBursts");
        st.cpuReleased = boolean("CpuReleased");
        st.tachOk = boolean("TachOk", true);
        st.onAc = boolean("OnAc", true);
        st.lockedOut = boolean("LockedOut");
        st.hysteresis = int(num("Hysteresis", 4));
        st.release = boolean("Release");
        st.learnUntil = num("LearnUntil");
        st.thermald = str("Thermald");
        st.cpuLimitError = str("CpuLimitError");
        // Curve is a string property holding JSON (myshell-fand json.dumps it).
        if (const Value *curve = props->get("Curve"))
            st.curveJson = curve->kind == Value::String ? curve->s : stillwater::json::dump(*curve);
    }
    out = std::move(st);
    return true;
}

bool parseSoundState(const std::string &json, SoundState &out) {
    using stillwater::json::Value;
    const Value root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    SoundState st;
    st.connected = true;
    st.enabled = boolOf(root, "enabled", true);
    st.volumeFeedback = boolOf(root, "volumeFeedback", true);
    st.notificationSounds = boolOf(root, "notificationSounds", true);
    if (const std::string s = root.str("notificationSound"); !s.empty()) st.notificationSound = s;
    if (const std::string t = root.str("theme"); !t.empty()) st.theme = t;
    st.player = root.str("player");
    if (const Value *v = root.get("headsetSinglePressAction"); v && v->kind == Value::Number)
        st.headsetSinglePressAction = int(v->n);
    if (const Value *v = root.get("headsetDoubleClickAction"); v && v->kind == Value::Number)
        st.headsetDoubleClickAction = int(v->n);
    if (const Value *v = root.get("headsetLongPressAction"); v && v->kind == Value::Number)
        st.headsetLongPressAction = int(v->n);
    out = std::move(st);
    return true;
}

bool parseEnergyState(const std::string &json, EnergyState &out) {
    using stillwater::json::Value;
    const Value root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    auto boolean = [](const Value &o, const char *k, bool fb = false) {
        const Value *v = o.get(k);
        return v && v->kind == Value::Bool ? v->b : fb;
    };
    EnergyState st;
    st.connected = true;
    st.available = boolean(root, "available");
    st.status = root.str("status");
    st.trackingEnabled = boolean(root, "trackingEnabled");
    st.trackingActive = boolean(root, "trackingActive");
    st.powerSaver = boolean(root, "powerSaver");
    st.onBattery = boolean(root, "onBattery");
    st.screenOn = boolean(root, "screenOn", true);
    st.batteryWatts = root.num("batteryWatts");
    st.appsWatts = root.num("appsWatts");
    st.unattributedCpuWatts = root.num("unattributedCpuWatts");
    st.screenWatts = root.num("screenWatts");
    st.devicesWatts = root.num("devicesWatts");
    st.remainingHours = root.num("remainingHours");
    st.projectedHours = root.num("projectedHours");
    st.averageWatts = root.num("averageWatts");
    st.sessionHours = root.num("sessionHours");
    if (const Value *m = root.get("model"); m && m->isObject()) {
        EnergyModel &md = st.model;
        md.mode = m->str("mode", "learn");
        md.learnedRegulator = m->num("learnedRegulator");
        md.learnedScreenPerPercent = m->num("learnedScreenPerPercent");
        md.learnedPanel = m->num("learnedPanel");
        md.learnedBaseline = m->num("learnedBaseline");
        md.regulatorSd = m->num("regulatorSd");
        md.screenSd = m->num("screenSd");
        md.panelSd = m->num("panelSd");
        md.baselineSd = m->num("baselineSd");
        md.manualRegulator = m->num("manualRegulator", 1);
        md.manualScreenPerPercent = m->num("manualScreenPerPercent");
        md.manualPanel = m->num("manualPanel");
        md.manualBaseline = m->num("manualBaseline");
        md.samples = int(m->num("samples"));
        md.rmsError = m->num("rmsError");
        md.screenModelled = boolean(*m, "screenModelled");
        md.configPath = m->str("configPath");
        st.screenModelled = md.screenModelled;
    }
    auto rows = [&](const char *key, std::vector<EnergyApp> &list) {
        const Value *a = root.get(key);
        if (!a || !a->isArray()) return;
        for (const auto &o : a->a) {
            if (!o.isObject()) continue;
            EnergyApp e;
            e.key = o.str("key");
            e.name = o.str("name");
            e.iconName = o.str("iconName");
            e.watts = o.num("watts");
            e.cpuWatts = o.num("cpuWatts");
            e.gpuWatts = o.num("gpuWatts");
            e.processCount = int(o.num("processCount"));
            e.energyWh = o.num("energyWh");
            e.share = o.num("share");
            list.push_back(std::move(e));
        }
    };
    rows("apps", st.apps);
    rows("sessionApps", st.sessionApps);
    out = std::move(st);
    return true;
}

bool parseEnergyHistory(const std::string &json, std::vector<EnergyBin> &out) {
    const auto root = stillwater::json::parse(json);
    if (!root.isArray()) return false;
    std::vector<EnergyBin> bins;
    bins.reserve(root.a.size());
    for (const auto &o : root.a) {
        if (!o.isObject()) continue;
        bins.push_back({o.num("t"), int(o.num("minutes")), o.num("battery"), o.num("apps"), o.num("unattributed"),
                        o.num("screen"), o.num("devices")});
    }
    out = std::move(bins);
    return true;
}

SettingsdClient::SettingsdClient(std::string client) : client_(std::move(client)) { connect(); }

SettingsdClient::SettingsdClient(std::string client, Connector connector) : client_(std::move(client)), connector_(std::move(connector)) {
    connect();
}

SettingsdClient::~SettingsdClient() { disconnect(); }

void SettingsdClient::connect() {
    retryAt_ = nowMono() + kRetryMs;
    int fd = connector_ ? connector_() : -2;
    if (fd == -1) return;
    if (fd >= 0) {
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    } else {
        const std::string path = socketPath();
        if (path.size() >= sizeof(sockaddr_un::sun_path)) return;
        fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) return;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
        if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
            ::close(fd);
            return;
        }
    }
    fd_ = fd;
    std::string hello = "HELLO " + client_ + "\nSUBSCRIBE timers\nSUBSCRIBE startup\nSUBSCRIBE fan\nSUBSCRIBE sound\nSUBSCRIBE cleanup\n";
    pending_ = {{}, {}, {}, {}, {}, {}};  // HELLO's and five SUBSCRIBE's answers
    if (wantEnergy_) hello += "SUBSCRIBE energy\n", pending_.push_back({});
    if (::send(fd_, hello.data(), hello.size(), MSG_NOSIGNAL) < 0) disconnect();
}

void SettingsdClient::disconnect() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    in_.clear();
    pending_.clear();
    retryAt_ = nowMono() + kRetryMs;
}

bool SettingsdClient::service() {
    const TimersState before = state_;
    const StartupState startupBefore = startupState_;
    const FanState fanBefore = fanState_;
    const SoundState soundBefore = soundState_;
    const EnergyState energyBefore = energyState_;
    const stillwater::svc::CleanupSnapshot cleanupBefore = cleanupState_;
    const uint64_t historyBefore = historySeq_;
    auto changed = [&] {
        return !(state_ == before) || !(startupState_ == startupBefore) || !(fanState_ == fanBefore) ||
               !(soundState_ == soundBefore) || !(energyState_ == energyBefore) ||
               !(cleanupState_ == cleanupBefore) || historySeq_ != historyBefore;
    };
    if (fd_ < 0) {
        if (nowMono() >= retryAt_) connect();
        if (fd_ < 0) state_.connected = false;
        return changed();
    }
    char buf[65536];
    for (;;) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            disconnect();
            state_ = {};
            startupState_ = {};
            fanState_ = {};
            soundState_ = {};
            energyState_ = {};
            cleanupState_ = {};
            break;
        }
        if (n < 0) break;
        in_.append(buf, size_t(n));
    }
    size_t pos;
    while ((pos = in_.find('\n')) != std::string::npos) {
        const std::string line = in_.substr(0, pos);
        in_.erase(0, pos + 1);
        handle(line);
    }
    if (in_.size() > (8u << 20)) in_.clear();
    return changed();
}

void SettingsdClient::handle(const std::string &line) {
    if (line.rfind("EVENT:STATE timers ", 0) == 0) {
        TimersState next;
        if (parseTimersState(unescape(line.substr(sizeof("EVENT:STATE timers ") - 1)), next)) state_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:STATE startup ", 0) == 0) {
        StartupState next;
        if (parseStartupState(unescape(line.substr(sizeof("EVENT:STATE startup ") - 1)), next)) startupState_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:STATE fan ", 0) == 0) {
        FanState next;
        if (parseFanState(unescape(line.substr(sizeof("EVENT:STATE fan ") - 1)), next)) fanState_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:STATE sound ", 0) == 0) {
        SoundState next;
        if (parseSoundState(unescape(line.substr(sizeof("EVENT:STATE sound ") - 1)), next)) soundState_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:STATE energy ", 0) == 0) {
        EnergyState next;
        if (parseEnergyState(unescape(line.substr(sizeof("EVENT:STATE energy ") - 1)), next)) energyState_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:STATE cleanup ", 0) == 0) {
        stillwater::svc::CleanupSnapshot next;
        if (stillwater::svc::DiskCleanup::fromJson(unescape(line.substr(sizeof("EVENT:STATE cleanup ") - 1)), next))
            cleanupState_ = std::move(next);
        return;
    }
    if (line.rfind("EVENT:", 0) == 0) return;
    // An answer, in the order the commands went out.
    const Pending p = pending_.empty() ? Pending{} : pending_.front();
    if (!pending_.empty()) pending_.pop_front();
    if (line.rfind("ERR", 0) == 0 && !p.what.empty())
        errors_.push_back(p.what + ": " + unescape(line.size() > 4 ? line.substr(4) : std::string("failed")));
    else if (p.history && line.rfind("OK ", 0) == 0) {
        std::vector<EnergyBin> bins;
        if (parseEnergyHistory(unescape(line.substr(3)), bins)) energyHistory_ = std::move(bins), ++historySeq_;
    }
}

bool SettingsdClient::sendLine(const std::string &line, const std::string &what, bool history) {
    if (fd_ < 0) return false;
    if (::send(fd_, line.data(), line.size(), MSG_NOSIGNAL | MSG_DONTWAIT) < 0) {
        disconnect();
        state_ = {};
        startupState_ = {};
        fanState_ = {};
        soundState_ = {};
        energyState_ = {};
        cleanupState_ = {};
        return false;
    }
    pending_.push_back({what, history});
    return true;
}

void SettingsdClient::wantEnergy(bool on) {
    if (on == wantEnergy_) return;
    wantEnergy_ = on;
    if (on) {
        sendLine("SUBSCRIBE energy\n", "");
    } else {
        // UNSUBSCRIBE drops every subscription: take back the others.
        sendLine("UNSUBSCRIBE\n", "");
        sendLine("SUBSCRIBE timers\n", "");
        sendLine("SUBSCRIBE startup\n", "");
        sendLine("SUBSCRIBE fan\n", "");
        sendLine("SUBSCRIBE sound\n", "");
        sendLine("SUBSCRIBE cleanup\n", "");
        energyState_ = {};
    }
}

bool SettingsdClient::energyDo(const std::string &args, const std::string &what) {
    return sendLine("DO energy " + args + "\n", what.empty() ? "Energy" : what);
}

bool SettingsdClient::requestEnergyHistory(int hours, int binMinutes) {
    return sendLine("DO energy history " + std::to_string(hours) + " " + std::to_string(binMinutes) + "\n", "Battery history", true);
}

bool SettingsdClient::set(const std::string &domain, const std::string &key, const std::string &value, const std::string &what) {
    if (key.empty() || key.find_first_of(" \n") != std::string::npos || value.find('\n') != std::string::npos) return false;
    return sendLine("SET " + domain + " " + key + " " + value + "\n", what.empty() ? "Setting" : what);
}

bool SettingsdClient::timersDo(const std::string &args, const std::string &what) {
    return sendLine("DO timers " + args + "\n", what.empty() ? "Timer" : what);
}

bool SettingsdClient::startupDo(const std::string &args, const std::string &what) {
    return sendLine("DO startup " + args + "\n", what.empty() ? "Startup" : what);
}

bool SettingsdClient::fanDo(const std::string &args, const std::string &what) {
    return sendLine("DO fan " + args + "\n", what.empty() ? "Fan" : what);
}

bool SettingsdClient::soundDo(const std::string &args, const std::string &what) {
    return sendLine("DO sound " + args + "\n", what.empty() ? "Sound" : what);
}

bool SettingsdClient::cleanupDo(const std::string &args, const std::string &what) {
    return sendLine("DO cleanup " + args + "\n", what);
}

std::vector<std::string> SettingsdClient::takeErrors() {
    std::vector<std::string> out;
    out.swap(errors_);
    return out;
}

}  // namespace stillwater::settingsd
