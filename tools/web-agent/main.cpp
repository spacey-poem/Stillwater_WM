// stillwater-web-agent "TASK": a language model browses for you, in a Google Chrome window started for it (docs/web-agent.md).
//
//   stillwater-web-agent [--start URL] [--model NAME] [--manual] [--keep-pictures DIR] TASK
//     --app            an app of your own, by its desktop id, instead of the browser in a sandbox: google-chrome is your everyday Chrome, signed in
//                      as you, in a new window. (The palette's "agent" starts this.)
//     --here           with --app, a browser: on the page in front in the window of it used last, not in a new one
//     --start          the page to begin at (https://www.google.com/; with --app: the front page of the site the task names)
//     --shortcuts      the task is the app's keyboard shortcuts: read from its menus and windows, handed to the interface for the palette ("This App")
//     --notify         what came of it as a notification too: nobody reads a terminal
//     --model          the model, as the `claude` command names it (haiku). Without it: what Settings > Automation > Agent says
//     --manual         no model: acts as JSON lines on standard input, what the window shows on standard output
//     --keep-pictures  the pictures the interface gave out, as files (to see what it was shown)
//   stillwater-web-agent --check         is the model of the settings there, does it answer in the form we need, does it see pictures? A line.
//   stillwater-web-agent --key set|has|forget URL   that server's key in the keyring; set: from standard input (for Settings)
//   stillwater-web-agent --browser URL   (the interface's: the sandboxed browser, browser.cpp)
//
// This program can do nothing by itself. It asks the interface (glue/web_agent_glue.cpp), which asks the person, starts the browser,
// reads the window and does or refuses each act. What is here is the loop: what is on the page, what next, do it.
// It can ask the person something, hand them the window, and with --notify wait a minute for a reply to its answer, which begins a new round.
// The task may come after a "--". Exit status: 0 done, 1 not, 2 not allowed or not possible, 3 the person has to go on (the window stays open).
#include "brain.hpp"
#include "browser.hpp"
#include "reading.hpp"
#include "plugins/storage_client.hpp"
#include "util/agent_history.hpp"
#include "util/agent_model.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <map>
#include <set>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace json = stillwater::json;
namespace am = stillwater::agent_model;
namespace history = stillwater::agent_history;

namespace {

using reading::bare;
using reading::lower;

constexpr int kMaxTurns = 40, kMaxHands = 3;
constexpr double kFar = 8;     // windows that `find` looks through, each way
constexpr double kMostRead = 4;  // and one `scroll`

struct Interface {
    int fd = -1;
    std::string buf;
    std::vector<int> files;

    bool open() {
        std::string path;
        if (const char *p = std::getenv("MYSHELL_WM_SOCKET"); p && *p) path = p;
        else if (const char *rt = std::getenv("XDG_RUNTIME_DIR"); rt && *rt) path = std::string(rt) + "/myshell-wm.sock";
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        if (path.empty() || path.size() >= sizeof a.sun_path) return false;
        std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        return fd >= 0 && connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
    }
    bool say(const std::string &line) {
        const std::string l = line + "\n";
        for (size_t off = 0; off < l.size();) {
            const ssize_t n = send(fd, l.data() + off, l.size() - off, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            off += size_t(n);
        }
        return true;
    }
    // The next line of ours ("EVENT:WEB_AGENT_..."); "" when the connection is gone.
    std::string hear() {
        while (true) {
            for (size_t nl; (nl = buf.find('\n')) != std::string::npos;) {
                const std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (line.rfind("EVENT:WEB_AGENT_", 0) == 0) return line.substr(16);
            }
            char chunk[16384];
            iovec io{chunk, sizeof chunk};
            alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))] = {};
            msghdr m{};
            m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = control, m.msg_controllen = sizeof control;
            const ssize_t n = recvmsg(fd, &m, MSG_CMSG_CLOEXEC);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return {};
            for (cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h))
                if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS)
                    for (size_t i = 0; CMSG_LEN((i + 1) * sizeof(int)) <= h->cmsg_len; ++i) {
                        int f = -1;
                        std::memcpy(&f, CMSG_DATA(h) + i * sizeof(int), sizeof f);
                        files.push_back(f);
                    }
            buf.append(chunk, size_t(n));
        }
    }
};

// Whether every piece of it (they may be from several lines, with ; or | between) is in what was read. That it's there doesn't say it means that.
bool wasRead(const std::string &evidence, const std::string &read) {
    size_t from = 0, letters = 0;
    while (from <= evidence.size()) {
        const size_t to = std::min(evidence.find_first_of(";|\n", from), evidence.size());
        std::string part = evidence.substr(from, to - from);
        // `t47 line "4183"`, as the list has it: its words.
        if (const size_t t = part.find_first_not_of(' '); t != std::string::npos && part[t] == 't' && std::isdigit((unsigned char)part[std::min(t + 1, part.size() - 1)]))
            if (const size_t a = part.find('"'), b = part.rfind('"'); a != b) part = part.substr(a + 1, b - a - 1);
        const std::string piece = bare(part);
        if (read.find(piece) == std::string::npos) return false;
        letters += piece.size();
        from = to + 1;
    }
    return letters > 3;
}

const json::Value *item(const json::Value &page, const std::string &id) {
    if (const json::Value *items = page.get("items"))
        for (const json::Value &i : items->a)
            if (i.str("id") == id) return &i;
    return nullptr;
}

std::vector<std::string> names(const json::Value &page, const char *key) {
    std::vector<std::string> out;
    if (const json::Value *l = page.get(key))
        for (const json::Value &i : l->a) out.push_back(i.isObject() ? i.str("text") : i.s);
    return out;
}

// On one line: a line is a message here. (No string has a raw line break in it.)
std::string flat(const json::Value &v) {
    std::string o = json::dump(v);
    std::erase(o, '\n');
    return o;
}

// A thing's words; an icon without a name: what it looks like.
std::string called(const json::Value &i) { return i.str("text").empty() ? i.str("looks") : i.str("text"); }

// A line a thing, for the model: its place in the window, below 0 or beyond its height for one that is out of view.
std::string words(const reading::Page &p, const reading::Line &l, bool isNew) {
    std::string o = (isNew ? "* " : "") + l.name + " " + l.kind + " " + json::number(std::round(l.x)) + "," + json::number(std::round(l.stays ? l.y : l.y - p.at()));
    if (p.large(l)) o += " (large)";
    if (!l.looks.empty()) o += " (" + l.looks + ")";
    if (!l.text.empty() || l.looks.empty()) o += " \"" + l.text + "\"";
    return o + (l.sure < 55 ? " (unsure)\n" : "\n");
}

