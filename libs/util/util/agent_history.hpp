// What the agent did, kept for the person (docs/web-agent.md "The history"): stillwater-web-agent writes it, Settings > Automation > Agent shows it.
// A sealed setting a task, "agent-history/<unix ms>-<pid>.jsonl" (plugins/sealed_settings.hpp: encrypted, for these two programs only; without the storage
// service files in $XDG_STATE_HOME/stillwater/agent, 0600), a line a thing, written as it happens:
//   {"k":"begin","task":...,"app":...,"model":...}      app: a desktop id; "": the browser in a sandbox
//   {"k":"ready","name":...,"start":URL,"pictures":b}   allowed; name: the app's
//   {"k":"step","at":ms,"act":"click",...}              what it did (Step, below), and the text that was new to it
//   ... act "ask" (text: its question, came: the answer), "hand" (the window was the person's), "reply" (text: what they said to its answer)
//   {"k":"end","how":...,"answer":...}                  done | person (they have to go on) | no (didn't get there) | stopped
// No "end", or a step after it (a reply): it is still at it, or was killed. Kept for 30 days, the last 50. Of a page that asks for a password or a card neither what it read
// nor what it typed is kept; of pictures only that it saw one.
#pragma once

#include "plugins/sealed_settings.hpp"
#include "util/account.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <sstream>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace stillwater::agent_history {

constexpr size_t kMost = 50;
constexpr int64_t kKeepMs = 30ll * 24 * 3600 * 1000, kLongestMs = 90ll * 60 * 1000;  // (15 minutes of work, and the person's answers)

inline sealed::Shelf shelf() { return {"agent-history/", account::stateHome() + "/stillwater/agent", ".jsonl", "agent-history"}; }

