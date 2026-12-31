// The accelerometer (services/accelerometer.*) on made-up kernel folders: two axes and three, matrices, which half it is in.
#include "services/accelerometer.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <poll.h>

using namespace stillwater::svc::accel;
namespace fs = std::filesystem;

static int failed = 0;
#define CHECK(x) do { if (!(x)) std::printf("FAIL %d: %s\n", __LINE__, #x), ++failed; } while (0)

static fs::path root;
static void put(const std::string &path, const std::string &text) {
    fs::create_directories((root / path).parent_path());
    std::ofstream(root / path) << text << "\n";
}
static std::optional<Sensor> found() { return find(root / "iio", root / "udev"); }
static void fresh() { fs::remove_all(root), fs::create_directories(root / "iio"); }
static Side now(const Sensor &s) {
    double v[3];
    return read(s, v) ? judge(v, s.axes == 3) : Side(9);
}
static Side side(double x, double y) {
    const double v[3] = {x, y, 0};
    return judge(v, false);
}
static Side side(double x, double y, double z) {
    const double v[3] = {x, y, z};
    return judge(v, true);
}

int main() {
    char tmp[] = "/tmp/accel-test-XXXXXX";
    root = mkdtemp(tmp);

    // Two axes: upright, on each side, leaning back, flat, near a corner, shaken.
    CHECK(side(0, -9.8) == TopUp && side(9.8, 0) == LeftUp && side(0, 9.8) == BottomUp && side(-9.8, 0) == RightUp);
    CHECK(side(0, -6) == TopUp && side(1, -3) == Unsure && side(0.1, -0.2) == Unsure);
    CHECK(side(7, -7) == Unsure && side(4, -8.5) == TopUp && side(8.5, -4) == LeftUp);
    CHECK(side(0, -20) == Unsure);
    // Three.
    CHECK(side(0, -6, 7.5) == TopUp && side(0, 0.3, 9.8) == Unsure && side(0, -6, 14) == Unsure && side(1, 1, 1) == Unsure);

    // A sensor turned in the machine: upright it says "left up".
    CHECK(corrected(LeftUp, 1, false) == TopUp && corrected(BottomUp, 1, false) == LeftUp && corrected(TopUp, 1, false) == RightUp);
    CHECK(corrected(LeftUp, 0, true) == RightUp && corrected(TopUp, 0, true) == TopUp && corrected(TopUp, 1, true) == LeftUp && corrected(Unsure, 2, true) == Unsure);

    double m[3][3];
    CHECK(parseMatrix("0, 1, 0; -1, 0, 0; 0, 0, 1", m) && m[0][1] == 1 && m[1][0] == -1);
    CHECK(!parseMatrix("", m) && !parseMatrix("0, 0, 0; 0, 0, 0; 0, 0, 0", m) && !parseMatrix("1, 0; 0, 1", m));

    // Two axes, nothing said of how it sits.
    fresh();
    CHECK(!found());
    put("iio/iio:device0/name", "acpi-als"), put("iio/iio:device0/in_illuminance_raw", "12");
    CHECK(!found());
    put("iio/iio:device1/name", "adxl2"), put("iio/iio:device1/in_accel_x_raw", "3"), put("iio/iio:device1/in_accel_y_raw", "-1020"), put("iio/iio:device1/in_accel_scale", "0.009577");
    auto s = found();
    CHECK(s && s->name == "adxl2" && s->axes == 2 && now(*s) == TopUp);
    put("iio/iio:device1/in_accel_x_raw", "1020"), put("iio/iio:device1/in_accel_y_raw", "0");
    CHECK(now(*s) == LeftUp);
    put("iio/iio:device1/in_accel_x_raw", "");
    CHECK(now(*s) == Side(9));
    // An offset, a scale an axis.
    put("iio/iio:device1/in_accel_x_raw", "2048"), put("iio/iio:device1/in_accel_y_raw", "1024"), put("iio/iio:device1/in_accel_offset", "-2048");
    put("iio/iio:device1/in_accel_y_scale", "0.0095"), put("iio/iio:device1/in_accel_x_scale", "0.0095");
    s = found();
    CHECK(s && now(*s) == TopUp);
    // udev's matrix, by the device's number or its name.
    put("iio/iio:device1/dev", "243:1"), put("udev/c243:1", "I:1\nE:ACCEL_MOUNT_MATRIX=-1, 0, 0; 0, -1, 0; 0, 0, -1");
    s = found();
    CHECK(s && now(*s) == BottomUp);
    fs::remove(root / "udev/c243:1"), put("udev/+iio:iio:device1", "E:ACCEL_MOUNT_MATRIX=0, 1, 0; 1, 0, 0; 0, 0, 1");
    s = found();
    CHECK(s && now(*s) == RightUp);
    // Two that are y and z by name: the plane all the same.
    fresh();
    put("iio/iio:device0/in_accel_y_raw", "0"), put("iio/iio:device0/in_accel_z_raw", "-1000"), put("iio/iio:device0/in_accel_scale", "0.0098");
    s = found();
    CHECK(s && s->axes == 2 && s->name == "iio:device0" && (now(*s) == TopUp || now(*s) == RightUp));
    // One axis is none.
    fresh();
    put("iio/iio:device0/in_accel_x_raw", "0");
    CHECK(!found());
    // A folding machine: the one in the lid, wherever it stands; the keyboard half's alone is none.
    fresh();
    for (const char *d : {"0", "1"})
        for (const char *a : {"x", "y", "z"}) put(std::string("iio/iio:device") + d + "/in_accel_" + a + "_raw", "0");
    put("iio/iio:device0/label", "accel-base");
    CHECK((s = found()) && s->dir.ends_with("device1") && s->axes == 3);
    put("iio/iio:device1/location", "base");
    CHECK(!found());
    put("iio/iio:device2/in_accel_x_raw", "0"), put("iio/iio:device2/in_accel_y_raw", "0"), put("iio/iio:device3/in_accel_x_raw", "0"), put("iio/iio:device3/in_accel_y_raw", "0");
    put("iio/iio:device3/label", "accel-display");
    CHECK((s = found()) && s->dir.ends_with("device3"));

    // The thread: found, read only while watched, turned, and gone.
    fresh();
    const auto lie = [](int x, int y) { put("iio/iio:device0/in_accel_x_raw", std::to_string(x)), put("iio/iio:device0/in_accel_y_raw", std::to_string(y)); };
    lie(0, -1000), put("iio/iio:device0/name", "two"), put("iio/iio:device0/in_accel_scale", "0.0098");
    ::setenv("STILLWATER_IIO_DEVICES", (root / "iio").c_str(), 1), ::setenv("STILLWATER_UDEV_DATA", (root / "udev").c_str(), 1);
    ::setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    {
        Reader r;
        const auto next = [&](int ms) {
            pollfd p{r.fd(), POLLIN, 0};
            return ::poll(&p, 1, ms) > 0 && r.drain();
        };
        CHECK(next(2000) && r.state().name == "two" && r.state().axes == 2 && r.state().side == Unsure);
        CHECK(!next(700));
        r.watch(true);
        CHECK(next(2000) && r.state().side == TopUp);
        lie(1000, 0);
        CHECK(next(2000) && r.state().side == LeftUp);
        lie(0, 0);
        CHECK(!next(900) && r.state().side == LeftUp);
        r.watch(false);
        CHECK(next(900) && r.state().side == Unsure);
        lie(-1000, 0);
        CHECK(!next(900));
        fs::remove_all(root / "iio");
        r.watch(true);
        CHECK(next(6000) && r.state().name.empty() && r.state().looked);
        lie(0, 1000), put("iio/iio:device0/in_accel_scale", "0.0098");
        r.look();
        CHECK(next(2000) && !r.state().name.empty());
        CHECK(next(2000) && r.state().side == BottomUp);
    }
    fs::remove_all(root);
    std::printf(failed ? "%d failed\n" : "ok\n", failed);
    return failed != 0;
}
