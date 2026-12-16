// myshell-overlay: a card on the compositor's critical overlay from the command line, like
// zenity. It shows the card (OVERLAY_SHOW on myshell-wm.sock, ui/overlay_glue.cpp in the
// plugin), waits for the answer and prints it:
//
//   line 1   the action: a button's id, "select", "close" or "timeout"
//   line 2   the field's text (with --input)
//   then     each picked item's id, one a line (with --item)
//
// Exit status: 0 a button or a pick, 1 closed (the close button, Escape), 5 timed out,
// 2 a usage error or no compositor. Ctrl+C takes the card down (a card goes with its
// connection). A plugin reload closes every card: this shows it again and keeps waiting.
#include "util/json.hpp"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace json = stillwater::json;

namespace {

void usage(std::FILE *to) {
    std::fputs(
        "usage: myshell-overlay [options]\n"
        "  --title TEXT              the card's title\n"
        "  --body TEXT               its text\n"
        "  --icon NAME               a Material Symbols name (default: warning)\n"
        "  --button ID[:LABEL]       a button (up to 4; the last is the filled one, Enter presses it)\n"
        "  --destructive             the filled button and the icon in the error colour\n"
        "  --item ID[:TEXT[:SUBTITLE[:ICON]]]\n"
        "                            a row of a pick list (up to 200; it scrolls past 6)\n"
        "  --multi                   checkboxes: several picks\n"
        "  --select ID               picked at the start (repeatable)\n"
        "  --input PLACEHOLDER       a one-line text field\n"
        "  --password                the field shows dots\n"
        "  --text TEXT               the field's starting text\n"
        "  --timeout SECONDS         close by itself (any input starts the count again)\n"
        "  --priority N              0..90 (default 50; higher shows first)\n"
        "  --backdrop KIND           transparent | translucent | opaque (modal cards)\n"
        "  --no-modal                leave the desktop usable around the card\n"
        "  --quiet                   with --no-modal: start hidden, in the bar's icon\n"
        "  --name NAME               the card's name (default: cli-<pid>)\n"
        "  --json JSON               the whole OVERLAY_SHOW object instead of the options\n"
        "Prints the action, then the field's text (--input), then each picked id.\n"
        "Exit: 0 a button or a pick, 1 closed, 5 timed out, 2 usage or no compositor.\n",
        to);
}

// "a:b:c" -> {"a","b","c"} (at most `n` parts; the last keeps its colons).
std::vector<std::string> split(const std::string &s, size_t n) {
    std::vector<std::string> out;
    size_t at = 0;
    while (out.size() + 1 < n) {
        const size_t c = s.find(':', at);
        if (c == std::string::npos) break;
        out.push_back(s.substr(at, c - at));
        at = c + 1;
    }
    out.push_back(s.substr(at));
    return out;
}

std::string socketPath() {
    if (const char *p = std::getenv("MYSHELL_WM_SOCKET"); p && *p) return p;
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return "";
    return std::string(rt) + "/myshell-wm.sock";
}

int connectTo(const std::string &path) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return close(fd), -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    if (connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) return close(fd), -1;
    return fd;
}

