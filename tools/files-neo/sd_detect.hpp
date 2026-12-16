#pragma once

#include <string>
#include <string_view>

namespace files {

// Returns true when `text` (a SCSI/USB/udev model, vendor, product, or serial string)
// describes an SD / memory-card reader rather than a generic USB drive or HDD.
bool looksLikeCardReaderText(std::string_view text);

// Lower-level probe used by isSdCardSource() and unit tests with a synthetic sysfs/udev tree.
bool isSdCardBlockDevice(std::string_view source,
                         unsigned int majorNum,
                         unsigned int minorNum,
                         bool hasDevNum,
                         const std::string &sysfsRoot = "/sys",
                         const std::string &udevRoot = "/run/udev");

// Returns true when a mounted block device `source` (e.g. "/dev/mmcblk0p1", "/dev/sdb1",
// or "/dev/disk/by-uuid/...") is an SD / memory card (either direct MMC/SD or via a card reader).
bool isSdCardSource(const std::string &source);

}  // namespace files
