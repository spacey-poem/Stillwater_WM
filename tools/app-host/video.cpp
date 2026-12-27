#include "video.hpp"
#include "outside.hpp"

#include "util/json.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace swapp {

namespace {

constexpr const char *kDest = "org.myshell.Player";
constexpr const char *kPath = "/org/myshell/Player";
constexpr const char *kIface = "org.myshell.Player";

std::string str(swr_str s) { return s.ptr && s.len ? std::string(s.ptr, s.len) : std::string(); }

std::string lowerAscii(std::string s) {
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isHttpUrl(const std::string &u) {
    return u.rfind("http://", 0) == 0 || u.rfind("https://", 0) == 0;
}

int fail(swr_out *err, const std::string &why) {
    if (err) swr_out_str(err, {why.data(), why.size()});
    return -1;
}

int onPlayerSignal(sd_bus_message *m, void *ud, sd_bus_error *) {
    auto *v = static_cast<Video *>(ud);
    const char *member = sd_bus_message_get_member(m);
    if (!member) return 0;
    const char *owner = nullptr;
    if (sd_bus_message_read_basic(m, 's', &owner) < 0 || !owner) return 0;
    if (std::strcmp(member, "PositionChanged") == 0 || std::strcmp(member, "DurationChanged") == 0) {
        double d = 0;
        if (sd_bus_message_read_basic(m, 'd', &d) >= 0) v->onSignal(member, owner, d, 0, nullptr, nullptr);
    } else if (std::strcmp(member, "PausedChanged") == 0 || std::strcmp(member, "FullscreenChanged") == 0) {
        int b = 0;
        if (sd_bus_message_read_basic(m, 'b', &b) >= 0) v->onSignal(member, owner, 0, b, nullptr, nullptr);
    } else if (std::strcmp(member, "Closed") == 0) {
        const char *reason = nullptr;
        if (sd_bus_message_read_basic(m, 's', &reason) >= 0) v->onSignal(member, owner, 0, 0, reason, nullptr);
    } else if (std::strcmp(member, "Action") == 0) {
        const char *name = nullptr, *arg = nullptr;
        if (sd_bus_message_read(m, "ss", &name, &arg) >= 0) v->onSignal(member, owner, 0, 0, name, arg);
    } else {
        v->onSignal(member, owner, 0, 0, nullptr, nullptr);
    }
    return 0;
}

// Open's answer: an error means that there is no player (its package is turned off, it didn't start).
int onOpened(sd_bus_message *m, void *ud, sd_bus_error *) {
    if (sd_bus_message_is_method_error(m, nullptr)) static_cast<Video *>(ud)->onGone(true);
    return 0;
}

int onNameOwner(sd_bus_message *m, void *ud, sd_bus_error *) {
    const char *name = nullptr, *was = nullptr, *now = nullptr;
    if (sd_bus_message_read(m, "sss", &name, &was, &now) >= 0 && was && *was && now && !*now) static_cast<Video *>(ud)->onGone(false);
    return 0;
}

}  // namespace

Video::Video(const stillwater::plugins::Manifest &m, const Outside &outside)
    : outside_(outside)
    , pkgId_(m.id)
    , identity_(m.name.empty() ? m.id : m.name)
    , appId_(m.apps.empty() ? m.id : "sw." + m.id + "." + m.apps[0].id) {}

Video::~Video() {
    if (open_ && bus_) sendSimple("Close");
    clearRuntimeFiles();
    if (slot_) sd_bus_slot_unref(slot_);
    if (names_) sd_bus_slot_unref(names_);
    if (bus_) sd_bus_unref(bus_);
}

std::string Video::runtimeDir() const {
    const char *xdg = std::getenv("XDG_RUNTIME_DIR");
    std::string base = (xdg && *xdg) ? xdg : "/tmp";
    return base + "/stillwater/video/" + pkgId_;
}

void Video::clearRuntimeFiles() {
    std::error_code ec;
    std::filesystem::remove_all(runtimeDir(), ec);
}

bool Video::ensureBus(std::string &err) {
    if (bus_) return true;
    if (sd_bus_open_user(&bus_) < 0) {
        bus_ = nullptr;
        err = "cannot connect to session D-Bus";
        return false;
    }
    const char *u = nullptr;
    if (sd_bus_get_unique_name(bus_, &u) >= 0 && u) unique_ = u;
    const std::string match = std::string("type='signal',sender='") + kDest + "',path='" + kPath + "',interface='" + kIface + "'";
    sd_bus_add_match(bus_, &slot_, match.c_str(), onPlayerSignal, this);
    const std::string names = std::string("type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='") + kDest + "'";
    sd_bus_add_match(bus_, &names_, names.c_str(), onNameOwner, this);
    return true;
}

int Video::fd() const {
    return bus_ ? sd_bus_get_fd(bus_) : -1;
}

int Video::timeoutMs() const {
    if (!bus_) return -1;
    uint64_t usec = UINT64_MAX;
    if (sd_bus_get_timeout(bus_, &usec) < 0 || usec == UINT64_MAX) return -1;
    return int(std::min<uint64_t>(usec / 1000, 1000));
}

void Video::dispatch() {
    if (!bus_) return;
    while (sd_bus_process(bus_, nullptr) > 0) {}
}

void Video::onSignal(const char *member, const char *owner, double d, int32_t b, const char *s1, const char *s2) {
    if (!owner || unique_.empty() || unique_ != owner) return;
    if (std::strcmp(member, "PositionChanged") == 0) {
        position_ = d;
    } else if (std::strcmp(member, "DurationChanged") == 0) {
        duration_ = d;
        events_.status = true;
        events_.statusSerial = ++serial_;
    } else if (std::strcmp(member, "PausedChanged") == 0) {
        paused_ = b != 0;
        events_.status = true;
        events_.statusSerial = ++serial_;
    } else if (std::strcmp(member, "FullscreenChanged") == 0) {
        fullscreen_ = b != 0;
        events_.status = true;
        events_.statusSerial = ++serial_;
    } else if (std::strcmp(member, "Loaded") == 0) {
        events_.status = true;
        events_.statusSerial = ++serial_;
    } else if (std::strcmp(member, "Ended") == 0) {
        open_ = false;
        events_.ended = true;
    } else if (std::strcmp(member, "Failed") == 0) {
        open_ = false;
        events_.failed = true;
    } else if (std::strcmp(member, "Closed") == 0) {
        open_ = false;
        events_.hasClosed = true;
        events_.closedReason = s1 ? s1 : "user";
    } else if (std::strcmp(member, "NextRequested") == 0) {
        events_.next = true;
    } else if (std::strcmp(member, "PreviousRequested") == 0) {
        events_.prev = true;
    } else if (std::strcmp(member, "Action") == 0) {
        events_.actions.emplace_back(s1 ? s1 : "", s2 ? s2 : "");
    }
}

void Video::onGone(bool never) {
    if (!open_) return;
    open_ = false;
    if (never) events_.failed = true;
    else events_.hasClosed = true, events_.closedReason = "crashed";
}

Video::Events Video::takeEvents() {
    Events e = std::move(events_);
    events_ = {};
    return e;
}

bool Video::sendSimple(const char *method, const char *sig, double d, int b) {
    if (!bus_) return false;
    sd_bus_message *m = nullptr;
    if (sd_bus_message_new_method_call(bus_, &m, kDest, kPath, kIface, method) < 0) return false;
    if (!open_) sd_bus_message_set_auto_start(m, 0);  // nothing to steer: no player is started for it
    int r = 0;
    if (sig && std::strcmp(sig, "d") == 0) r = sd_bus_message_append(m, "d", d);
    else if (sig && std::strcmp(sig, "b") == 0) r = sd_bus_message_append(m, "b", b);
    if (r >= 0) r = sd_bus_send(bus_, m, nullptr);
    sd_bus_message_unref(m);
    sd_bus_flush(bus_);
    return r >= 0;
}

int32_t Video::call(const swr_video_call &c, swr_out *err) {
    switch (c.op) {
    case SWR_VIDEO_STATUS:
        if (c.status_out) {
            c.status_out->open = open_ ? 1 : 0;
            c.status_out->paused = paused_ ? 1 : 0;
            c.status_out->fullscreen = fullscreen_ ? 1 : 0;
            c.status_out->position_seconds = position_;
            c.status_out->duration_seconds = duration_;
            c.status_out->volume = volume_;
        }
        return 0;
    case SWR_VIDEO_SET_PAUSED:
        sendSimple("SetPaused", "b", 0, c.flag ? 1 : 0);
        return 0;
    case SWR_VIDEO_SEEK:
        position_ = std::max(0.0, c.seek_seconds);
        sendSimple("Seek", "d", position_, 0);
        return 0;
    case SWR_VIDEO_SET_VOLUME:
        volume_ = std::clamp(c.volume, 0.0f, 100.0f);
        sendSimple("SetVolume", "d", double(volume_), 0);
        return 0;
    case SWR_VIDEO_SET_FULLSCREEN:
        sendSimple("SetFullscreen", "b", 0, c.flag ? 1 : 0);
        return 0;
    case SWR_VIDEO_CLOSE:
        sendSimple("Close");
        open_ = false;
        clearRuntimeFiles();
        return 0;
    case SWR_VIDEO_PLAY: {
        std::string busErr;
        if (!ensureBus(busErr)) return fail(err, busErr);
        const std::string url = str(c.url);
        if (!isHttpUrl(url)) return fail(err, "video url must be http(s)");
        const std::string audioUrl = str(c.audio_url);
        if (!audioUrl.empty() && !isHttpUrl(audioUrl)) return fail(err, "audio url must be http(s)");
        const std::string artUrl = str(c.art_url);
        if (!artUrl.empty() && !isHttpUrl(artUrl)) return fail(err, "art url must be http(s)");

        std::string why;
        if (!outside_.streamAllowed(url, why) || (!audioUrl.empty() && !outside_.streamAllowed(audioUrl, why))) return fail(err, why);

        clearRuntimeFiles();
        std::vector<std::string> mpvOpts;
        // The player is a process of its own; the stream still comes by this app's proxy, which knows its hosts.
        if (const std::string via = outside_.proxyUrl(); !via.empty()) mpvOpts.push_back("http-proxy=" + via);
        mpvOpts.push_back(std::string("hls-bitrate=") + (c.max_bitrate ? std::to_string(c.max_bitrate) : "max"));

        const std::string cookies = str(c.cookies);
        if (!cookies.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(runtimeDir(), ec);
            const std::string cookiePath = runtimeDir() + "/cookies.txt";
            std::ofstream out(cookiePath, std::ios::binary | std::ios::trunc);
            if (out) {
                out.write(cookies.data(), std::streamsize(cookies.size()));
                out.close();
                ::chmod(cookiePath.c_str(), 0600);
                mpvOpts.push_back("cookies=yes");
                mpvOpts.push_back("cookies-file=" + cookiePath);
            }
        }

        std::string httpFields;
        for (size_t i = 0; i < c.n_headers; ++i) {
            const std::string k = str(c.headers[i].key);
            const std::string v = str(c.headers[i].value);
            const std::string lk = lowerAscii(k);
            if (lk == "user-agent") mpvOpts.push_back("user-agent=" + v);
            else if (lk == "referer") mpvOpts.push_back("referrer=" + v);
            else if (lk != "host" && lk != "connection" && !k.empty()) {
                if (!httpFields.empty()) httpFields += ',';
                httpFields += k + ": " + v;
            }
        }
        if (!httpFields.empty()) mpvOpts.push_back("http-header-fields=" + httpFields);

        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_, &m, kDest, kPath, kIface, "Open") < 0)
            return fail(err, "cannot build Open message");
        auto addStr = [&](const char *k, const std::string &v) {
            sd_bus_message_open_container(m, 'e', "sv");
            sd_bus_message_append(m, "s", k);
            sd_bus_message_open_container(m, 'v', "s");
            sd_bus_message_append(m, "s", v.c_str());
            sd_bus_message_close_container(m);
            sd_bus_message_close_container(m);
        };
        auto addDbl = [&](const char *k, double v) {
            sd_bus_message_open_container(m, 'e', "sv");
            sd_bus_message_append(m, "s", k);
            sd_bus_message_open_container(m, 'v', "d");
            sd_bus_message_append(m, "d", v);
            sd_bus_message_close_container(m);
            sd_bus_message_close_container(m);
        };
        auto addBool = [&](const char *k, bool v) {
            sd_bus_message_open_container(m, 'e', "sv");
            sd_bus_message_append(m, "s", k);
            sd_bus_message_open_container(m, 'v', "b");
            sd_bus_message_append(m, "b", v ? 1 : 0);
            sd_bus_message_close_container(m);
            sd_bus_message_close_container(m);
        };

        sd_bus_message_open_container(m, 'a', "{sv}");
        addStr("videoUrl", url);
        if (!audioUrl.empty()) addStr("audioUrl", audioUrl);
        addStr("title", str(c.title));
        addStr("subtitle", str(c.subtitle));
        if (!artUrl.empty()) addStr("thumb", artUrl);
        const std::string ua = str(c.user_agent);
        if (!ua.empty()) addStr("userAgent", ua);
        addStr("appId", appId_);
        addStr("identity", identity_);
        addDbl("start", std::max(0.0, c.start_seconds));
        volume_ = std::clamp(c.volume, 0.0f, 100.0f);
        addDbl("volume", double(volume_));
        paused_ = (c.flag & 1) != 0;
        fullscreen_ = (c.flag & 2) != 0;
        addBool("paused", paused_);
        addBool("fullscreen", fullscreen_);

        sd_bus_message_open_container(m, 'e', "sv");
        sd_bus_message_append(m, "s", "mpvOptions");
        sd_bus_message_open_container(m, 'v', "as");
        sd_bus_message_open_container(m, 'a', "s");
        for (const std::string &opt : mpvOpts) sd_bus_message_append(m, "s", opt.c_str());
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);
        sd_bus_message_close_container(m);