// What the model is to know now: all of it, and for one that was told before (`told`: name -> words) what is new to it.
void describe(const json::Value &page, const reading::Page &p, std::map<std::string, std::string> &told, Seen &seen) {
    constexpr size_t kMostNow = 300, kMostBefore = 400;
    const std::string head = (page.str("app").empty() ? "" : "You are in: " + page.str("app") + "\n") + "Page title: " + page.str("title") + "\n";
    seen.words = seen.fresh = head;
    seen.earlier.clear();
    std::vector<const reading::Line *> out;
    std::string still, news;
    size_t n = 0;
    std::map<std::string, std::string> now;
    for (const reading::Line &l : p.lines()) {
        const auto before = told.find(l.name);
        const bool isNew = before == told.end() || before->second != l.text;
        now[l.name] = l.text;
        if (isNew && l.kind != "icon") news += words(p, l, false);
        else if (isNew && l.inView) news += words(p, l, false);
        else if (l.inView) still += (still.empty() ? "" : " ") + l.name;
        if (!l.inView) {
            if (l.kind != "icon") out.push_back(&l);
        } else if (++n <= kMostNow) seen.words += words(p, l, isNew && !told.empty());
    }
    if (n > kMostNow) seen.words += "(more that isn't listed)\n";
    if (!n) seen.words += "(no text on it)\n";
    // The nearest to the window count most.
    if (out.size() > kMostBefore) {
        const auto far = [&](const reading::Line *l) { return l->y < p.at() ? p.at() - l->y : l->y - p.at() - p.height(); };
        std::vector<double> all;
        for (const auto *l : out) all.push_back(far(l));
        std::nth_element(all.begin(), all.begin() + kMostBefore, all.end());
        std::erase_if(out, [&](const auto *l) { return far(l) > all[kMostBefore]; });
    }
    for (const auto *l : out) seen.earlier += words(p, *l, false);
    seen.fresh += (news.empty() ? "Nothing new to read.\n" : "NEW TO YOU, top to bottom:\n" + news) + (still.empty() ? "" : "Still in view, as you know them: " + still + "\n");
    std::string gone;
    size_t many = 0;
    for (const auto &[name, text] : told)
        if (!now.count(name) && ++many <= 40) gone += " " + name;
    if (many > 40) seen.fresh += "Most of what you knew is gone: only what is named here is there.\n";
    else if (many) seen.fresh += "Gone:" + gone + "\n";
    told = std::move(now);
}

// Which turn it is, and what is known of the page beyond the window.
std::string where(const reading::Page &p, int turn, bool here) {
    const int left = kMaxTurns - turn;
    std::string o = "TURN " + std::to_string(turn) + " of " + std::to_string(kMaxTurns) + (left == 0 ? ": THE LAST. Only done, with what you have read, or give_up." : left <= 5 ? ": only " + std::to_string(left) + " left after this one. Answer with what you have read, and say what is missing." : "") + "\n";
    const auto say = [&](reading::Page::Edge e, const char *side) {
        double furthest = 0;
        for (const reading::Line &l : p.lines())
            if (!l.inView && (side[0] == 'a') == (l.y < p.at())) furthest = std::max(furthest, side[0] == 'a' ? p.at() - l.y : l.y + l.h - p.at() - p.height());
        const std::string read = furthest > 20 ? " (" + json::number(std::round(10 * furthest / std::max(1.0, p.height())) / 10) + " windows of it read)" : "";
        return std::string(e == reading::Page::End ? "nothing more " : e == reading::Page::More ? "more " : "not known whether there is more ") + side + read;
    };
    o += "POSITION: " + say(p.above(), "above") + "; " + say(p.below(), "below") + ".";
    if (p.above() == reading::Page::Unknown || p.below() == reading::Page::Unknown) o += here ? " The person had it open, so it may stand anywhere: can_scroll tells." : " can_scroll tells.";
    return o + "\n";
}

// What an act did, in a line, for the list of past acts.
std::string outcome(const json::Value &page) {
    if (const std::string no = page.str("refused"); !no.empty()) return "refused: " + no;
    std::string o;
    const auto add = [&](const std::string &s) { o += (o.empty() ? "" : ", ") + s; };
    const auto fresh = names(page, "new"), gone = names(page, "gone");
    if (const json::Value *c = page.get("closed")) add(c->b ? "closed" : "it is still open, maybe it asks something: look at it");
    if (page.get("new_window")) add("a new window opened");
    if (page.get("tab")) add("it didn't go back: this page is in a tab of its own, the key close_tab leads back to the one before");
    if (page.get("cursor")) add("cursor " + page.str("cursor"));
    if (const double d = page.num("scrolled"); d != 0) add("scrolled by " + json::number(d) + " px");
    if (!fresh.empty()) add(std::to_string(fresh.size()) + " new things");
    if (!gone.empty()) add(std::to_string(gone.size()) + " gone");
    if (fresh.empty() && gone.empty()) {
        const json::Value *parts = page.get("changed");
        add(parts && !parts->a.empty() ? "only something without text changed" : "nothing changed");
    }
    return o + "; page \"" + page.str("title").substr(0, 60) + "\"";
}

// A page that wants to know whether a person is there. It is: they go on.
bool captcha(const json::Value &page) {
    if (const json::Value *items = page.get("items"))
        for (const json::Value &i : items->a) {
            const std::string t = bare(i.str("text"));
            for (const char *s : {"unusualtraffic", "imnotarobot", "iamnotarobot", "recaptcha", "verifyyouarehuman", "verifyyourehuman", "verifyingyouarehuman"})
                if (t.find(s) != std::string::npos && t.size() < 200) return true;
        }
    return false;
}

