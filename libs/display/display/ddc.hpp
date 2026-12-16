// DDC/CI: an external monitor's own settings over its video cable's I2C
// lines (/dev/i2c-N, the kernel's i2c-dev), here its brightness (VCP 0x10).
// Native, no ddcutil: the packets are a few bytes each.
//
//   The bus     the connector's own adapter in sysfs (card*-<name>/ddc, or
//               an i2c-N folder under the connector, as DisplayPort's AUX
//               channel shows), else the /dev/i2c-* whose EDID (address
//               0x50) is the connector's edid file (drivers that show no
//               adapter link).
//   Access      /dev/i2c-* is root's by default: the `ddc` system service
//               (system/ddc) loads i2c-dev at boot and tags the display
//               adapters' buses `uaccess`, so the person on screen may open them.
//   Timing      DDC/CI is slow by design: 40 ms between a request and its
//               reply, 50 ms after a write. Every call here blocks: run them
//               on a thread (MonitorBrightness's worker).
//
// MYSHELL_DDC_FAKE=DIR replaces the hardware for tests: DIR/<connector>
// holds "current max"; a connector with no file doesn't answer.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::iface::ddc {

constexpr uint8_t kAddress = 0x37;      // DDC/CI (7-bit)
constexpr uint8_t kEdidAddress = 0x50;  // the EDID EEPROM
constexpr uint8_t kVcpBrightness = 0x10;

// The packets (what goes after the I2C address byte), checksums included.
std::vector<uint8_t> getVcpRequest(uint8_t code);
std::vector<uint8_t> setVcpRequest(uint8_t code, uint16_t value);
// A Get VCP Feature reply: true with current and maximum when it is one
// for `code` with no error. `err` says why not ("busy" for a null message).
bool parseVcpReply(const uint8_t *data, size_t size, uint8_t code, uint16_t &current, uint16_t &maximum, std::string *err = nullptr);

// Where a connector's DDC/CI goes: "/dev/i2c-N", a fake's "fake:<path>",
// or "" with `why`. Blocks for the EDID scan when sysfs shows no link.
std::string findBus(const std::string &connector, std::string *why = nullptr);

// One open bus. Every call retries a few times (monitors drop requests).
class Bus {
public:
    Bus() = default;
    ~Bus();
    Bus(const Bus &) = delete;
    Bus &operator=(const Bus &) = delete;

    bool open(const std::string &bus, std::string *why = nullptr);
    void close();
    bool isOpen() const { return fd_ >= 0 || !fake_.empty(); }
    const std::string &path() const { return path_; }

    bool getVcp(uint8_t code, uint16_t &current, uint16_t &maximum, std::string *why = nullptr);
    bool setVcp(uint8_t code, uint16_t value, std::string *why = nullptr);

private:
    bool transact(const std::vector<uint8_t> &req, uint8_t *reply, size_t replySize, std::string *why);
    void pace(int ms);

    int fd_ = -1;
    std::string path_, fake_;
    uint64_t readyAtMs_ = 0;  // the monitor wants this long between commands
};

}  // namespace stillwater::iface::ddc