        const int r = sd_bus_call_async(bus_, nullptr, m, onOpened, this, 0);
        sd_bus_message_unref(m);
        sd_bus_flush(bus_);
        if (r < 0) return fail(err, "failed to send Open");
        open_ = true;
        position_ = std::max(0.0, c.start_seconds);
        duration_ = 0.0;
        return 0;
    }
    case SWR_VIDEO_SET_INFO: {
        std::string busErr;
        if (!ensureBus(busErr)) return fail(err, busErr);
        using stillwater::json::Value;
        Value obj;
        obj.kind = Value::Object;
        auto pushStr = [&](Value &o, const char *k, const std::string &v) {
            Value s;
            s.kind = Value::String;
            s.s = v;
            o.o.emplace_back(k, std::move(s));
        };
        const std::string title = str(c.title);
        const std::string sub = str(c.subtitle);
        const std::string art = str(c.art_url);
        if (!title.empty()) pushStr(obj, "heading", title);
        if (!sub.empty()) pushStr(obj, "subtitle", sub);
        if (!art.empty()) pushStr(obj, "art", art);

        const std::string sbUrl = str(c.storyboard_url);
        if (!sbUrl.empty()) {
            Value sb;
            sb.kind = Value::Object;
            pushStr(sb, "url", sbUrl);
            Value hdrs;
            hdrs.kind = Value::Object;
            for (size_t i = 0; i < c.n_headers; ++i)
                pushStr(hdrs, str(c.headers[i].key).c_str(), str(c.headers[i].value));
            sb.o.emplace_back("headers", std::move(hdrs));
            obj.o.emplace_back("storyboards", std::move(sb));
        }

        if (c.n_actions > 0) {
            Value acts;
            acts.kind = Value::Array;
            for (size_t i = 0; i < c.n_actions; ++i) {
                Value a;
                a.kind = Value::Object;
                pushStr(a, "id", str(c.actions[i].id));
                pushStr(a, "icon", str(c.actions[i].icon));
                pushStr(a, "label", str(c.actions[i].label));
                Value chk;
                chk.kind = Value::Bool;
                chk.b = c.actions[i].checked != 0;
                a.o.emplace_back("checked", std::move(chk));
                acts.a.push_back(std::move(a));
            }
            obj.o.emplace_back("actions", std::move(acts));
        }

        if (c.n_subtitles > 0) {
            Value subs;
            subs.kind = Value::Array;
            for (size_t i = 0; i < c.n_subtitles; ++i) {
                std::string subUrl = str(c.subtitles[i].url);
                if (c.subtitles[i].data.ptr && c.subtitles[i].data.len > 0) {
                    std::error_code ec;
                    std::filesystem::create_directories(runtimeDir(), ec);
                    const std::string p = runtimeDir() + "/sub-" + std::to_string(i) + ".srt";
                    std::ofstream out(p, std::ios::binary | std::ios::trunc);
                    if (out) {
                        out.write(reinterpret_cast<const char *>(c.subtitles[i].data.ptr),
                                  std::streamsize(c.subtitles[i].data.len));
                        out.close();
                        subUrl = "file://" + p;
                    }
                }
                if (subUrl.empty()) continue;
                Value item;
                item.kind = Value::Object;
                pushStr(item, "url", subUrl);
                pushStr(item, "name", str(c.subtitles[i].name));
                pushStr(item, "lang", str(c.subtitles[i].lang));
                subs.a.push_back(std::move(item));
            }
            obj.o.emplace_back("subtitles", std::move(subs));
        }

        const std::string jsonStr = stillwater::json::dump(obj);
        sd_bus_message *m = nullptr;
        if (sd_bus_message_new_method_call(bus_, &m, kDest, kPath, kIface, "SetInfo") < 0)
            return fail(err, "cannot build SetInfo message");
        sd_bus_message_append(m, "s", jsonStr.c_str());
        const int r = sd_bus_send(bus_, m, nullptr);
        sd_bus_message_unref(m);
        sd_bus_flush(bus_);
        return r >= 0 ? 0 : fail(err, "failed to send SetInfo");
    }
    default:
        return fail(err, "unknown video op");
    }
}

}  // namespace swapp
