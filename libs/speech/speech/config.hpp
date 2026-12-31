// What the person chose for reading out and dictation (docs/speech.md): Settings > Input > Speech writes it, stillwater-reader and
// stillwater-dictate go by it. ~/.config/stillwater/speech.conf, `key=value` lines:
//   rate= pitch= volume=     -100..100, as Speech Dispatcher takes them (0: its own)
//   voice=                   a voice's name, "": the speech service's default
//   reader=1|0               the screen reader is on from the sign-in on
//   engine=                  dictation: the program that turns sound into words, a path or a name on the PATH
//   model=                   the file with its model
//   agent=1|0                what the web agent asks and answers is read out (docs/web-agent.md "Talking with it")
//   agent_listen=1|0         and after a question the microphone goes on by itself
//   language=                what is spoken, "en"; "auto": the model finds out
#pragma once

#include "util/account.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::speech {

struct Config {
    int rate = 0, pitch = 0, volume = 0;
    std::string voice;
    bool reader = false, agent = false, agentListen = false;
    std::string engine = "whisper-cli", model, language = "auto";
    bool operator==(const Config &) const = default;
};

inline std::string path() { return account::configHome() + "/stillwater/speech.conf"; }

// A value on a line of its own, for a file or a protocol of lines.
inline std::string oneLine(std::string s, size_t most = 1000) {
    s.erase(std::remove_if(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; }), s.end());
    if (s.size() > most) s.resize(most);
    return s;
}

inline Config load(const std::string &file = path()) {
    Config c;
    std::ifstream in(file);
    for (std::string l; std::getline(in, l);) {
        const size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = l.substr(0, eq), v = oneLine(l.substr(eq + 1));
        const auto level = [&] { return std::clamp(std::atoi(v.c_str()), -100, 100); };
        if (k == "rate") c.rate = level();
        else if (k == "pitch") c.pitch = level();
        else if (k == "volume") c.volume = level();
        else if (k == "voice") c.voice = v;
        else if (k == "reader") c.reader = v == "1";
        else if (k == "agent") c.agent = v == "1";
        else if (k == "agent_listen") c.agentListen = v == "1";
        else if (k == "engine") c.engine = v;
        else if (k == "model") c.model = v;
        else if (k == "language") c.language = v;
    }
    return c;
}

inline bool save(const Config &c, const std::string &file = path()) {
    ::mkdir(file.substr(0, file.rfind('/')).c_str(), 0755);
    const std::string tmp = file + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << "rate=" << c.rate << "\npitch=" << c.pitch << "\nvolume=" << c.volume << "\nvoice=" << oneLine(c.voice) << "\nreader=" << (c.reader ? 1 : 0) << "\nagent=" << (c.agent ? 1 : 0) << "\nagent_listen=" << (c.agentListen ? 1 : 0) << "\nengine=" << oneLine(c.engine)
            << "\nmodel=" << oneLine(c.model) << "\nlanguage=" << oneLine(c.language) << "\n";
        if (!out.flush()) return ::unlink(tmp.c_str()), false;
    }
    return std::rename(tmp.c_str(), file.c_str()) == 0;
}

// Where a program is: a path as it is, a name on the PATH; "" if it can't be run.
inline std::string programAt(const std::string &name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    const char *p = std::getenv("PATH");
    std::string dirs = p ? p : "/usr/local/bin:/usr/bin";
    for (size_t at = 0; at <= dirs.size();) {
        const size_t end = std::min(dirs.find(':', at), dirs.size());
        const std::string f = dirs.substr(at, end - at) + "/" + name;
        if (end > at && ::access(f.c_str(), X_OK) == 0) return f;
        at = end + 1;
    }
    return {};
}

}  // namespace stillwater::speech
