#ifndef MYSHELL_FSWATCH_H
#define MYSHELL_FSWATCH_H

#include <cstdint>
#include <poll.h>
#include <string>
#include <unordered_map>
#include <vector>

// Root-side half of FileTracker's writer attribution (system/filetracker.h).
//
// The session's own fanotify group is unprivileged, so the kernel hands it
// pid 0 for every event and FileTracker has to race the writer through
// /proc/*/fd. This daemon already runs as root, so it listens on its behalf:
// each client of /run/stillwater-fsevents.sock gets a fanotify group of its own
// (closing the connection drops every mark it made), marks the folders it
// asks for, and is told the real writer of each file created, closed after
// writing, or moved in there.
//
// Line protocol, client -> daemon:
//   WATCH <absolute path>\n      only folders owned by the client's uid
// daemon -> client, one JSON object per line:
//   {"event":"watch","path":"...","ok":true}            or "ok":false,"error":"..."
//   {"event":"write","kind":"create"|"close_write"|"moved_to",
//    "dir":"<hex f_handle of the folder>","name":"<hex file name bytes>",
//    "pid":n,"ppid":n,"uid":n,"comm":"...",
//    "exe":"...","flatpak_id":"...","args":[...]}  (these three only for the client's own processes)
// "dir" is the same handle name_to_handle_at() gives the client for the
// folder, which FileTracker already keys its folders by — so a folder renamed
// later still resolves without telling the daemon.
//
// Battery: FAN_MODIFY is deliberately not watched (a download would wake the
// daemon per write); create/close/rename are a few events per file, and a
// repeat of the same event by the same process within a few seconds isn't
// even looked up in /proc.
class FsWatch {
public:
    ~FsWatch();

    bool listen(const char *socketPath);
    // Adds this module's fds to fds; handlePollFds() reads their revents back
    // in the same order, so nothing may be inserted between the two calls.
    void appendPollFds(std::vector<pollfd> &fds);
    void handlePollFds(const std::vector<pollfd> &fds);

private:
    struct Client {
        int sock = -1;
        int fan = -1;
        uid_t uid = 0;
        size_t marks = 0;
        bool dead = false;
        std::string in;
        std::string out;
        // dir/name/pid/kind -> steady ms it was last sent
        std::unordered_map<std::string, int64_t> recent;
    };

    void acceptClients();
    void readCommands(Client &c);
    void watch(Client &c, const std::string &path);
    void drainEvents(Client &c);
    void send(Client &c, const std::string &line);
    void flush(Client &c);

    int m_listen = -1;
    std::string m_path;
    std::vector<Client> m_clients;
    size_t m_pollBase = 0;
};

#endif // MYSHELL_FSWATCH_H
