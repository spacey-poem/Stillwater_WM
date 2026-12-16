#include <iostream>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <bpf/libbpf.h>
#include <bpf/bpf.h>
#include <signal.h>
#include <fcntl.h>
#include <poll.h>
#include <chrono>
#include <cstring>
#include <vector>
#include <algorithm>
#include <sys/stat.h>
#include <cerrno>
#include <string>
#include <unordered_map>
#include "netmon.skel.h"
#include "fswatch.h"

struct net_stat {
    __u64 rx_bytes;
    __u64 tx_bytes;
    char comm[16];
};

constexpr int kPushIntervalMs = 2000;

volatile sig_atomic_t exiting = 0;
void sig_int(int) { exiting = 1; }

static int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// What each pid's counters stood at when last sent, so pushes carry only
// what moved since.
struct Sent { __u64 rx = 0, tx = 0; };
static std::unordered_map<__u32, Sent> last_sent;

static std::string json_escape(const char *s, size_t max) {
    std::string out;
    for (size_t i = 0; i < max && s[i]; ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c < 0x20) out += ' ';
        else out += (char)c;
    }
    return out;
}

static bool pid_alive(__u32 pid) {
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
}

// One sweep of the map. Each pid whose counters moved gets a line with the
// bytes since the last sweep:
//   {"pid":n,"rx":bytes,"tx":bytes,"comm":"..."}        + ,"gone":true
// and every sweep ends with {"tick":ms} even when nothing moved, so clients
// see rates fall to zero. A pid that has exited is reported one last time
// ("gone") and deleted, so the map only holds live processes and a recycled
// pid starts from zero. With send false (no one was listening), the sweep
// only sets the baseline, so a new client's first push isn't everything
// since the last one.
static void sweep(int map_fd, std::vector<int> &clients, bool send) {
    std::vector<__u32> pids;
    __u32 key, next;
    bool first = true;
    while (bpf_map_get_next_key(map_fd, first ? nullptr : &key, &next) == 0) {
        pids.push_back(next);
        key = next;
        first = false;
    }

    std::unordered_map<__u32, Sent> seen;
    seen.reserve(pids.size());
    std::string payload;
    for (__u32 pid : pids) {
        struct net_stat stat;
        if (bpf_map_lookup_elem(map_fd, &pid, &stat) != 0) continue;
        const bool gone = !pid_alive(pid);
        if (gone) bpf_map_delete_elem(map_fd, &pid);
        else seen[pid] = { stat.rx_bytes, stat.tx_bytes };

        const auto it = last_sent.find(pid);
        // Counters below the baseline: the entry was evicted and recreated.
        const Sent base = (it != last_sent.end() && stat.rx_bytes >= it->second.rx && stat.tx_bytes >= it->second.tx)
                              ? it->second : Sent{};
        const __u64 rx = stat.rx_bytes - base.rx, tx = stat.tx_bytes - base.tx;
        if (!send || (rx == 0 && tx == 0)) continue;
        payload += "{\"pid\":" + std::to_string(pid) + ",\"rx\":" + std::to_string(rx) +
                   ",\"tx\":" + std::to_string(tx) + ",\"comm\":\"" + json_escape(stat.comm, sizeof(stat.comm)) + "\"" +
                   (gone ? ",\"gone\":true}\n" : "}\n");
    }
    last_sent.swap(seen);
    if (!send) return;
    payload += "{\"tick\":" + std::to_string(kPushIntervalMs) + "}\n";

    for (auto it = clients.begin(); it != clients.end(); ) {
        // A client that can't take a whole sweep is dropped: a half-written
        // line would corrupt the next.
        ssize_t sent = ::send(*it, payload.c_str(), payload.size(), MSG_NOSIGNAL);
        if (sent != (ssize_t)payload.size()) {
            std::cout << "Client disconnected (fd " << *it << ")\n";
            close(*it);
            it = clients.erase(it);
        } else {
            ++it;
        }
    }
}

int main(int argc, char **argv) {
    signal(SIGINT, sig_int);
    signal(SIGTERM, sig_int);
    signal(SIGPIPE, SIG_IGN);

    struct netmon_bpf *skel = netmon_bpf__open_and_load();
    if (!skel) {
        std::cerr << "Failed to open and load BPF skeleton\n";
        return 1;
    }

    if (netmon_bpf__attach(skel) != 0) {
        std::cerr << "Failed to attach BPF skeleton\n";
        netmon_bpf__destroy(skel);
        return 1;
    }

    const char *sock_path = "/run/stillwater-netmon.sock";
    unlink(sock_path);

    int server_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (server_fd < 0) {
        std::cerr << "Failed to create socket\n";
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    if (bind(server_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        std::cerr << "Failed to bind socket\n";
        return 1;
    }

    chmod(sock_path, 0666); // allow any user to connect

    if (listen(server_fd, 5) < 0) {
        std::cerr << "Failed to listen\n";
        return 1;
    }

    std::cout << "Successfully started eBPF netmon. Listening on " << sock_path << "\n";

    // Writer pids for FileTracker — see fswatch.h. Optional: netmon runs on without it.
    FsWatch fs_watch;
    fs_watch.listen("/run/stillwater-fsevents.sock");

    int map_fd = bpf_map__fd(skel->maps.app_stats);
    std::vector<int> clients;
    int64_t next_push = 0;

    // Sleeps in poll() until there's a connection, a request or a file
    // event; the 2 s push timer only runs while a netmon client is listening.
    while (!exiting) {
        std::vector<pollfd> fds;
        fds.push_back({ server_fd, POLLIN, 0 });
        for (int fd : clients) fds.push_back({ fd, POLLIN, 0 });
        fs_watch.appendPollFds(fds);

        int timeout = -1;
        if (!clients.empty()) timeout = (int)std::max<int64_t>(0, next_push - now_ms());

        if (poll(fds.data(), fds.size(), timeout) < 0) {
            if (errno == EINTR) continue;
            std::cerr << "poll: " << strerror(errno) << "\n";
            break;
        }

        // Netmon clients never send anything: readable means gone.
        for (size_t i = clients.size(); i-- > 0; ) {
            const short revents = fds[1 + i].revents;
            if (!revents) continue;
            char buf[256];
            if ((revents & (POLLHUP | POLLERR)) || recv(clients[i], buf, sizeof(buf), MSG_DONTWAIT) <= 0) {
                std::cout << "Client disconnected (fd " << clients[i] << ")\n";
                close(clients[i]);
                clients.erase(clients.begin() + i);
            }
        }

        fs_watch.handlePollFds(fds);

        if (fds[0].revents & POLLIN) {
            int client_fd;
            while ((client_fd = accept4(server_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
                if (clients.empty()) {
                    sweep(map_fd, clients, false);
                    next_push = now_ms() + kPushIntervalMs;
                }
                clients.push_back(client_fd);
                std::cout << "Client connected (fd " << client_fd << ")\n";
            }
        }

        if (!clients.empty() && now_ms() >= next_push) {
            sweep(map_fd, clients, true);
            next_push = now_ms() + kPushIntervalMs;
        }
    }

    for (int fd : clients) close(fd);
    close(server_fd);
    unlink(sock_path);
    netmon_bpf__destroy(skel);
    return 0;
}
