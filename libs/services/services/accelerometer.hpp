// Which way up the machine is held, from its accelerometer.
//
// Read straight from the kernel (/sys/bus/iio/devices/*/in_accel_*, readable by anyone; its hwdb's mount matrix from udev's
// database, as text). Two axes are enough: which side is down is seen in the screen's own plane, and lying flat is that
// plane having little of gravity in it. A third axis only tells better when it is being shaken. Where the kernel has no such
// device, or a buffer holds it, iio-sensor-proxy is asked, if it runs.
//
// A sensor in the keyboard half of a folding machine (label "accel-base") isn't the screen's: never used.
#pragma once

#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace stillwater::svc::accel {

// The side of the screen that is up, in quarter turns: as wl_output's transforms count them, so 1 is "90".
enum Side { Unsure = -1, TopUp = 0, LeftUp = 1, BottomUp = 2, RightUp = 3 };

struct Sensor {
    std::string dir, name;
    std::string file[3];       // x, y, z as the sensor has them; empty: it has no such axis
    double scale[3] = {1, 1, 1}, offset[3] = {0, 0, 0};
    double mount[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    int axes = 0;
};

// The screen's accelerometer; nothing: there is none with two axes at least.
std::optional<Sensor> find(const std::string &devices, const std::string &udev);
// What it says now in the screen's axes, m/s2. False: it doesn't answer.
bool read(const Sensor &s, double out[3]);
// The side that is up by one reading. Unsure: flat, shaken, or near a corner: whatever it was stays.
Side judge(const double v[3], bool third);
bool parseMatrix(const std::string &text, double m[3][3]);  // "1, 0, 0; 0, 1, 0; 0, 0, 1"

// How a sensor sits in the machine when the system knows it wrong: `up` is the side it names while the screen is upright,
// `mirrored` that it counts the other way round.
Side corrected(Side told, int up, bool mirrored);

// Reads on a thread of its own, only while somebody watches: a sensor may take a while to answer.
class Reader {
public:
    struct State {
        std::string name;  // empty: no sensor
        int axes = 0;      // 0: iio-sensor-proxy's
        Side side = Unsure;
        bool looked = false;  // for a sensor, at all
        bool operator==(const State &) const = default;
    };
    Reader();
    ~Reader();
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;

    int fd() const { return efd_; }  // readable: drain()
    bool drain();                    // true: `state` is another
    const State &state() const { return state_; }
    void watch(bool on);
    void look();  // for a sensor again (one that came late)

private:
    void run();
    void post(const State &s);

    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false, watch_ = false, look_ = true;  // under mu_
    State posted_;                                     // under mu_
    State state_;
    int efd_ = -1;
    std::thread thread_;
};

}  // namespace stillwater::svc::accel