std::vector<unsigned char> takePicture(Interface &ui) {
    std::vector<unsigned char> out;
    for (const int f : ui.files) {
        struct stat st {};
        if (fstat(f, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < 16 << 20) {
            out.resize(size_t(st.st_size));
            if (pread(f, out.data(), out.size(), 0) != ssize_t(out.size())) out.clear();
        }
        close(f);
    }
    ui.files.clear();
    return out;
}

// A model to decide, and what the card says of it: first where the words go.
struct Model {
    std::unique_ptr<Brain> brain;
    std::string name, error;
    bool pictures = true;
};

Model claude(const std::string &model) { return {std::unique_ptr<Brain>(claudeBrain(model)), "Claude (" + model + ")", "", am::load().pictures}; }

Model fromSettings() {
    Model m;
    const am::Config c = am::load(&m.error);
    if (!m.error.empty()) return m;
    if (c.provider != "openai") return claude("haiku");
    am::Server server;
    m.error = am::readUrl(c.url, server);
    if (m.error.empty() && !am::modelName(c.model)) m.error = "Enter the model's name.";
    if (!m.error.empty()) return m;
    std::string why;
    const std::string key = keyOf(server.origin, why);
    if (key.empty() && !why.empty()) std::fprintf(stderr, "stillwater-web-agent: no key (%s), going on without\n", why.c_str());
    if (!keyOk(key)) return m.error = "The key has a character no key has.", std::move(m);
    m.brain.reset(openAiBrain(c.url, c.model, key));
    m.name = server.host + (server.here ? ", on this computer" : "") + " (" + c.model + ")";
    m.pictures = c.pictures;
    return m;
}

// One small question of each kind, asked and answered as the real ones are.
int check() {
    Model m = fromSettings();
    if (!m.brain) return std::puts(m.error.c_str()), 1;
    Seen seen;
    seen.words = "Page title: A test\nt1 line 20,20 \"The word of the day is harbour.\"\n";
    Choice c = m.brain->next("What is the word of the day? One word.", {}, seen, false);
    if (!c.error.empty()) return std::puts(c.error.c_str()), 1;
    if (c.act != "done" || lower(c.answer).find("harbour") == std::string::npos) return std::printf("It answers, but not usefully: it chose \"%s\" where the answer was on the page.\n", c.act.substr(0, 40).c_str()), 1;
    if (!m.pictures) return std::puts("Works, with text."), 0;
    static const unsigned char kRed[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,96,0,0,0,96,8,2,0,0,0,109,250,224,111,0,0,0,142,73,68,65,84,120,218,237,208,49,13,0,0,8,3,176,73,152,127,117,72,193,1,39,87,147,42,104,166,229,16,5,130,4,9,18,36,72,144,32,65,8,18,36,72,144,32,65,130,4,33,72,144,32,65,130,4,9,18,132,32,65,130,4,9,18,36,72,144,32,4,9,18,36,72,144,32,65,130,16,36,72,144,32,65,130,4,9,66,144,32,65,130,4,9,18,36,72,16,130,4,9,18,36,72,144,32,65,8,18,36,72,144,32,65,130,4,33,72,144,32,65,130,4,9,18,36,8,65,130,4,9,18,36,72,144,32,4,9,18,244,103,1,2,16,2,29,156,211,208,11,0,0,0,0,73,69,78,68,174,66,96,130};
    seen.words = "Page title: A test\n(no text on it)\n";
    seen.image.assign(kRed, kRed + sizeof kRed);
    c = m.brain->next("Which colour is the attached picture, all of it? One word. The picture is here already.", {"picture (to see the colour) -> attached"}, seen, true);
    if (!c.error.empty() || lower(c.answer).find("red") == std::string::npos)
        return std::printf("Works with text, but it didn't see a picture%s%s. Turn pictures off, or choose a model that has vision.\n", c.error.empty() ? "" : ": ", c.error.c_str()), 1;
    return std::puts("Works, with text and pictures."), 0;
}

int keyCommand(const std::string &what, const std::string &url) {
    am::Server server;
    std::string why = am::readUrl(url, server);
    if (!why.empty()) return std::puts(why.c_str()), 2;
    if (what == "has") return keyOf(server.origin, why).empty() ? (why.empty() ? 1 : (std::puts(why.c_str()), 2)) : 0;
    std::string key;
    if (what == "set") {
        std::getline(std::cin, key);
        if (key.empty() || !keyOk(key)) return std::puts("That is no key."), 2;
    } else if (what != "forget") return std::puts("--key set|has|forget URL"), 2;
    return keySet(server.origin, key, why) ? 0 : (std::printf("It can't be kept: %s\n", why.c_str()), 2);
}

bool notify = false;
history::Writer past;  // what the person can look up later (Settings > Automation > Agent)

// What came of it: on `to`, and where somebody sees it.
void tell(FILE *to, const std::string &title, const std::string &text) {
    std::fprintf(to, "%s\n", text.c_str());
    std::fflush(to);
    if (!notify) return;
    // The body may be read as markup.
    std::string body;
    for (const char c : text.substr(0, 600)) body += c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '&' ? "&amp;" : std::string(1, c);
    const char *argv[] = {"notify-send", "-a", "AI agent", "-i", "applications-internet", "--", title.c_str(), body.c_str(), nullptr};
    pid_t pid = -1;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, const_cast<char **>(argv), environ) == 0) waitpid(pid, nullptr, 0);
}
int failed(int status, const std::string &text) { return past.end("stopped", text), tell(stderr, "The agent stopped", text), status; }

// An act for the history, and what it was shown after it: the text that was new to it.
history::Step wanted(const json::Value &act, const json::Value *on, const std::string &note) {
    history::Step s;
    s.act = act.str("act", "look"), s.text = act.str("text"), s.key = act.str("key"), s.pages = act.num("pages"), s.note = note;
    if (on) s.on = called(*on);
    return s;
}
void saw(history::Step &s, const json::Value &page, const std::string &came) {
    const json::Value *v = nullptr;
    s.came = came, s.title = page.str("title"), s.asked = page.str("asked"), s.refused = page.str("refused");
    s.secret = (v = page.get("secret")) && v->b;
    s.picture = page.get("picture");
    const auto fresh = names(page, "new");
    const std::set<std::string> isNew(fresh.begin(), fresh.end());
    if (const json::Value *items = page.get("items"))
        for (const json::Value &i : items->a)
            if (s.act == "look" || isNew.count(i.str("id"))) s.read.push_back(i.str("text"));
}

// Why it was turned down, or ended, in words.
std::string because(const std::string &why) {
    static const std::pair<const char *, const char *> kWhy[] = {
        {"cancelled", "You didn't allow it."}, {"timeout", "The question wasn't answered."}, {"busy", "Another task is still going on."},
        {"no-such-app", "There is no such app."}, {"not-this-app", "The agent isn't given this app: terminals, files, settings and password managers are left out."},
        {"bad-address", "It may only start at a public https address."}, {"stopped", "You stopped it."}, {"locked", "The screen was locked."},
        {"window-closed", "Its window was closed."}, {"no-page-open", "No page is open in that browser (a private window doesn't count)."}, {"no-page", "The browser didn't show its page alone."},
        {"another-tab", "A tab the agent never had came in front."}, {"no-window", "The app opened no window."}, {"too-long", "It took more than 15 minutes."}, {"too-many-acts", "It took too many steps."}};
    for (const auto &[k, say] : kWhy)
        if (why == k) return std::string(say) + " (" + why + ")";
    return why;
}

// A page further in only if the task has its address, or it is a search: anything else is the model's memory of the site.
std::string frontOf(const std::string &url, const std::string &task) {
    const size_t host = url.find("://") + 3, end = std::min(url.find_first_of("/?#", host), url.size());
    if (url.rfind("https://www.google.com/search?q=", 0) == 0 || task.find(url.substr(host)) != std::string::npos) return url;
    return url.substr(0, end) + "/";
}

// Where to begin, from the task alone: no page has been read, so none can have a say.
std::string address(Brain &brain, const std::string &task, std::string &why) {
    std::vector<std::string> before;
    Seen seen;
    seen.words = "(There is no page yet. Choose the act \"open\", with the address to begin at as its text: the front page of the site the task names, https://www.youtube.com/ say, or an "
                 "address that stands in the task. Not a page further in: that would be a guess, and you find it on the site. No site named: https://www.google.com/search?q=WORDS)\n";
    for (int i = 0; i < 3; ++i) {
        Choice c = brain.next(task, before, seen, false);
        if (!c.error.empty()) return why = c.error, "";
        const std::string url = json::parse(c.json.empty() ? "{}" : c.json).str("text");
        const bool ok = url.rfind("https://", 0) == 0 || (std::getenv("STILLWATER_WEB_AGENT_TEST_LOCAL") && url.rfind("http://127.0.0.1:", 0) == 0);  // (the interface has the last word)
        if (c.act == "open" && ok && url.size() < 400 && url.find_first_of(" \"'\\`<>{}|^$") == std::string::npos) return frontOf(url, task);
        if (c.act == "ask_person" || c.act == "give_up") return why = c.answer, "";
        before.push_back(c.act + " " + url.substr(0, 100) + " -> refused: only \"open\" with a full https:// address now, without spaces or quotes");
    }
    return "https://www.google.com/";
}

}  // namespace

