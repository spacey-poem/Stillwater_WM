// Which model decides for the agent (docs/web-agent.md): Settings > Automation > Agent writes it, stillwater-web-agent goes by it.
// The sealed setting "agent" (plugins/sealed_settings.hpp: encrypted, for these programs and the interface only), `key=value` lines. Without
// the storage service: ~/.config/stillwater/agent.conf.
//   provider=claude|openai   claude: the `claude` command (Haiku). openai: a server that speaks OpenAI's chat completions
//   url=                     that server's base address, "https://api.openai.com/v1"
//   model=                   the model's name there
//   pictures=1|0             it can be shown pictures
//   history=1|0              what it did is kept for the person (util/agent_history.hpp)
//   background=1|0           stay on the person's workspace instead of switching to the agent's workspace
//   active_profile=N         selected OpenAI-compatible/Gemini profile index (-1: none)
//   profile.N.{name,url,model,pictures}  saved profiles for quick switching (cloud, local, ...)
// The key isn't here: it is sealed by itself, for stillwater-web-agent alone (tools/web-agent/openai.cpp).
#pragma once

#include "plugins/sealed_settings.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace stillwater::agent_model {

inline constexpr int kMaxProfiles = 16;

struct Profile {
    std::string name, url, model;
    bool pictures = true;
    bool operator==(const Profile &) const = default;
};

struct Config {
    std::string provider = "claude", url, model;
    bool pictures = true, history = true, background = false;
    std::vector<Profile> profiles;
    int activeProfile = -1;
    bool operator==(const Config &) const = default;
};

inline std::string path() { return account::configHome() + "/stillwater/agent.conf"; }

struct Server {
    std::string origin;  // "https://api.openai.com", with the port if it isn't the usual one: whose key it is
    std::string host;
    bool https = false, here = false, local = false;  // here: this computer; local: here or own network
};

