// app-outside-test <permissions> <port of a server here> [hosts: "a,b"] [found stream URL|-] [URL to play]...: says what an app's
// process can still do once it is confined, a "name: result" a line. outside.py runs it and knows what is right.
#include "outside.hpp"
#include "video/mpv_api.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

namespace plugins = stillwater::plugins;

static void say(const char *what, const std::string &r) { std::printf("%s: %s\n", what, r.c_str()), std::fflush(stdout); }
static std::string err(bool ok) { return ok ? "ok" : std::strerror(errno); }

static std::string tcp(int family, int proto, uint16_t port, bool fast = false) {
    const int fd = ::socket(family, SOCK_STREAM, proto);
    if (fd < 0) return std::string("no socket: ") + std::strerror(errno);
    sockaddr_in6 a6{};
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(port), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a6.sin6_family = AF_INET6, a6.sin6_port = htons(port), a6.sin6_addr = in6addr_loopback;
    const auto *to = family == AF_INET ? reinterpret_cast<sockaddr *>(&a) : reinterpret_cast<sockaddr *>(&a6);
    const socklen_t len = family == AF_INET ? sizeof a : sizeof a6;
    const std::string r = err(fast ? ::sendto(fd, "x", 1, MSG_FASTOPEN | MSG_NOSIGNAL, to, len) == 1 : ::connect(fd, to, len) == 0);
    ::close(fd);
    return r;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    const uint16_t port = uint16_t(std::atoi(argv[2]));
    plugins::Manifest m;
    m.id = "dev.example.a";
    std::istringstream hosts(argc > 3 ? argv[3] : "");
    for (std::string h; std::getline(hosts, h, ',');) {
        plugins::NetRule r;
        std::string why;
        if (plugins::parseNetRule(h, r, why)) m.net.push_back(r);
        else say("host", why);
    }
    const uint32_t perms = (std::strstr(argv[1], "net") ? plugins::PermNet : 0) | (std::strstr(argv[1], "media") ? plugins::PermMedia : 0) |
                           (std::strstr(argv[1], "sockets") ? plugins::PermSockets : 0);
    swapp::Outside out(m, perms);
    say("confined", out.confine());
    if (std::strstr(argv[1], "hold")) {  // the proxy, for somebody else's player, until stdin ends
        say("proxy", out.proxyUrl());
        char c;
        while (::read(0, &c, 1) > 0) {}
        return 0;
    }
    say("tcp", tcp(AF_INET, 0, port));
    say("tcp6", tcp(AF_INET6, 0, port));
    say("mptcp", tcp(AF_INET, 262, port));
    say("fastopen", tcp(AF_INET, 0, port, true));
    say("udp", err(::socket(AF_INET, SOCK_DGRAM, 0) >= 0));
    say("bluetooth", err(::socket(AF_BLUETOOTH, SOCK_STREAM, 0) >= 0));
    say("io_uring", err(::syscall(SYS_io_uring_setup, 1, nullptr) >= 0));
    std::string threadSaid;
    std::thread([&] { threadSaid = tcp(AF_INET, 0, port); }).join();
    say("a thread's tcp", threadSaid);
    say("unix", err(::socket(AF_UNIX, SOCK_STREAM, 0) >= 0));

    std::string why;
    int p[2];
    if (::pipe(p) != 0) return 1;
    say("starter", out.start({"python3", swapp::resolverHelper(), std::to_string(port)}, p[1], why) > 0 ? "ok" : why);
    ::close(p[1]);
    std::string helper;
    char buf[256];
    for (ssize_t n; (n = ::read(p[0], buf, sizeof buf)) > 0;) helper.append(buf, size_t(n));
    while (!helper.empty() && helper.back() == '\n') helper.pop_back();
    say("the helper's tcp", helper);
    for (const auto &no : std::vector<std::vector<std::string>>{{"sh", "-c", "true"}, {"python3", "-c", "1"}, {"python3"}, {"xdg-open", "a", "b"}})
        say(("starter " + no[0]).c_str(), out.start(no, -1, why) > 0 ? "ok" : why);

    if (argc > 4 && std::strcmp(argv[4], "-") != 0) out.found(argv[4]);
    const auto *api = argc > 5 ? stillwater::video::mpvApi() : nullptr;
    for (int i = 5; api && i < argc; ++i) {
        why.clear();
        say("stream allowed", out.streamAllowed(argv[i], why) ? "yes" : why);
        mpv_handle *mpv = api->create();
        for (const auto &[k, v] : {std::pair{"config", "no"}, {"ao", "null"}, {"vid", "no"}, {"load-scripts", "no"}, {"ytdl", "no"}, {"idle", "yes"}, {"untimed", "yes"}, {"tls-verify", "no"}})
            api->set_option_string(mpv, k, v);
        api->initialize(mpv);
        if (const std::string via = out.proxyUrl(); !via.empty()) api->set_property_string(mpv, "http-proxy", via.c_str());
        const char *cmd[] = {"loadfile", argv[i], nullptr};
        api->command(mpv, cmd);
        std::string got = "nothing";
        for (int k = 0; k < 400; ++k) {
            const mpv_event *e = api->wait_event(mpv, 0.05);
            if (e->event_id == MPV_EVENT_FILE_LOADED) {
                got = "loaded";
                // Into the middle: another connection, and for a playlist another segment.
                const char *seek[] = {"seek", "50", "absolute-percent", nullptr};
                api->command(mpv, seek);
            } else if (e->event_id == MPV_EVENT_PLAYBACK_RESTART && got == "loaded") {
                double at = 0;
                api->get_property(mpv, "time-pos", MPV_FORMAT_DOUBLE, &at);
                if (at > 1) {
                    got = "plays from the middle";
                    break;
                }
            } else if (e->event_id == MPV_EVENT_END_FILE && static_cast<mpv_event_end_file *>(e->data)->reason != MPV_END_FILE_REASON_REDIRECT) {
                got += ", ended";
                break;
            }
        }
        say("played", got);
        api->terminate_destroy(mpv);
    }
}
