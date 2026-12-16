// A polkit prompt's state (services/polkit_agent.hpp PolkitView) as one JSON line: a person's
// account agent is the polkit authentication agent of their own session and the plugin draws
// the prompt (docs/updates.md, phase 7). POLKIT <base64 of this> one way; the answers come back
// as EVENT:AGENT_POLKIT submit <base64> | cancel | select <index>. Header only: both sides.
#pragma once

#include "services/polkit_agent.hpp"
#include "util/desktop_wire.hpp"
#include "util/json.hpp"

#include <string>

namespace stillwater::polkitwire {

inline std::string encode(const svc::PolkitView &v) {
    using deskwire::flag;
    using deskwire::num;
    using deskwire::str;
    std::string o = "{";
    flag(o, "active", v.active), flag(o, "busy", v.busy), flag(o, "echo", v.echo);
    str(o, "actionId", v.actionId), str(o, "message", v.message), str(o, "prompt", v.prompt), str(o, "errorText", v.errorText),
        str(o, "infoText", v.infoText);
    num(o, "identityIndex", v.identityIndex), num(o, "failures", v.failures), num(o, "scanMisses", v.scanMisses);
    o += "\"identities\":[";
    for (size_t i = 0; i < v.identities.size(); ++i) {
        o += i ? ",{" : "{";
        str(o, "name", v.identities[i].name), str(o, "realName", v.identities[i].realName, false);
        o += '}';
    }
    o += "],\"details\":[";
    for (size_t i = 0; i < v.details.size(); ++i) {
        o += i ? ",{" : "{";
        str(o, "k", v.details[i].first), str(o, "v", v.details[i].second, false);
        o += '}';
    }
    return o + "]}";
}

inline bool decode(const std::string &text, svc::PolkitView &v) {
    const json::Value j = json::parse(text);
    if (!j.isObject()) return false;
    auto b = [&](const char *k) {
        const json::Value *f = j.get(k);
        return f && f->b;
    };
    v = {};
    v.active = b("active"), v.busy = b("busy"), v.echo = b("echo");
    v.actionId = j.str("actionId"), v.message = j.str("message"), v.prompt = j.str("prompt");
    v.errorText = j.str("errorText"), v.infoText = j.str("infoText");
    v.identityIndex = int(j.num("identityIndex")), v.failures = uint32_t(j.num("failures"));
    v.scanMisses = uint32_t(j.num("scanMisses"));  // 0 from an older agent
    if (const json::Value *a = j.get("identities"); a && a->isArray())
        for (const auto &x : a->a) v.identities.push_back({x.str("name"), x.str("realName")});
    if (const json::Value *a = j.get("details"); a && a->isArray())
        for (const auto &x : a->a) v.details.emplace_back(x.str("k"), x.str("v"));
    return true;
}

}  // namespace stillwater::polkitwire
