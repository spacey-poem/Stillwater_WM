#include "sd_detect.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <vector>

namespace files {

namespace fs = std::filesystem;

namespace {

std::string trimCopy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return s.substr(i);
}

std::string readTrimmedFile(const fs::path &p) {
    std::ifstream in(p);
    if (!in.is_open()) return {};
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return trimCopy(std::move(content));
}

bool hasDirectSdPrefix(std::string_view name) {
    return name.rfind("mmcblk", 0) == 0 || name.rfind("mspblk", 0) == 0;
}

bool hasDirectSdDevPath(std::string_view source) {
    return source.rfind("/dev/mmcblk", 0) == 0 || source.rfind("/dev/mspblk", 0) == 0;
}

bool isUdevFlashMediaKey(std::string_view key) {
    static constexpr std::array<std::string_view, 12> kKeys = {
        "ID_DRIVE_MEDIA_FLASH_SD",
        "ID_DRIVE_MEDIA_FLASH_SDHC",
        "ID_DRIVE_MEDIA_FLASH_SDXC",
        "ID_DRIVE_MEDIA_FLASH_MMC",
        "ID_DRIVE_MEDIA_FLASH_MS",
        "ID_DRIVE_MEDIA_FLASH_CF",
        "ID_DRIVE_MEDIA_FLASH_SM",
        "ID_DRIVE_MEDIA_FLASH",
        "ID_DRIVE_FLASH_SD",
        "ID_DRIVE_FLASH_SDHC",
        "ID_DRIVE_FLASH_SDXC",
        "ID_DRIVE_FLASH_MMC",
    };
    return std::find(kKeys.begin(), kKeys.end(), key) != kKeys.end();
}

bool isUdevDescriptiveKey(std::string_view key) {
    static constexpr std::array<std::string_view, 7> kKeys = {
        "ID_MODEL",
        "ID_VENDOR",
        "ID_SERIAL",
        "ID_USB_MODEL",
        "ID_USB_VENDOR",
        "ID_USB_SERIAL",
        "ID_USB_PRODUCT",
    };
    return std::find(kKeys.begin(), kKeys.end(), key) != kKeys.end();
}

bool checkUdevDataFile(const fs::path &udevFile) {
    std::ifstream in(udevFile);
    if (!in.is_open()) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("E:", 0) != 0) continue;
        const size_t eq = line.find('=', 2);
        if (eq == std::string::npos) continue;
        const std::string_view key(line.data() + 2, eq - 2);
        const std::string_view val(line.data() + eq + 1, line.size() - eq - 1);
        if (isUdevFlashMediaKey(key) && val == "1") return true;
        if (isUdevDescriptiveKey(key) && looksLikeCardReaderText(val)) return true;
    }
    return false;
}

}  // namespace

bool looksLikeCardReaderText(std::string_view text) {
    if (text.empty()) return false;
    std::string norm;
    norm.reserve(text.size() + 2);
    norm.push_back(' ');
    bool prevSpace = true;
    for (unsigned char ch : text) {
        if (std::isalnum(ch)) {
            norm.push_back(static_cast<char>(std::tolower(ch)));
            prevSpace = false;
        } else if (!prevSpace) {
            norm.push_back(' ');
            prevSpace = true;
        }
    }
    if (!prevSpace) norm.push_back(' ');
    if (norm.size() <= 2) return false;

    static constexpr std::array<std::string_view, 22> kNeedles = {
        " card reader ",
        " cardreader ",
        " card rdr ",
        " sd card ",
        " sdcard ",
        " sd reader ",
        " sd writer ",
        " sd mmc ",
        " mmc sd ",
        " sd tf ",
        " tf sd ",
        " tf card ",
        " tf reader ",
        " microsd ",
        " micro sd ",
        " sdhc ",
        " sdxc ",
        " flash card ",
        " memory card ",
        " multi card ",
        " multicard ",
        " crw ",
    };
    for (std::string_view needle : kNeedles) {
        if (norm.find(needle) != std::string::npos) return true;
    }

    // Whole-word "sd" or "mmc" (e.g. "USB3.0 CRW-SD", "TS-RDF5 SD Transcend"),
    // padded with spaces so substrings like "ssd" or "sandisk" do not match.
    return norm.find(" sd ") != std::string::npos || norm.find(" mmc ") != std::string::npos;
}