inline int64_t nowMs() {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    return int64_t(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// One line of at most `most` bytes, whole characters.
inline std::string cut(std::string s, size_t most) {
    for (char &c : s)
        if ((unsigned char)c < 0x20 || c == 0x7f) c = ' ';
    if (s.size() <= most) return s;
    while (most && ((unsigned char)s[most] & 0xc0) == 0x80) --most;
    return s.substr(0, most) + "\u2026";
}

struct Step {
    int64_t at = 0;
    std::string act, on, text, key, note, came, asked, refused, title;  // on: the words of the thing it is about; asked: what the person was asked, and allowed
    double pages = 0;
    bool secret = false, picture = false;  // (switch, launch, close: on is the app, text the address a browser began at)
    std::vector<std::string> read;  // the text that was new to it
};

struct Task {
    std::string file;  // its name in the folder
    int64_t at = 0, end = 0;
    std::string task, app, name, model, start, how, answer, evidence;
    bool ready = false, pictures = false, found = true, running = false;
    int acts = 0;
    std::vector<Step> steps;  // only when asked for
};

// "<ms>-<pid>.jsonl", nothing else: these names come back as a control's id, and are removed by it.
inline bool isName(const std::string &n, int64_t *at = nullptr, long *pid = nullptr) {
    const size_t dash = n.find('-'), dot = n.find(".jsonl");
    if (dash == std::string::npos || dot == std::string::npos || dash < 10 || dash > 15 || dot < dash + 2 || dot > dash + 9 || dot + 6 != n.size()) return false;
    for (size_t i = 0; i < dot; ++i)
        if (i != dash && (n[i] < '0' || n[i] > '9')) return false;
    if (at) *at = std::atoll(n.c_str());
    if (pid) *pid = std::atol(n.c_str() + dash + 1);
    return true;
}

// Newest first; `stamp`: changes with any of them. `why`: they can't be read now.
inline std::vector<std::string> names(std::string *stamp = nullptr, std::string *why = nullptr) {
    std::vector<std::string> out;
    std::string no;
    for (const auto &[n, size] : shelf().list(no))
        if (isName(n)) {
            out.push_back(n);
            if (stamp) *stamp += n + " " + std::to_string(size) + "\n";
        }
    if (why) *why = no;
    std::sort(out.begin(), out.end(), std::greater<>());
    return out;
}

inline bool forget(const std::string &name) { return isName(name) && shelf().drop(name); }

inline void prune(int64_t now = nowMs()) {
    size_t n = 0;
    for (const std::string &f : names()) {
        int64_t at = 0;
        isName(f, &at);
        if (++n > kMost || now - at > kKeepMs) forget(f);
    }
}

inline bool load(const std::string &name, Task &t, bool steps) {
    long pid = 0;
    t = {};
    if (!isName(name, &t.at, &pid)) return false;
    std::string all;
    if (shelf().read(name, all) != sealed::Got::Ok) return false;
    std::istringstream in(all);
    t.file = name;
    const auto yes = [](const json::Value &v, const char *k, bool otherwise = false) {
        const json::Value *b = v.get(k);
        return b && b->kind == json::Value::Bool ? b->b : otherwise;
    };
    for (std::string l; std::getline(in, l);) {
        if (l.rfind("{\"k\":\"step\"", 0) == 0) {
            if (l.find("\"act\":\"look\"") == std::string::npos && l.find("\"act\":\"reply\"") == std::string::npos) ++t.acts;
            t.how.clear(), t.end = 0;  // (it went on)
            if (!steps) continue;
        }
        const json::Value v = json::parse(l);
        const std::string k = v.str("k");
        if (k == "begin") t.task = v.str("task"), t.app = v.str("app"), t.model = v.str("model");
        else if (k == "ready") t.ready = true, t.name = v.str("name"), t.start = v.str("start"), t.pictures = yes(v, "pictures");
        else if (k == "end") t.how = v.str("how"), t.answer = v.str("answer"), t.evidence = v.str("evidence"), t.found = yes(v, "found", true), t.end = int64_t(v.num("at"));
        else if (k == "step") {
            Step s;
            s.at = int64_t(v.num("at")), s.act = v.str("act"), s.on = v.str("on"), s.text = v.str("text"), s.key = v.str("key"), s.note = v.str("note"), s.came = v.str("came");
            s.asked = v.str("asked"), s.refused = v.str("refused"), s.title = v.str("title"), s.pages = v.num("pages"), s.secret = yes(v, "secret"), s.picture = yes(v, "picture");
            if (const json::Value *r = v.get("read"))
                for (const json::Value &i : r->a) s.read.push_back(i.s);
            t.steps.push_back(std::move(s));
        }
    }
    t.running = t.how.empty() && nowMs() - t.at < kLongestMs && (::kill(pid_t(pid), 0) == 0 || errno == EPERM);
    return true;
}

// What it did, in words. A step that was refused: what it wanted to.
inline std::string said(const Step &s) {
    const std::string on = s.on.empty() ? "" : " \u201c" + s.on + "\u201d";
    const bool no = !s.refused.empty();
    const auto w = [&](const char *did, const char *todo) { return std::string(no ? "Wanted to " : "") + (no ? todo : did); };
    if (s.act == "look") return "Looked at the window";
    if (s.act == "click") return w("Clicked", "click") + (on.empty() ? " in the window" : on);
    if (s.act == "type") return w("Typed", "type") + (s.secret ? " something, not kept" : " \u201c" + s.text + "\u201d");
    if (s.act == "key") {
        std::string k = s.key;
        std::replace(k.begin(), k.end(), '_', ' ');
        return s.key == "back" ? w("Went back", "go back") : w("Pressed", "press") + " " + k;
    }
    if (s.act == "scroll") return w("Scrolled", "scroll") + (s.pages < 0 ? " up" : " down");
    if (s.act == "find") return w("Looked for", "look for") + (s.text.empty() ? on.empty() ? " a place" : on : " \u201c" + s.text + "\u201d");
    if (s.act == "can_scroll") return "Looked whether there is more to read";
    if (s.act == "hover") return w("Pointed at", "point at") + (on.empty() ? " something" : on);
    if (s.act == "read") return w("Read", "read") + (on.empty() ? " a part" : on) + " again";
    if (s.act == "picture") return w("Looked at a picture of", "look at a picture of") + (on.empty() ? " the window" : on);
    if (s.act == "ask") return "Asked you: \u201c" + s.text + "\u201d";
    if (s.act == "hand") return "Gave you the window: " + s.text;
    if (s.act == "reply") return "You said: \u201c" + s.text + "\u201d";
    if (s.act == "windows") return w("Looked which windows are open", "see which windows are open");
    if (s.act == "switch") return w("Went to", "go to") + (on.empty() ? " another window" : on);
    if (s.act == "launch") return w("Opened", "open") + (on.empty() ? " an app" : on) + (s.text.empty() ? "" : " at " + s.text);
    if (s.act == "close") return w("Closed", "close") + (on.empty() ? " a window" : on);
    if (s.act == "wait") return "Waited for the page";
    return w("Did", "do") + " \u201c" + s.act + "\u201d";
}

// The writer: nothing of it may stop the task.
class Writer {
public:
    void begin(const std::string &task, const std::string &app, const std::string &model) {
        prune();  // (which also takes in what was kept in files)
        name_ = std::to_string(nowMs()) + "-" + std::to_string(::getpid()) + ".jsonl";
        line("begin", text("task", task) + text("app", app) + text("model", model));
    }
    void ready(const std::string &name, const std::string &start, bool pictures) { line("ready", text("name", name) + text("start", start) + flag("pictures", pictures)); }
    void step(const Step &s) {
        std::string l = text("act", s.act) + text("on", s.on) + text("text", s.secret ? "" : s.text) + text("key", s.key) + (s.pages != 0 ? ",\"pages\":" + json::number(s.pages) : "") + text("note", s.secret && s.act == "type" ? "" : s.note) +
                        text("came", s.came) + text("asked", s.asked) + text("refused", s.refused) + text("title", s.title) + flag("secret", s.secret) + flag("picture", s.picture);
        if (!s.secret && !s.read.empty()) {
            l += ",\"read\":[";
            for (size_t i = 0; i < s.read.size(); ++i) l += (i ? "," : "") + json::quote(cut(s.read[i], 400));
            l += "]";
        }
        line("step", l);
    }
    void end(const std::string &how, const std::string &answer, const std::string &evidence = {}, bool found = true) {
        line("end", text("how", how) + text("answer", answer) + text("evidence", evidence) + (found ? "" : ",\"found\":false"));
    }

private:
    static std::string text(const char *k, const std::string &v) { return v.empty() ? "" : ",\"" + std::string(k) + "\":" + json::quote(cut(v, 1200)); }
    static std::string flag(const char *k, bool b) { return b ? ",\"" + std::string(k) + "\":true" : ""; }
    void line(const char *kind, const std::string &rest) {
        if (name_.empty()) return;
        const std::string l = "{\"k\":\"" + std::string(kind) + "\",\"at\":" + std::to_string(nowMs()) + rest + "}\n";
        if (!(kind[0] == 'b' ? shelf().begin(name_, l) : shelf().add(name_, l))) name_.clear();  // forgotten meanwhile by the person, or it can't be
    }
    std::string name_;
};

}  // namespace stillwater::agent_history