// "" and `out`, or what is wrong with it. A key and what is on a window go there: encrypted, but for this computer and the local network.
inline std::string readUrl(const std::string &url, Server &out) {
    out = {};
    if (url.empty() || url.size() > 500) return "Enter the server's address.";
    for (const char c : url)
        if ((unsigned char)c <= ' ' || (unsigned char)c >= 0x7f || c == '\\' || c == '"') return "There is a character in it that no address has.";
    std::string u = url;
    const size_t s = u.find("://");
    const std::string scheme = u.substr(0, s == std::string::npos ? 0 : s);
    if (scheme != "https" && scheme != "http") return "It has to begin with https:// (or http:// in your own network).";
    out.https = scheme == "https";
    if (u.find_first_of("?#@", s + 3) != std::string::npos) return "Only the address, without a name, a password or a ? part.";
    std::string at = u.substr(s + 3, u.find('/', s + 3) - s - 3);
    std::transform(at.begin(), at.end(), at.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    std::string port;
    const size_t colon = at.rfind(':'), bracket = at.rfind(']');
    if (colon != std::string::npos && (bracket == std::string::npos || colon > bracket)) port = at.substr(colon + 1), out.host = at.substr(0, colon);
    else out.host = at;
    if (out.host.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos || (colon != std::string::npos && port.empty() && at.back() == ':') ||
        out.host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-_[:]") != std::string::npos)
        return "That is no server's address.";
    out.origin = scheme + "://" + out.host + (port.empty() || port == (out.https ? "443" : "80") ? "" : ":" + port);
    const std::string &h = out.host;
    const auto ends = [&](const std::string &e) { return h.size() > e.size() && h.compare(h.size() - e.size(), e.size(), e) == 0; };
    int a = 0, b = 0, c = 0, d = 0, n = 0;
    const bool v4 = std::sscanf(h.c_str(), "%3d.%3d.%3d.%3d%n", &a, &b, &c, &d, &n) == 4 && size_t(n) == h.size();
    out.here = h == "localhost" || h == "[::1]" || (v4 && a == 127);
    out.local = out.here || (v4 && (a == 10 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168))) || ends(".local") || ends(".lan") || ends(".home.arpa") || ends(".internal") ||
                h.rfind("[fd", 0) == 0;
    if (!out.https && !out.local) return "A server on the internet needs https://.";
    return {};
}

inline bool modelName(const std::string &m) {
    return !m.empty() && m.size() <= 200 && std::all_of(m.begin(), m.end(), [](unsigned char c) { return c > ' ' && c < 0x7f && c != '"' && c != '\\'; });
}

inline std::string cleanName(std::string s) {
    std::erase_if(s, [](unsigned char c) { return c == '\n' || c == '\r'; });
    const size_t a = s.find_first_not_of(' ');
    if (a == std::string::npos) return {};
    s = s.substr(a, s.find_last_not_of(' ') - a + 1);
    if (s.size() > 40) s.resize(40);
    return s;
}

inline std::string defaultName(const Profile &p) {
    Server s;
    if (readUrl(p.url, s).empty()) return s.here ? (p.model.empty() ? std::string("Local") : "Local (" + p.model.substr(0, 20) + ")") : s.host;
    return p.model.empty() ? std::string("Profile") : p.model.substr(0, 24);
}

inline void syncActive(Config &c) {
    if (c.activeProfile >= 0 && c.activeProfile < int(c.profiles.size())) {
        const Profile &p = c.profiles[size_t(c.activeProfile)];
        c.url = p.url, c.model = p.model, c.pictures = p.pictures;
    }
}

// `shut`: why it can't be read now, "" if it could. Nobody may go by the defaults then: they would send what the agent reads elsewhere.
inline Config load(std::string *shut = nullptr, int timeoutMs = 3000) {
    Config c;
    std::string text, why;
    sealed::read("agent", path(), text, why, timeoutMs);
    if (shut) *shut = why;
    std::map<int, Profile> parsed;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = l.substr(0, eq), v = l.substr(eq + 1);
        if (k == "provider") c.provider = v == "openai" ? "openai" : "claude";
        else if (k == "url") c.url = v;
        else if (k == "model") c.model = v;
        else if (k == "pictures") c.pictures = v != "0";
        else if (k == "history") c.history = v != "0";
        else if (k == "background") c.background = v == "1";
        else if (k == "active_profile") c.activeProfile = std::atoi(v.c_str());
        else if (k.rfind("profile.", 0) == 0) {
            const size_t dot = k.find('.', 8);
            if (dot == std::string::npos) continue;
            const int idx = std::atoi(k.c_str() + 8);
            if (idx < 0 || idx >= kMaxProfiles) continue;
            const std::string field = k.substr(dot + 1);
            Profile &p = parsed[idx];
            if (field == "name") p.name = cleanName(v);
            else if (field == "url") p.url = v;
            else if (field == "model") p.model = v;
            else if (field == "pictures") p.pictures = v != "0";
        }
    }
    for (auto &[idx, p] : parsed)
        if (!p.url.empty()) c.profiles.push_back(std::move(p));
    if (c.profiles.empty() && !c.url.empty()) {
        Profile p{"", c.url, c.model, c.pictures};
        p.name = defaultName(p);
        c.profiles.push_back(std::move(p));
        c.activeProfile = 0;
    }
    if (c.activeProfile < 0 || c.activeProfile >= int(c.profiles.size())) c.activeProfile = -1;
    syncActive(c);
    return c;
}

inline bool save(const Config &in, std::string &why) {
    Config c = in;
    if (c.profiles.size() > size_t(kMaxProfiles)) c.profiles.resize(size_t(kMaxProfiles));
    if (c.activeProfile < 0 || c.activeProfile >= int(c.profiles.size())) c.activeProfile = -1;
    syncActive(c);
    std::string out = "provider=" + c.provider + "\nurl=" + c.url + "\nmodel=" + c.model + "\npictures=" + (c.pictures ? "1" : "0") + "\nhistory=" + (c.history ? "1" : "0") +
                      "\nbackground=" + (c.background ? "1" : "0") + "\nactive_profile=" + std::to_string(c.activeProfile) + "\n";
    for (size_t i = 0; i < c.profiles.size(); ++i) {
        const Profile &p = c.profiles[i];
        const std::string pre = "profile." + std::to_string(i) + ".";
        out += pre + "name=" + cleanName(p.name) + "\n" + pre + "url=" + p.url + "\n" + pre + "model=" + p.model + "\n" + pre + "pictures=" + (p.pictures ? "1" : "0") + "\n";
    }
    return sealed::write("agent", path(), out, why);
}

}  // namespace stillwater::agent_model
