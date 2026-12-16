#pragma once

// A notification (services/notify_daemon.hpp's Note) as one line of JSON, header-only: the
// account agent (tools/account-agent) serves org.freedesktop.Notifications on its account's bus
// and sends each one to the plugin this way (docs/second-account.md, step 4).
//
//   agent -> plugin   NOTE <json>            a Notify (the agent's daemon allocated the id)
//                     NOTE_CLOSE <id>        the app's CloseNotification
//                     NOTE_READY             its daemon owns the name
//   plugin -> agent   EVENT:AGENT_NOTE_START <lastId> <alive id>...   start the daemon
//                     EVENT:AGENT_NOTE_ALIVE <id> <0|1>                remember / forget
//                     EVENT:AGENT_NOTE_CLOSED <id> <reason>            NotificationClosed
//                     EVENT:AGENT_NOTE_ACTION <id> <key>               ActionInvoked

#include "services/notify_daemon.hpp"
#include "util/account_mirror.hpp"
#include "util/json.hpp"

#include <string>

namespace stillwater::notewire {

inline std::string encode(const svc::Note &n) {
    namespace j = stillwater::json;
    std::string o = "{";
    auto s = [&](const char *k, const std::string &v) { o += j::quote(k) + ":" + j::quote(v) + ","; };
    auto i = [&](const char *k, double v) { o += j::quote(k) + ":" + j::number(v) + ","; };
    i("id", n.id);
    s("app", n.appName);
    s("summary", n.summary);
    s("body", n.body);
    s("icon", n.appIcon);
    s("imagePath", n.imagePath);
    s("category", n.category);
    s("soundFile", n.soundFile);
    s("soundName", n.soundName);
    s("desktop", n.desktopEntry);
    i("suppressSound", n.suppressSound);
    i("transient", n.transient);
    i("resident", n.resident);
    i("urgency", n.urgency);
    i("expire", n.expire);
    i("replaces", n.replaces);
    o += "\"actions\":[";
    for (size_t k = 0; k < n.actions.size(); ++k)
        o += (k ? "," : "") + j::quote(n.actions[k].key) + "," + j::quote(n.actions[k].text);
    o += "]";
    if (n.image.valid()) {
        o += ",\"image\":{";
        o += "\"w\":" + j::number(n.image.width) + ",\"h\":" + j::number(n.image.height) + ",\"stride\":" + j::number(n.image.stride) +
             ",\"bits\":" + j::number(n.image.bits) + ",\"ch\":" + j::number(n.image.channels) + ",\"alpha\":" + j::number(n.image.alpha) +
             ",\"data\":" + j::quote(mirror::base64(std::string_view(reinterpret_cast<const char *>(n.image.data.data()), n.image.data.size()))) + "}";
    }
    return o + "}";
}

inline bool decode(std::string_view text, svc::Note &n) {
    const json::Value v = json::parse(text);
    if (!v.isObject()) return false;
    n = svc::Note{};
    n.id = uint32_t(v.num("id"));
    n.appName = v.str("app");
    n.summary = v.str("summary");
    n.body = v.str("body");
    n.appIcon = v.str("icon");
    n.imagePath = v.str("imagePath");
    n.category = v.str("category");
    n.soundFile = v.str("soundFile");
    n.soundName = v.str("soundName");
    n.desktopEntry = v.str("desktop");
    n.suppressSound = v.num("suppressSound") != 0;
    n.transient = v.num("transient") != 0;
    n.resident = v.num("resident") != 0;
    n.urgency = int(v.num("urgency", 1));
    n.expire = int(v.num("expire", -1));
    n.replaces = v.num("replaces") != 0;
    if (const json::Value *a = v.get("actions"); a && a->isArray())
        for (size_t k = 0; k + 1 < a->a.size(); k += 2) n.actions.push_back({a->a[k].s, a->a[k + 1].s});
    if (const json::Value *im = v.get("image"); im && im->isObject()) {
        std::string raw;
        if (mirror::unbase64(im->str("data"), raw)) {
            n.image.width = int(im->num("w"));
            n.image.height = int(im->num("h"));
            n.image.stride = int(im->num("stride"));
            n.image.bits = int(im->num("bits", 8));
            n.image.channels = int(im->num("ch"));
            n.image.alpha = im->num("alpha") != 0;
            n.image.data.assign(raw.begin(), raw.end());
        }
    }
    return n.id != 0;
}

}  // namespace stillwater::notewire