int main(int argc, char **argv) {
    std::string start, model, keep, task, browser, app;
    bool manual = false, test = false;
    // To its sealed settings (docs/storage.md). Not the one that starts the browser: that has no need of them.
    if (argc < 2 || std::strcmp(argv[1], "--browser") != 0) stillwater::storage::becomeTrusted("agent", argc, argv);
    if (argc == 2 && !std::strcmp(argv[1], "--check")) return check();
    if (argc == 4 && !std::strcmp(argv[1], "--key")) return keyCommand(argv[2], argv[3]);
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--" && i + 2 == argc && task.empty()) {
            task = argv[++i];
            continue;
        }
        const auto value = [&](std::string &to) { return i + 1 < argc ? (to = argv[++i], true) : false; };
        if (a == "--browser" ? value(browser) : a == "--start" ? value(start) : a == "--app" ? value(app) : a == "--model" ? value(model) : a == "--keep-pictures" ? value(keep) : false) continue;
        if (a == "--manual") manual = true;
        else if (a == "--notify") notify = true;
        else if (a == "--test") test = true;
        else if (a == "--shortcuts") place.shortcuts = true;
        else if (a == "--here") place.page = true;
        else if (a.rfind("--", 0) == 0 || !task.empty()) return std::fputs("usage: stillwater-web-agent [--app DESKTOP_ID [--here]] [--start URL] [--model NAME] [--manual] [--notify] [--keep-pictures DIR] [--shortcuts] \"TASK\"\n", stderr), 2;
        else task = a;
    }
    if (!browser.empty()) return runBrowser(browser, test);
    if (place.shortcuts && app.empty()) return std::fputs("stillwater-web-agent: --shortcuts needs --app\n", stderr), 2;
    if (place.page && (app.empty() || !start.empty())) return std::fputs("stillwater-web-agent: --here is the page in front in a browser of yours: --app google-chrome --here\n", stderr), 2;
    if (task.empty() && place.shortcuts) task = "Find its keyboard shortcuts";
    if (task.empty()) return std::fputs("stillwater-web-agent: what should it find? (stillwater-web-agent \"TASK\")\n", stderr), 2;
    // The model's name ends up on another program's command line.
    if (!model.empty() && (model[0] == '-' || model.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_[]") != std::string::npos))
        return std::fputs("stillwater-web-agent: that is no model's name\n", stderr), 2;
    Model decides = manual ? Model{std::unique_ptr<Brain>(manualBrain()), "the program that started it", "", true} : model.empty() ? fromSettings() : claude(model);
    if (!decides.brain) return failed(2, decides.error + " (Settings > Automation > Agent)");
    if (app.size() > 8 && app.compare(app.size() - 8, 8, ".desktop") == 0) app.resize(app.size() - 8);
    if (std::string why; app.empty() && !runsBrowser(why)) return failed(2, why);
    if (!app.empty()) {
        place.app = app;
        for (const char *c : {"chrome", "chromium", "brave", "edge"}) place.chrome |= lower(app).find(c) != std::string::npos && lower(app).find("--") == std::string::npos;
        // (An installed web app's id begins with "chrome-" too: it has its own address.)
        if (lower(app).rfind("chrome-", 0) == 0 || lower(app).rfind("brave-", 0) == 0) place.chrome = lower(app) == "brave-browser";
    }
    if (am::load().history) past.begin(task, app, decides.name);
    if (std::string why; place.chrome && start.empty() && !place.page && !manual) {
        start = address(*decides.brain, task, why);
        if (start.empty()) return failed(1, why);
        std::fprintf(stderr, "Starting at %s\n", start.c_str());
    }
    if (start.empty() && !place.page && (app.empty() || place.chrome)) start = "https://www.google.com/";

    Interface ui;
    if (!ui.open()) return failed(2, "no Stillwater session here");
    ui.say("HELLO web-agent " + std::to_string(getpid()));
    ui.say("WEB_AGENT_ASK {\"task\":" + json::quote(task) + ",\"start\":" + json::quote(start) + (app.empty() ? std::string() : ",\"app\":" + json::quote(app)) + (place.page ? ",\"here\":true" : "") + ",\"model\":" + json::quote(decides.name) + (decides.pictures ? "" : ",\"pictures\":false") + "}");
    if (!notify) std::fputs("Answer the question on the screen.\n", stderr);
    std::string line = ui.hear();
    if (line.rfind("READY ", 0) != 0) {
        const size_t skip = line.rfind("ENDED ", 0) == 0 ? 6 : line.rfind("DENIED ", 0) == 0 ? 7 : 0;
        return failed(2, line.empty() ? "The session went away." : because(line.substr(skip)));
    }
    const json::Value *p = nullptr;
    const json::Value ready = json::parse(line.substr(6));
    const bool pictures = (p = ready.get("pictures")) && p->b;
    past.ready(ready.str("name"), app.empty() || place.chrome ? start : "", pictures);

    Brain *const brain = decides.brain.get();
    std::vector<std::string> before;
    std::string read;  // all the text it was shown
    Seen seen;
    json::Value page;
    reading::Page sheet;                      // what was read of the page it is on
    std::map<std::string, std::string> told;  // what the model knows of it
    std::vector<std::string> news;            // the text that was new since the last turn
    std::set<shortcuts::Row> rows;            // all it saw, for --shortcuts
    int n = 0, shots = 0;
    place.sees = pictures;
    // One act: false when the interface ended it. `asked`: px it is to scroll by.
    const auto act = [&](const std::string &request, json::Value &out, double asked = 0) {
        ui.say("WEB_AGENT_DO " + std::to_string(++n) + " " + request);
        while (true) {
            line = ui.hear();
            if (line.empty() || line.rfind("ENDED", 0) == 0) return false;
            const std::string mine = "DID " + std::to_string(n) + " ";
            if (line.rfind(mine, 0) != 0) continue;
            seen.json = line.substr(mine.size());
            out = json::parse(seen.json);
            if (const json::Value *items = out.get("items"); items && !out.get("windows")) {
                sheet.take(out, asked);
                read += bare(out.str("title"));
                const auto fresh = names(out, "new");
                const std::set<std::string> isNew(fresh.begin(), fresh.end());
                for (const json::Value &i : items->a) {
                    read += bare(i.str("text"));
                    if (isNew.count(i.str("id")) && !i.str("text").empty()) news.push_back(i.str("text"));
                }
                if (place.shortcuts) shortcuts::look(out, rows);
            }
            return true;
        }
    };
    // Something for the person, and what they say to it.
    struct Heard {
        std::string text, refused;
        bool go = false, timeout = false, over = false;  // none of them: they closed it
    };
    const auto say = [&](const char *kind, const std::string &text, const std::vector<std::string> &choices, bool ok) {
        std::string l = "{\"kind\":\"" + std::string(kind) + "\",\"ok\":" + (ok ? "true" : "false") + ",\"text\":" + json::quote(text) + ",\"choices\":[";
        for (const std::string &c : choices) l += (l.back() == '[' ? "" : ",") + json::quote(c);
        ui.say("WEB_AGENT_SAY " + std::to_string(++n) + " " + l + "]}");
        Heard h;
        const std::string mine = "HEARD " + std::to_string(n) + " ";
        while (true) {
            line = ui.hear();
            if (line.empty() || line.rfind("ENDED", 0) == 0) return h.over = true, h;
            if (line.rfind(mine, 0) != 0) continue;
            seen.json = line.substr(mine.size());
            const json::Value v = json::parse(seen.json), *go = v.get("go");
            h.text = v.str("text"), h.refused = v.str("refused"), h.go = go && go->b, h.timeout = v.str("none") == "timeout";
            return h;
        }
    };
    std::string talk;  // what was said since the task, for the model
    const auto ended = [&] { return failed(1, line.empty() ? "The session went away." : because(line.substr(std::min<size_t>(6, line.size())))); };

    const auto picture = [&] {
        seen.image = takePicture(ui);
        if (seen.image.empty() || keep.empty()) return;
        const std::string file = keep + "/picture-" + std::to_string(++shots) + ".png";
        if (FILE *f = std::fopen(file.c_str(), "wb")) {
            std::fwrite(seen.image.data(), 1, seen.image.size(), f);
            std::fclose(f);
        }
    };

    place.begun = true;
    if (!act("{\"act\":\"look\"}", page)) return ended();
    for (int i = 0; i < 8 && !manual && (!page.get("items") || page.get("items")->a.empty()); ++i)
        if (!act("{\"act\":\"wait\",\"ms\":1000}", page)) return ended();
    // A page comes in bit by bit: until a second brings nothing new.
    for (int i = 0; i < 6 && !manual && (app.empty() || place.chrome); ++i) {
        if (!act("{\"act\":\"wait\",\"ms\":1000}", page)) return ended();
        if (const json::Value *fresh = page.get("new"); !fresh || fresh->a.empty()) break;
    }
    // Text alone to begin with. A window without any: then there is only the picture.
    if (pictures && !manual && (!page.get("items") || page.get("items")->a.empty()) && !act("{\"act\":\"look\",\"see\":true}", page)) return ended();
    picture();
    if (manual) seen.words = {};
    std::vector<std::pair<shortcuts::Pair, shortcuts::Stood>> found;
    int sentBack = 0, hands = 0;
    std::map<std::string, std::string> open;   // the windows it was told of: whose
    std::string inApp = page.str("app");       // the app it is in
    place.first = inApp;
    bool askedHere = false;  // whether it was done with what the first app was to have
    bool replied = false;  // the person said more after an answer: what they ask may be about that, not about the page
    history::Step first = wanted({}, nullptr, "");
    saw(first, page, "");
    past.step(first);
    // The page as it is after the person had it, or was asked.
    const auto again = [&] {
        json::Value fresh;
        const std::string heard = std::exchange(seen.json, {});
        if (!act("{\"act\":\"look\"}", fresh)) return false;
        if (fresh.get("items")) page = std::move(fresh), picture();
        if (manual) seen.json = heard;  // (the script is told what was answered, and looks by itself)
        return true;
    };
    const auto kept = [&](const char *act, const std::string &text, const std::string &came) {
        history::Step s;
        s.act = act, s.text = text, s.came = came;
        past.step(s);
    };
    // The task is over with the person's hands on it.
    const auto theirs = [&](const std::string &text) {
        ui.say("WEB_AGENT_END keep");
        past.end("person", text);
        tell(stdout, "The agent needs you", text);
        return 3;
    };
    // The window to the person until they say go on. -1: they did.
    const auto handOver = [&](const std::string &text) {
        if (++hands > kMaxHands) return theirs(text);
        std::fprintf(stderr, "    yours: %s\n", text.c_str());
        const Heard h = say("hand", text, {}, true);
        kept("hand", text, h.go ? "go on" : "");
        if (h.over) return ended();
        if (!h.go) return theirs(text);
        before.push_back("hand_over \"" + text.substr(0, 200) + "\" -> the person did something in the window and says go on; look at what is there now");
        return again() ? -1 : ended();
    };
    // The task is over, how it went is told. With somebody there to reply it goes on in the same window as they say. -1: it does.
    const auto over = [&](const char *how, const std::string &title, const std::string &answer, int rc) {
        if (!notify || place.shortcuts) return ui.say("WEB_AGENT_END keep"), rc;
        const Heard h = say("done", answer.empty() ? title : answer, {}, rc == 0);
        if (h.text.empty()) return ui.say("WEB_AGENT_END keep"), rc;
        std::fprintf(stderr, "    you: %s\n", h.text.c_str());
        talk += "- You ended (" + std::string(how) + ") with: \"" + answer.substr(0, 600) + "\". THE PERSON REPLIED: \"" + h.text + "\"\n";
        before.push_back(std::string(how) + " -> THE PERSON REPLIED: \"" + h.text + "\"");
        kept("reply", h.text, "");
        return again() ? -1 : ended();
    };
    // A step on in the page, by `pages` windows; `out` is what it shows then. No further than a part of what scrolls, so that nothing is passed by unseen.
    std::string spot;  // where in the window it scrolls: "" its middle
    int spotOf = 0;
    const auto step1 = [&](double pages, json::Value &out) {
        const double high = std::max(1.0, sheet.height()), most = sheet.lost() ? 0.3 : std::clamp(0.75 * sheet.pane() / high, 0.1, 0.7);
        pages = std::clamp(pages, -most, most);
        if (spotOf != sheet.pages()) spot.clear();
        return act("{\"act\":\"scroll\",\"pages\":" + json::number(pages) + spot + "}", out, pages * high);
    };
    enum class Went { Ended, No, Yes };  // over; refused, or nothing to go on with; it went
    const auto went = [&](double pages, json::Value &out) {
        json::Value got;
        if (!step1(pages, got)) return Went::Ended;
        // The first scroll that reaches an app may only tell it that the pointer is there.
        if (sheet.still() && !sheet.paneKnown() && got.get("items") && !step1(pages, got)) return Went::Ended;
        // Too far to tell how far: back, by less and less, until something that was read before is seen again.
        for (int i = 0; i < 3 && sheet.lost() && got.get("items"); ++i)
            if (!step1(pages > 0 ? -0.3 : 0.3, got)) return Went::Ended;
        const bool ok = got.get("items") && got.str("refused").empty();
        out = std::move(got);
        return ok ? Went::Yes : Went::No;
    };
    // To a place on the page, by its distance. `y`: of the page.
    const auto goTo = [&](double y, double h, json::Value &out) {
        double last = 1e18;
        for (int i = 0; i < 40; ++i) {
            const double top = sheet.at() + sheet.paneTop(), off = y - top;
            if (off >= 4 && off + h <= sheet.pane() - 4 && (i || off < sheet.pane() * 0.8)) return Went::Yes;
            const double way = off - sheet.pane() * 0.25;
            if (std::abs(way) < 8 || (std::abs(way) >= last && i > 2)) return Went::Yes;
            last = std::abs(way);
            const int on = sheet.pages();
            if (const Went w = went(way / std::max(1.0, sheet.height()), out); w != Went::Yes) return w;
            if (sheet.still() || sheet.lost() || sheet.pages() != on) return Went::Yes;
        }
        return Went::Yes;
    };
    // Whether there is more that way: a short step there and back, if nobody knows.
    const auto probe = [&](int way, json::Value &out) {
        if ((way > 0 ? sheet.below() : sheet.above()) != reading::Page::Unknown) return Went::Yes;
        const double from = sheet.at();
        for (int i = 0; i < 2 && std::abs(sheet.at() - from) < 12 && !sheet.still(); ++i)  // (a few px may be all there is left)
            if (const Went w = went(0.12 * way, out); w != Went::Yes) return w;
        if (std::abs(sheet.at() - from) < 3) return Went::Yes;
        return went((from - sheet.at()) / std::max(1.0, sheet.height()), out);
    };
    const auto beyond = [&] {
        const auto say = [](reading::Page::Edge e, const char *side, const char *end) { return e == reading::Page::End ? std::string("this is its ") + end : e == reading::Page::More ? std::string("there is more ") + side : std::string("not known whether there is more ") + side; };
        return say(sheet.above(), "above", "top") + "; " + say(sheet.below(), "below", "end");
    };
    std::string foundLast;  // the same words again: the next place
    double foundAt = -1e18;
    int foundOn = 0;
    // The acts that are many scrolls: all that is read on the way counts. `came`: what to say of it.
    const auto travel = [&](const json::Value &v, json::Value &out, std::string &came) {
        const std::string what = v.str("act"), id = v.str("id"), text = v.str("text");
        const reading::Line *on = id.empty() ? nullptr : sheet.find(id);
        const auto called = [](const reading::Line &l) { return l.name + " " + l.kind + " \"" + l.text.substr(0, 120) + "\""; };
        if (what != "find") {
            // In the pane of that thing, now and from now on.
            if (on && on->inView) spotOf = sheet.pages(), spot = ",\"at\":[" + json::number(std::round(on->x + on->w / 2)) + "," + json::number(std::round((on->stays ? on->y : on->y - sheet.at()) + on->h / 2)) + "]";
            else if (!id.empty()) return came = "refused: " + id + " isn't in view: scroll needs a thing in the part that is to scroll, or none", Went::Yes;
        }
        if (what == "can_scroll") {
            for (const int way : {1, -1})
                if (const Went w = probe(way, out); w != Went::Yes) return w;
            came = beyond();
            if (sheet.below() == reading::Page::End && sheet.above() == reading::Page::End) came += ". If another part of the window scrolls: can_scroll with the id of a thing in it";
            return Went::Yes;
        }
        if (what == "scroll") {
            const double pages = std::clamp(v.num("pages", 1), -kMostRead, kMostRead), from = sheet.at(), far = std::abs(pages) * sheet.height();
            const int way = pages < 0 ? -1 : 1, page = sheet.pages();
            bool gaps = false;
            for (int i = 0; i < 24 && pages != 0; ++i) {
                const double left = far - std::abs(sheet.at() - from);
                if (left < 0.05 * sheet.height()) break;
                if (const Went w = went(way * left / std::max(1.0, sheet.height()), out); w != Went::Yes) return w;
                if (sheet.pages() != page) break;
                if (sheet.lost()) {
                    gaps = true;
                    break;
                }
                if (sheet.still()) break;
            }
            came = gaps ? "it moved, too far to tell how far: something between may be unread" : "went " + json::number(std::round(10 * std::abs(sheet.at() - from) / std::max(1.0, sheet.height())) / 10) + " windows " + (way > 0 ? "down" : "up") + "; " + beyond();
            return Went::Yes;
        }
        // find: a thing that is known.
        std::string name;
        const reading::Line *hit = on;
        double y = 0, h = 0;
        const auto take = [&](const reading::Line &l) { name = l.name, y = l.y, h = l.h, hit = &l; };
        int sure = 0;
        if (!on) {
            if (bare(text).size() < 2) return came = "refused: find needs text to look for, or an id you were told of", Went::Yes;
            const bool next = bare(text) == foundLast && foundOn == sheet.pages();
            const int page = sheet.pages();
            const double top = sheet.at() + sheet.paneTop(), from = next ? foundAt + 4 : top - 4, began = sheet.at();
            const double high = std::max(1.0, sheet.height());
            bool gaps = false;
            const auto known = [&](double a, double b) {
                const reading::Line *l = sheet.has(text, a, b, &sure);
                return l && sure > reading::Page::kSure ? l : nullptr;
            };
            hit = known(from, 1e9);
            // On down, where nothing was read yet; then up.
            for (const int way : {1, -1}) {
                if (hit || sheet.pages() != page) break;
                if (way < 0) {
                    if (next || gaps) break;  // (the next one is below; from the top again it is asked anew)
                    if ((hit = known(-1e9, from))) break;
                }
                // Through what is known that way, and on from there.
                const double edge = way > 0 ? sheet.lowest() : sheet.highest();
                for (int i = 0; i < 60 && !hit; ++i) {
                    if ((sheet.still() && i) || (sheet.at() - edge) * way > kFar * high) break;
                    if (const double y = sheet.at(); (way > 0 ? sheet.below() : sheet.above()) == reading::Page::End && std::abs(y - edge) < 8) break;
                    if (const Went w = went(0.7 * way, out); w != Went::Yes) return w;
                    if (sheet.pages() != page) break;
                    if (sheet.lost()) {  // it goes on from here, but something between may be unread
                        gaps = true;
                        hit = known(-1e9, 1e9);
                        continue;
                    }
                    hit = way > 0 ? known(from, 1e9) : known(-1e9, from);
                }
            }
            if (!hit && sheet.pages() == page) hit = sheet.has(text, next ? from : -1e9, 1e9, &sure);
            if (!hit) {
                const std::string edges = beyond();
                if (sheet.pages() == page && !sheet.lost() && !gaps)
                    if (const Went w = goTo(began + sheet.paneTop() + sheet.pane() * 0.25, 1, out); w == Went::Ended) return w;
                came = std::string("NOT FOUND") + (next ? " again" : "") + ": these words aren't in what was read, " + json::number(std::round(10 * (sheet.lowest() - sheet.highest() + high) / high) / 10) + " windows in all (" + edges + (gaps ? "; something between may be unread" : "") + "). " + (sheet.below() == reading::Page::End && sheet.above() == reading::Page::End ? "Other or fewer words, or another way" : "The same again looks further; or other, fewer words");
                return Went::Yes;
            }
        }
        take(*hit);
        if (!hit->stays || !hit->inView)
            if (const Went w = goTo(y, h, out); w != Went::Yes) return w;
        // It is looked at again there: a page that grew meanwhile has it somewhere else.
        const reading::Line *l = sheet.find(name);
        if (!l || !l->inView) l = text.empty() ? nullptr : sheet.has(text, sheet.at(), sheet.at() + sheet.height(), &sure);
        if (!l) return came = "it isn't where it was any more: the page changed. Look at what is there now", Went::Yes;
        if (!text.empty()) foundLast = bare(text), foundAt = l->y, foundOn = sheet.pages();
        came = (text.empty() || sure > reading::Page::kSure ? "in view: " : "NOT EXACTLY these words, the nearest: ") + called(*l);
        if (!text.empty()) {
            std::string others;
            int many = 0;
            for (const reading::Line &o : sheet.lines())
                if (&o != l && !o.stays && reading::fits(text, o.text) >= 80 && ++many <= 6) others += (others.empty() ? "" : ", ") + called(o);
            if (many) came += ". Also there: " + others + (many > 6 ? " and more" : "");
        }
        return Went::Yes;
    };
    bool sides = false;  // it was told once that there is more than it read
    std::string lastDeadId;
    int deadClicks = 0;
    news.clear();
    for (int step = 0; step < kMaxTurns || manual; ++step) {
        if (page.get("items")) {
            if (!manual && captcha(page)) {
                const std::string text = "The page wants to know whether a person is there. I don't answer that for you: please do it in the window.";
                const int rc = handOver(text);
                if (rc >= 0) return rc;
                continue;
            }
            if (!manual) {
                describe(page, sheet, told, seen);
                seen.where = where(sheet, step + 1, place.page || (!place.app.empty() && !place.chrome));
            }
        }
        Choice c = brain->next(task + (talk.empty() ? "" : "\n\nSAID SINCE THEN, the latest counts most:\n" + talk), before, seen, pictures);
        int fits = 0, thrown = 0;
        for (const shortcuts::Pair &p : c.shortcuts) {
            if (std::any_of(found.begin(), found.end(), [&](const auto &f) { return bare(f.first.label) == bare(p.label) && lower(f.first.keys) == lower(p.keys); })) continue;
            if (shortcuts::keep(p, shortcuts::stood(p, rows), found)) ++fits;
            else ++thrown, std::fprintf(stderr, "    not on the window: %s \"%s\"\n", p.keys.c_str(), p.label.c_str());
        }
        const std::string noted = !c.shortcuts.empty() || place.shortcuts ? " [shortcuts: " + std::to_string(fits) + " new, " + std::to_string(thrown) + " not on the window; " + std::to_string(found.size()) + " in all]" : "";
        if (!c.error.empty()) {
            ui.say("WEB_AGENT_END keep");
            return failed(1, c.error);
        }
        if (c.act == "hand_over") {
            const int rc = handOver(c.answer);
            if (rc >= 0) return rc;
            continue;
        }
        if (c.act == "ask_person") {
            const Heard h = say("ask", c.answer, c.choices, true);
            if (h.over) return ended();
            std::fprintf(stderr, "%2d. asked: %s\n      -> %s\n", step + 1, c.answer.c_str(), !h.text.empty() ? h.text.c_str() : h.refused.empty() ? "(no answer)" : h.refused.c_str());
            if (!h.refused.empty()) {
                before.push_back("ask_person \"" + c.answer.substr(0, 200) + "\" -> refused: " + h.refused);
                continue;
            }
            kept("ask", c.answer, h.text);
            if (h.timeout) return theirs(c.answer);  // nobody is there
            const std::string got = h.text.empty() ? "they closed the question without an answer: decide it yourself as fits the task best, and say so at the end; or give_up" : "THEY ANSWERED: \"" + h.text + "\"";
            talk += "- You asked: \"" + c.answer.substr(0, 400) + "\". " + got + "\n";
            before.push_back("ask_person \"" + c.answer.substr(0, 200) + "\" -> " + got);
            if (!again()) return ended();
            continue;
        }
        if (c.json.empty()) {
            if (place.shortcuts) c.evidence.clear();  // each shortcut was looked for already
            const bool there = !c.evidence.empty() && wasRead(c.evidence, read);
            // Done, but somewhere else than it began: once it is asked whether that is all.
            if (!manual && c.act == "done" && place.more() && !inApp.empty() && inApp != place.first && !askedHere) {
                askedHere = true;
                std::fprintf(stderr, "%2d. done in %s, asked whether that is all: \"%s\"\n", step + 1, inApp.c_str(), c.answer.c_str());
                before.push_back("done \"" + c.answer.substr(0, 300) + "\" -> NOT YET: you are in " + inApp + ", and the task began in " + place.first + ". If it wants something written or done there (\"here\"), switch to it and do that now. Only if it doesn't: done again.");
                continue;
            }
            // A window the person had open may stand anywhere in what it shows. Before the first answer it is looked whether there is more, and that is said, once.
            if (!manual && c.act == "done" && !sides && !place.shortcuts && (place.page || (!place.app.empty() && !place.chrome)) && step + 2 < kMaxTurns) {
                sides = true;
                if (!sheet.scrolled()) {
                    json::Value now;
                    for (const int way : {1, -1})
                        if (probe(way, now) == Went::Ended) return ended();
                    if (now.get("items")) page = std::move(now);
                    if (sheet.below() == reading::Page::More || sheet.above() == reading::Page::More) {
                        std::fprintf(stderr, "%2d. done, told that there is more to read: \"%s\"\n", step + 1, c.answer.c_str());
                        before.push_back("done \"" + c.answer.substr(0, 300) + "\" -> NOT YET: you read only what is in view, and " + beyond() + ". Does the task need what is there (how something stands, the latest, all of them, whether there is one)? Then read it now. If what you read settles it for sure: done again.");
                        continue;
                    }
                }
            }
            // An answer that didn't come from the window goes back, twice at most: it may have been in a picture only.
            if (!manual && c.act == "done" && (place.shortcuts ? found.empty() : !there && !(replied && c.evidence.empty())) && sentBack < 2) {
                ++sentBack;
                std::fprintf(stderr, "%2d. done, sent back: \"%s\" (evidence \"%s\")\n", step + 1, c.answer.c_str(), c.evidence.c_str());
                before.push_back("done \"" + c.answer.substr(0, 200) + "\" -> refused: " + (place.shortcuts ? std::string("no shortcut was found yet") : c.evidence.empty() ? std::string("evidence is missing") : "\"" + c.evidence.substr(0, 200) + "\" was not on the window at any time") +
                                 ". Find it on the window, and copy the evidence from there.");
                continue;
            }
            if (place.shortcuts && !found.empty()) {
                std::string l = "{\"shortcuts\":[";
                for (const auto &[p, how] : found) l += (l.back() == '[' ? "" : ",") + ("{\"keys\":" + json::quote(shortcuts::spelled(p.keys))) + ",\"label\":" + json::quote(p.label) + ",\"menu\":" + json::quote(p.menu) + "}", std::printf("%s\t%s%s\n", p.keys.c_str(), p.label.c_str(), how == shortcuts::Stood::Read ? "" : "\t(by the picture)");
                ui.say("WEB_AGENT_FOUND " + l + "]}");
            }
            // The page is what the person wanted: it stays, without us.
            const bool shown = c.evidence.empty() || there, done = c.act == "done";
            past.end(done ? "done" : "no", c.answer, done ? c.evidence : "", shown);
            const std::string title = done ? "Done" : "The agent didn't get there";
            tell(stdout, title, c.answer);
            if (done && !c.evidence.empty())
                std::printf("On the page \"%s\": \"%s\"%s\n", page.str("title").c_str(), c.evidence.c_str(), shown ? "" : " (I can't find these words in what I read: check it)");
            std::fflush(stdout);
            const int rc = over(done ? "done" : "give_up", title, c.answer, done ? 0 : 1);
            if (rc >= 0) return rc;
            step = -1, sentBack = hands = 0, replied = true, askedHere = sides = false;
            continue;
        }
        // What it is about, in words that outlive the name.
        json::Value v = json::parse(c.json);
        if (c.act == "launch" && !manual && v.str("url").rfind("https://", 0) == 0) c.json = "{\"act\":\"launch\",\"text\":" + json::quote(v.str("text")) + ",\"url\":" + json::quote(frontOf(v.str("url"), task)) + "}", v = json::parse(c.json);
        std::string what = c.act;
        const bool travels = c.act == "find" || c.act == "can_scroll" || (c.act == "scroll" && !manual);
        json::Value now;
        std::string came;
        news.clear();
        // A thing that was scrolled out of view: there first. And by the name the interface has for it now.
        const reading::Line *known = travels || c.act == "switch" || c.act == "close" ? nullptr : sheet.find(v.str("id"));
        if (known && !manual) {
            const std::string name = known->name;
            if (!known->inView) {
                const Went w = goTo(known->y, known->h, now);
                if (w == Went::Ended) return ended();
                if (now.get("items")) page = std::move(now), now = {};
                known = sheet.find(name);
            }
            if (known && known->inView && known->id != v.str("id")) {
                for (auto &[k, val] : v.o)
                    if (k == "id") val.s = known->id;
                c.json = flat(v);
            }
        }
        const json::Value *const on = item(page, v.str("id"));
        history::Step did = wanted(v, on, c.note);
        if (on) what += " " + (known ? known->name : v.str("id")) + " " + on->str("kind") + " \"" + called(*on).substr(0, 80) + "\"";
        if (c.act == "type") what += " \"" + v.str("text") + "\"";
        if (c.act == "find") what += v.str("text").empty() ? " " + v.str("id") : " \"" + v.str("text") + "\"";
        if (c.act == "scroll") what += " " + json::number(v.num("pages", manual ? 0.7 : 1));
        if (c.act == "key") what += " " + v.str("key");
        const bool moves = c.act == "switch" || c.act == "launch" || c.act == "close";
        if (moves) {
            const auto w = open.find(v.str("id"));
            did.on = w != open.end() ? w->second : v.str("text"), did.text = v.str("url");
            what += (v.str("id").empty() ? "" : " " + v.str("id")) + (did.on.empty() ? "" : " (" + did.on + ")") + (did.text.empty() ? "" : " at " + did.text);
        }
        // The whole window as a picture is a look at it.
        if (c.act == "picture" && !on && !v.get("at") && !manual) c.json = "{\"act\":\"look\",\"see\":true}";
        Went way = travels ? travel(v, now, came) : act(c.json, now, c.act == "scroll" ? std::clamp(v.num("pages", 0.7), -0.7, 0.7) * sheet.height() : 0) ? Went::Yes : Went::Ended;
        if (way == Went::Yes && !manual && c.act == "type" && on && now.str("refused") == "click the field to type into first") {
            json::Value clicked;
            const std::string clickJson = "{\"act\":\"click\",\"id\":" + json::quote(v.str("id")) + "}";
            if (!act(clickJson, clicked)) way = Went::Ended;
            else if (clicked.str("refused").empty()) {
                const std::string typeOnly = "{\"act\":\"type\",\"text\":" + json::quote(v.str("text")) + "}";
                way = act(typeOnly, now) ? Went::Yes : Went::Ended;
            } else {
                now = std::move(clicked);
            }
        }
        if (way == Went::Ended) {
            did.came = "it ended here";
            past.step(did);
            return ended();
        }
        if (!travels || way == Went::No) came = outcome(now);
        else if (!now.get("items")) now = page;  // it didn't have to go anywhere
        if (c.act == "picture") came = now.str("refused").empty() ? "you have it now" : came;
        if (!manual && c.act == "click") {
            if (came.rfind("nothing changed", 0) == 0 && !v.str("id").empty()) {
                deadClicks = v.str("id") == lastDeadId ? deadClicks + 1 : 1;
                lastDeadId = v.str("id");
                if (deadClicks >= 2) came += ". Clicking this id changed nothing twice: try a different element or icon inside/beside it, or ask for a picture";
            } else {
                lastDeadId.clear(), deadClicks = 0;
            }
        } else if (!manual && c.act != "hover" && c.act != "read") {
            lastDeadId.clear(), deadClicks = 0;
        }
        if (const json::Value *l = now.get("windows")) {
            came = l->a.empty() ? "none but this one" : "";
            for (const json::Value &w : l->a) {
                const json::Value *is = w.get("now"), *yours = w.get("yours");
                open[w.str("id")] = w.str("app");
                came += (came.empty() ? "" : ", ") + w.str("id") + " " + w.str("app") + (w.str("title").empty() ? "" : " \"" + w.str("title").substr(0, 60) + "\"") + (is && is->b ? " (you are in it)" : yours && yours->b ? " (yours)" : " (the person is asked first)");
            }
        }
        if (const std::string in = now.str("app"); !in.empty() && now.get("items")) {
            const json::Value *b = now.get("browser");
            if (c.act == "switch" || c.act == "launch") did.on = in;
            if (in != inApp) came = "you are in " + in + " now" + (moves && !now.get("closed") ? "; page \"" + now.str("title").substr(0, 60) + "\"" : ": " + came);
            inApp = in, place.app = in, place.chrome = b && b->b, place.page = now.get("page");
        }
        if (!manual) std::fprintf(stderr, "%2d. %s: %s\n      -> %s\n", step + 1, what.c_str(), c.note.c_str(), came.c_str());
        saw(did, now, came);
        if (travels) did.read = news;
        past.step(did);
        before.push_back(what + " (" + c.note + ") -> " + came + noted);
        if (now.get("windows")) {
            // (what it shows is as it was)
        } else if (now.get("items")) {
            page = std::move(now);
            seen.image.clear();
            picture();
            if (manual && travels) {  // the script: what was said of it, and all that was read
                std::string l = "{\"came\":" + json::quote(came) + ",\"at\":" + json::number(std::round(sheet.at())) + ",\"lines\":[";
                for (const reading::Line &i : sheet.lines()) l += (l.back() == '[' ? "" : ",") + ("{\"id\":" + json::quote(i.id)) + ",\"name\":" + json::quote(i.name) + ",\"y\":" + json::number(std::round(i.stays ? i.y : i.y - sheet.at())) + ",\"text\":" + json::quote(i.text) + (i.inView ? ",\"view\":true}" : "}");
                seen.json = l + "]," + flat(page).substr(1);
            }
        } else if (json::Value fresh; !manual && !before.empty()) {
            // Refused: maybe as what it goes by isn't what is there any more.
            if (!act("{\"act\":\"look\"}", fresh)) return ended();
            if (fresh.get("items")) page = std::move(fresh), picture();
        }
    }
    ui.say("WEB_AGENT_END keep");
    const char *const text = "I didn't get there in the steps I have. The window stays open where I was.";
    past.end("no", text);
    tell(stdout, "The agent didn't get there", text);
    return 1;
}