bool sendLine(int fd, const std::string &line) {
    const std::string l = line + "\n";
    size_t off = 0;
    while (off < l.size()) {
        const ssize_t n = send(fd, l.data() + off, l.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

}  // namespace

int main(int argc, char **argv) {
    std::string title, body, icon, input, password, text, backdrop, name, rawJson;
    std::vector<std::pair<std::string, std::string>> buttons;
    std::vector<std::vector<std::string>> items;
    std::vector<std::string> selected;
    bool destructive = false, multi = false, hasInput = false, isPassword = false, noModal = false, quiet = false;
    double timeout = 0;
    int priority = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "myshell-overlay: %s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--title") title = value();
        else if (a == "--body") body = value();
        else if (a == "--icon") icon = value();
        else if (a == "--button") {
            const auto p = split(value(), 2);
            buttons.emplace_back(p[0], p.size() > 1 ? p[1] : p[0]);
        } else if (a == "--destructive") destructive = true;
        else if (a == "--item") items.push_back(split(value(), 4));
        else if (a == "--multi") multi = true;
        else if (a == "--select") selected.push_back(value());
        else if (a == "--input") input = value(), hasInput = true;
        else if (a == "--password") isPassword = true, hasInput = true;
        else if (a == "--text") text = value(), hasInput = true;
        else if (a == "--timeout") timeout = std::atof(value().c_str());
        else if (a == "--priority") priority = std::atoi(value().c_str());
        else if (a == "--backdrop") backdrop = value();
        else if (a == "--no-modal") noModal = true;
        else if (a == "--quiet") quiet = true;
        else if (a == "--name") name = value();
        else if (a == "--json") rawJson = value();
        else if (a == "-h" || a == "--help") return usage(stdout), 0;
        else {
            std::fprintf(stderr, "myshell-overlay: unknown option %s\n", a.c_str());
            usage(stderr);
            return 2;
        }
    }
    if (rawJson.empty() && title.empty() && body.empty() && items.empty()) {
        std::fputs("myshell-overlay: give --title, --body or --item (or --json)\n", stderr);
        return 2;
    }
    if (name.empty()) name = "cli-" + std::to_string(getpid());

    // The request.
    std::string req = rawJson;
    if (req.empty()) {
        auto q = [](const std::string &s) { return json::quote(s); };
        req = "{";
        auto field = [&](const std::string &k, const std::string &v) { req += (req.size() > 1 ? "," : "") + q(k) + ":" + v; };
        if (!title.empty()) field("title", q(title));
        if (!body.empty()) field("body", q(body));
        if (!icon.empty()) field("icon", q(icon));
        if (destructive) field("destructive", "true");
        if (!buttons.empty()) {
            std::string b = "[";
            for (size_t i = 0; i < buttons.size(); ++i)
                b += (i ? "," : "") + std::string("{\"id\":") + q(buttons[i].first) + ",\"label\":" + q(buttons[i].second) + "}";
            field("buttons", b + "]");
        }
        if (!items.empty()) {
            std::string it = "[";
            for (size_t i = 0; i < items.size(); ++i) {
                const auto &p = items[i];
                it += (i ? "," : "") + std::string("{\"id\":") + q(p[0]) + ",\"text\":" + q(p.size() > 1 ? p[1] : p[0]);
                if (p.size() > 2) it += ",\"subtitle\":" + q(p[2]);
                if (p.size() > 3) it += ",\"icon\":" + q(p[3]);
                it += "}";
            }
            field("items", it + "]");
            if (multi) field("multi", "true");
            if (!selected.empty()) {
                std::string s = "[";
                for (size_t i = 0; i < selected.size(); ++i) s += (i ? "," : "") + q(selected[i]);
                field("selected", s + "]");
            }
        }
        if (hasInput)
            field("input", "{\"placeholder\":" + q(input) + ",\"text\":" + q(text) + (isPassword ? ",\"password\":true" : "") + "}");
        if (timeout > 0) field("timeout", json::number(timeout));
        if (priority >= 0) field("priority", std::to_string(priority));
        if (!backdrop.empty()) field("backdrop", q(backdrop));
        if (noModal) field("modal", "false");
        if (quiet) field("quiet", "true");
        req += "}";
    }

    const std::string path = socketPath();
    const int fd = path.empty() ? -1 : connectTo(path);
    if (fd < 0) {
        std::fprintf(stderr, "myshell-overlay: no compositor socket at %s\n", path.empty() ? "(XDG_RUNTIME_DIR unset)" : path.c_str());
        return 2;
    }
    const std::string show = "OVERLAY_SHOW " + name + " " + req;
    if (!sendLine(fd, "HELLO overlay " + std::to_string(getpid())) || !sendLine(fd, show)) {
        std::fputs("myshell-overlay: the compositor closed the connection\n", stderr);
        return 2;
    }

    // Wait for the answer. A reload closes the card ("reload") and briefly has no overlay
    // ("unavailable"): show it again, retrying for a while.
    std::string buf, result;
    auto retryUntil = std::chrono::steady_clock::time_point{};
    for (;;) {
        pollfd p{fd, POLLIN, 0};
        const int r = poll(&p, 1, 500);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) continue;
        char chunk[4096];
        const ssize_t n = recv(fd, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            std::fputs("myshell-overlay: the compositor went away\n", stderr);
            return 2;
        }
        buf.append(chunk, size_t(n));
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            const std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            const std::string err = "OVERLAY_ERROR " + name + " ", res = "EVENT:OVERLAY_RESULT " + name + " ",
                              closed = "EVENT:OVERLAY_CLOSED " + name + " ";
            if (line.rfind(err, 0) == 0) {
                const std::string why = line.substr(err.size());
                const auto now = std::chrono::steady_clock::now();
                if (why == "unavailable" && retryUntil != std::chrono::steady_clock::time_point{} && now < retryUntil) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    sendLine(fd, show);
                    continue;
                }
                std::fprintf(stderr, "myshell-overlay: %s\n", why.c_str());
                return 2;
            }
            if (line.rfind(res, 0) == 0) {
                result = line.substr(res.size());
                continue;
            }
            if (line.rfind(closed, 0) != 0) continue;  // others' events
            const std::string how = line.substr(closed.size());
            if (how == "reload") {
                retryUntil = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                sendLine(fd, show);
                continue;
            }
            std::cout << how << '\n';
            if (!result.empty()) {
                const json::Value v = json::parse(result);
                if (const json::Value *t = v.get("text"); t && t->kind == json::Value::String) std::cout << t->s << '\n';
                if (const json::Value *s = v.get("selected"); s && s->isArray())
                    for (const json::Value &id : s->a)
                        if (id.kind == json::Value::String) std::cout << id.s << '\n';
            }
            std::cout.flush();
            close(fd);
            if (how == "close" || how == "client") return 1;
            if (how == "timeout") return 5;
            return 0;
        }
    }
}
