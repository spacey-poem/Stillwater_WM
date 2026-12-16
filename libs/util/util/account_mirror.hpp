#pragma once

// The account mirror's shared rules (docs/second-account.md), header-only: the plugin
// (roles/account_agent.cpp) and myshell-account-agent (tools/account-agent) both use them.
//
// The agent, running as another account, sends that account's files over its myshell-wm.sock;
// the plugin keeps them under $XDG_RUNTIME_DIR/myshell-accounts/<uid>/home, laid out as a home,
// and sends its own writes there back. Paths on the wire are relative to the home and must be
// on the allow-list below.
//
//   agent -> plugin   HELLO agent <pid>
//                     FILE <relpath> <base64>      a file, whole (also each change)
//                     FILE_GONE <relpath>
//                     FILES_READY                  the first full pass is done
//   plugin -> agent   EVENT:AGENT_FILE <relpath> <base64>
//                     EVENT:AGENT_FILE_GONE <relpath>
//                     EVENT:AGENT_RESYNC           send everything again (after a plugin reload)
//                     EVENT:AGENT_SPAWN <command>  run `sh -c command` as the account (spawnAs)
//                     EVENT:AGENT_PASTE <token>    its clipboard's text; answered PASTE <token> <base64>
//                     EVENT:AGENT_PUT <rel> <offset> <base64>, EVENT:AGENT_PUT_DONE <rel>
//                                                  a file made for it (screenshot, recording)
//   agent -> plugin   AGENT_HOME <path>            its $HOME (mirror paths in commands become it)
//                     PASTE <token> <base64>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace stillwater::mirror {

// Folders whose plain files are mirrored (not their subfolders unless listed too).
inline constexpr const char *kDirs[] = {
    ".config/stillwater",
    ".config/myshell",
    ".config/MyShell",
    ".local/share/MyShell/TelemetryService",
    ".local/share/MyShell/TelemetryService/clipboard",
    ".local/share/applications",
    // Not the desktop folder or the icons: the agent scans those itself and sends what the UI
    // shows (DESKTOP, ICON, BLOB in tools/account-agent).
};
// Single files outside those folders.
inline constexpr const char *kFiles[] = {
    ".config/user-dirs.dirs",
};
// Larger files are left out (a FILE line is base64, the socket takes 4 MB lines).
inline constexpr size_t kMaxBytes = 2u << 20;

inline bool endsWith(std::string_view s, std::string_view t) {
    return s.size() >= t.size() && s.substr(s.size() - t.size()) == t;
}

// The folder part of rel ("" for none).
inline std::string_view dirOf(std::string_view rel) {
    const size_t slash = rel.rfind('/');
    return slash == std::string_view::npos ? std::string_view() : rel.substr(0, slash);
}

// Logs and locks belong to their writers (settingsd, the old shell), not to the UI.
inline bool skippedName(std::string_view name) {
    return name.empty() || name[0] == '.' || endsWith(name, ".jsonl") || endsWith(name, ".lock") ||
           endsWith(name, ".tmp") || endsWith(name, "~") || name == "netusage.json";
}

inline bool listedDir(std::string_view dir) {
    for (const char *d : kDirs)
        if (dir == d) return true;
    return false;
}

// A relative path the mirror carries: no "..", no absolute path, on the allow-list.
inline bool allowed(std::string_view rel) {
    if (rel.empty() || rel[0] == '/' || rel.find("..") != std::string_view::npos || rel.find('\0') != std::string_view::npos)
        return false;
    for (const char *f : kFiles)
        if (rel == f) return true;
    const std::string_view dir = dirOf(rel);
    return listedDir(dir) && !skippedName(rel.substr(dir.size() + 1));
}

inline std::string base64(std::string_view in) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = uint8_t(in[i]) << 16 | uint8_t(in[i + 1]) << 8 | uint8_t(in[i + 2]);
        out += t[v >> 18];
        out += t[(v >> 12) & 63];
        out += t[(v >> 6) & 63];
        out += t[v & 63];
    }
    if (i < in.size()) {
        uint32_t v = uint8_t(in[i]) << 16;
        if (i + 1 < in.size()) v |= uint8_t(in[i + 1]) << 8;
        out += t[v >> 18];
        out += t[(v >> 12) & 63];
        out += i + 1 < in.size() ? t[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out.empty() ? std::string("=") : out;  // "=" stands for an empty file (a word on the line)
}

// False on a malformed string.
inline bool unbase64(std::string_view in, std::string &out) {
    out.clear();
    if (in == "=") return true;
    if (in.size() % 4) return false;
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.reserve(in.size() / 4 * 3);
    for (size_t i = 0; i < in.size(); i += 4) {
        int v[4];
        for (int k = 0; k < 4; ++k) {
            v[k] = in[i + k] == '=' ? 0 : val(in[i + k]);
            if (v[k] < 0) return false;
        }
        const uint32_t n = uint32_t(v[0]) << 18 | uint32_t(v[1]) << 12 | uint32_t(v[2]) << 6 | uint32_t(v[3]);
        out += char(n >> 16);
        if (in[i + 2] != '=') out += char((n >> 8) & 255);
        if (in[i + 3] != '=') out += char(n & 255);
    }
    return true;
}

}  // namespace stillwater::mirror