bool isSdCardBlockDevice(std::string_view source,
                         unsigned int majorNum,
                         unsigned int minorNum,
                         bool hasDevNum,
                         const std::string &sysfsRoot,
                         const std::string &udevRoot) {
    if (hasDirectSdDevPath(source)) return true;
    if (!hasDevNum) return false;

    std::error_code ec;
    const std::string partMajMin = std::to_string(majorNum) + ":" + std::to_string(minorNum);
    const fs::path partSys = fs::path(sysfsRoot) / "dev/block" / partMajMin;
    fs::path partReal = fs::weakly_canonical(partSys, ec);
    if (ec || !fs::exists(partReal, ec)) {
        partReal = partSys;
    }

    if (hasDirectSdPrefix(partReal.filename().string())) return true;

    fs::path diskReal = partReal;
    if (fs::exists(partReal / "partition", ec) || fs::exists(partSys / "partition", ec)) {
        diskReal = partReal.parent_path();
    }

    if (hasDirectSdPrefix(diskReal.filename().string())) return true;

    const std::string diskPathStr = diskReal.string();
    if (diskPathStr.find("/mmc_host/") != std::string::npos ||
        diskPathStr.find("/rtsx_") != std::string::npos ||
        diskPathStr.find("/sdhci") != std::string::npos) {
        return true;
    }

    const fs::path devDir = diskReal / "device";
    std::string devType = readTrimmedFile(devDir / "type");
    std::transform(devType.begin(), devType.end(), devType.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (devType == "sd") return true;

    const std::string diskMajMin = readTrimmedFile(diskReal / "dev");
    if (!diskMajMin.empty() && checkUdevDataFile(fs::path(udevRoot) / "data" / ("b" + diskMajMin))) {
        return true;
    }
    if (diskMajMin != partMajMin && checkUdevDataFile(fs::path(udevRoot) / "data" / ("b" + partMajMin))) {
        return true;
    }

    if (looksLikeCardReaderText(readTrimmedFile(devDir / "model")) ||
        looksLikeCardReaderText(readTrimmedFile(devDir / "vendor"))) {
        return true;
    }

    // Walk up ancestor devices (e.g. USB interface/device) for USB `product` / `manufacturer`.
    fs::path cur = fs::weakly_canonical(devDir, ec);
    if (ec || !fs::exists(cur, ec)) cur = devDir;
    const fs::path sysRootCanon = fs::weakly_canonical(sysfsRoot, ec);
    for (int depth = 0; depth < 8; ++depth) {
        if (cur.empty() || cur == sysRootCanon || cur == fs::path(sysfsRoot) || cur == cur.root_path()) break;
        if (fs::exists(cur / "product", ec) || fs::exists(cur / "idVendor", ec) || fs::exists(cur / "busnum", ec)) {
            if (looksLikeCardReaderText(readTrimmedFile(cur / "product")) ||
                looksLikeCardReaderText(readTrimmedFile(cur / "manufacturer"))) {
                return true;
            }
        }
        cur = cur.parent_path();
    }

    return false;
}

bool isSdCardSource(const std::string &source) {
    if (hasDirectSdDevPath(source)) return true;
    if (source.rfind("/dev/", 0) != 0) return false;

    struct stat st {};
    if (stat(source.c_str(), &st) != 0 || !S_ISBLK(st.st_mode)) return false;

    return isSdCardBlockDevice(source, major(st.st_rdev), minor(st.st_rdev), true);
}

}  // namespace files
