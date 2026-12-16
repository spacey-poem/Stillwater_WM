// $XDG_RUNTIME_DIR/myshell-settings.sock: the daemon's line protocol
// (wire.hpp for the escaping). Replies come in request order.
//
//   HELLO <client>                  OK settingsd <protocol version>
//   PING                            PONG
//   DOMAINS                         DOMAIN <name> <path> ... END
//   GET <domain> <key>              VALUE <domain> <key> <value> | NONE <domain> <key>
//   DUMP <domain> [prefix]          VALUE ... END
//   SET <domain> <key> <value...>   OK | ERR <why>
//   UNSET <domain> <key>            OK | ERR <why>
//   WATCH <domain|*> [prefix]       OK, then EVENT:CHANGED <domain> <key> <value>
//                                   and EVENT:REMOVED <domain> <key>
//   UNWATCH                         OK (every watch)
//   SERVICES                        SERVICE <name> ... END
//   STATE <service>                 STATE <service> <json> | ERR <why>
//   SUBSCRIBE <service|*>           OK, the STATE now, then EVENT:STATE <service> <json>
//                                   on each change
//   UNSUBSCRIBE                     OK
//   DO <service> <verb> [args...]   OK [json] | ERR <why>
//
// Anything else: ERR unknown command.
#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

namespace settingsd {

class Daemon;

class Server {
public:
    static constexpr int kProtocol = 1;

    explicit Server(Daemon &d);
    ~Server();
    // false: another daemon answers on the socket, or it can't be bound.
    bool listen(const std::string &path);
    const std::string &path() const { return path_; }

    void broadcastState(const std::string &service, const std::string &json);

private:
    struct Watch {
        std::string domain, prefix;
    };
    struct Client {
        int fd = -1, watch = -1;
        std::string in, out, name;
        std::vector<Watch> watches;
        std::set<std::string> subs;  // services; "*" for all
        bool dead = false;
    };
    void accept();
    void onReadable(int fd);
    void onWritable(int fd);
    void flush(Client &c);
    void handle(Client &c, const std::string &line);
    void send(Client &c, const std::string &line);
    void close(int fd);
    void onStoreChange(const std::string &domain, const std::string &key, const std::string *value);

    Daemon &d_;
    std::string path_;
    int fd_ = -1, watch_ = -1, listener_ = -1;
    std::map<int, Client> clients_;
};

}  // namespace settingsd
