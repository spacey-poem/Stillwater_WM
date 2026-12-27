// Settings > Connections > Stillwater network: the network broker (docs/network.md) asked from a thread of its own, every
// second while the page shows and never else; the last answers in a snapshot.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace settings {

struct NetBrokerView {
    enum State { Asking, None, Down, Old, Here };  // never installed; doesn't answer; from before the kept log
    struct Conn {
        uint64_t id = 0;
        std::string who, host, address, via, result;  // result: open | closed | cut | why it was refused
        int port = 0;
        bool verified = false;
        double start = 0, end = 0, up = 0, down = 0;  // wall clock, ms
        bool refused() const { return result != "open" && result != "closed" && result != "cut"; }
        bool operator==(const Conn &) const = default;
    };
    struct Row {  // over the days asked for
        std::string who, host, why;
        double up = 0, down = 0, last = 0;
        int times = 0, refused = 0;
        bool operator==(const Row &) const = default;
    };
    struct Request {
        double time = 0, bytes = 0, ms = 0;
        std::string who, method, url, error;
        int status = 0;
        bool operator==(const Request &) const = default;
    };
    State state = Asking;
    int open = 0;
    bool managedBroken = false, locked = false;
    std::set<std::string> off, managed;
    // The way out and another server (system/net/policy.hpp): the person's, and the administrator's before it.
    std::map<std::string, std::string> route, managedRoute, replace, managedReplace;
    std::set<std::string> unmetered, managedUnmetered;
    bool ways = false;  // the service knows of them (an older one doesn't)
    std::vector<std::string> links;
    std::string adapter, adapterWhy;  // sw0: "off" | "up" | "down"
    std::string sent, refused;        // the last thing asked of it, and why it said no
    std::vector<Conn> recent;  // the newest first
    std::vector<Row> usage;    // most bytes first
    double upToday = 0, downToday = 0;
    int refusedToday = 0;
    bool recording = false;
    std::vector<Request> requests;  // the newest first; gone when recording stops

    // Whether a key is off, and by whom: 0 on, 1 the person, 2 the administrator.
    int offBy(const std::string &key) const { return managedBroken || managed.count(key) ? 2 : off.count(key) ? 1 : 0; }
    bool operator==(const NetBrokerView &) const = default;
};

class NetBroker {
public:
    ~NetBroker() { stop(); }
    bool start();
    void stop();
    int fd() const { return outFd_; }
    bool take(NetBrokerView &out);

    void show(bool on);      // the page is there; off ends the recording too
    void days(int n);        // what usage is over
    void record(bool on);
    void send(std::string line);  // OFF, ON, CLEAR; asked again right after

    static void parse(const std::string &status, const std::string &recent, const std::string &usage, NetBrokerView &out);
    static bool parseRequest(const std::string &line, NetBrokerView::Request &out);

private:
    void run();
    void wake();

    int wakeFd_ = -1, outFd_ = -1;
    std::thread worker_;
    std::mutex mu_;
    bool stop_ = false, shown_ = false, record_ = false, fresh_ = false;
    int days_ = 1;
    std::vector<std::string> lines_;
    NetBrokerView view_;
};

}  // namespace settings
