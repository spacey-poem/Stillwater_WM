#include "sd_detect.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

int failures = 0;

void check(const char *what, bool ok) {
    if (ok) return;
    ++failures;
    std::printf("FAIL: %s\n", what);
}

void writeFile(const fs::path &p, const std::string &content) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p);
    out << content;
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("files-neo-sd-detect-test-" + std::to_string(getpid()));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

}  // namespace

int main() {
    using namespace files;

    // 1. String-matching positives
    check("model Card Reader", looksLikeCardReaderText("Card  Reader    "));
    check("serial Multiple_Card_Reader", looksLikeCardReaderText("Multiple_Card_Reader_058F63666485-0:0"));
    check("usb product Flash Card Reader/Writer", looksLikeCardReaderText("Flash Card Reader/Writer"));
    check("USB3.0 CRW-SD", looksLikeCardReaderText("USB3.0 CRW-SD"));
    check("SD/MMC", looksLikeCardReaderText("SD/MMC"));
    check("TS-RDF5 SD Transcend", looksLikeCardReaderText("TS-RDF5 SD Transcend"));
    check("MicroSD Reader", looksLikeCardReaderText("MicroSD Reader"));
    check("SDXC UHS-II", looksLikeCardReaderText("SDXC UHS-II"));

    // 2. String-matching negatives (USB drives, SSDs, HDDs)
    check("USB3.0 high speed is not SD", !looksLikeCardReaderText("USB3.0 high speed"));
    check("VLI Product String is not SD", !looksLikeCardReaderText("VLI Product String"));
    check("SanDisk Ultra Fit is not SD", !looksLikeCardReaderText("SanDisk Ultra Fit"));
    check("Samsung PSSD T7 is not SD", !looksLikeCardReaderText("Samsung PSSD T7"));
    check("Cruzer Blade is not SD", !looksLikeCardReaderText("Cruzer Blade"));
    check("NVMe SSD is not SD", !looksLikeCardReaderText("NVMe SSD"));
    check("empty is not SD", !looksLikeCardReaderText(""));

    // 3. Direct /dev/mmcblk and /dev/mspblk paths
    check("direct mmcblk", isSdCardBlockDevice("/dev/mmcblk0p1", 179, 1, false, "/nonexistent", "/nonexistent"));
    check("direct mspblk", isSdCardBlockDevice("/dev/mspblk0p1", 259, 0, false, "/nonexistent", "/nonexistent"));
    check("network source", !isSdCardBlockDevice("//server/share", 0, 0, false, "/nonexistent", "/nonexistent"));

    TempDir tmp;

    // 4. Symlink /dev/disk/by-uuid/... pointing to mmcblk0p1 in sysfs
    {
        const fs::path sys = tmp.path / "case_mmc_symlink/sys";
        const fs::path udev = tmp.path / "case_mmc_symlink/udev";
        const fs::path partReal = sys / "devices/platform/sdhci/mmc_host/mmc0/mmc0:aaaa/block/mmcblk0/mmcblk0p1";
        fs::create_directories(partReal);
        writeFile(partReal / "partition", "1\n");
        fs::create_directories(sys / "dev/block");
        fs::create_directory_symlink(partReal, sys / "dev/block/179:1");
        check("by-uuid symlink to mmcblk",
              isSdCardBlockDevice("/dev/disk/by-uuid/ABCD-1234", 179, 1, true, sys.string(), udev.string()));
    }

    // 5. Udev ID_DRIVE_MEDIA_FLASH_SD=1 on parent disk
    {
        const fs::path sys = tmp.path / "case_udev_media/sys";
        const fs::path udev = tmp.path / "case_udev_media/udev";
        const fs::path diskReal = sys / "devices/pci0000:00/usb1/1-1/host0/target0:0:0/0:0:0:0/block/sdc";
        const fs::path partReal = diskReal / "sdc1";
        fs::create_directories(partReal);
        writeFile(diskReal / "dev", "8:32\n");
        writeFile(partReal / "partition", "1\n");
        fs::create_directories(sys / "dev/block");
        fs::create_directory_symlink(partReal, sys / "dev/block/8:33");
        writeFile(udev / "data/b8:32", "E:ID_BUS=usb\nE:ID_DRIVE_MEDIA_FLASH_SD=1\n");
        check("udev ID_DRIVE_MEDIA_FLASH_SD",
              isSdCardBlockDevice("/dev/sdc1", 8, 33, true, sys.string(), udev.string()));
    }

    // 6. Sysfs SCSI device/model == "Card  Reader    " (without udev)
    {
        const fs::path sys = tmp.path / "case_sysfs_model/sys";
        const fs::path udev = tmp.path / "case_sysfs_model/udev";
        const fs::path usbDev = sys / "devices/pci0000:00/usb3/3-4";
        const fs::path scsiDev = usbDev / "3-4:1.0/host1/target1:0:0/1:0:0:0";
        const fs::path diskReal = scsiDev / "block/sdb";
        const fs::path partReal = diskReal / "sdb1";
        fs::create_directories(partReal);
        writeFile(diskReal / "dev", "8:16\n");
        writeFile(partReal / "partition", "1\n");
        fs::create_directory_symlink(scsiDev, diskReal / "device");
        writeFile(scsiDev / "model", "Card  Reader    \n");
        writeFile(scsiDev / "vendor", "Multiple\n");
        fs::create_directories(sys / "dev/block");
        fs::create_directory_symlink(partReal, sys / "dev/block/8:17");
        check("sysfs device/model Card Reader",
              isSdCardBlockDevice("/dev/sdb1", 8, 17, true, sys.string(), udev.string()));
    }

    // 7. USB ancestor product == "Flash Card Reader/Writer" when SCSI model is generic
    {
        const fs::path sys = tmp.path / "case_usb_product/sys";
        const fs::path udev = tmp.path / "case_usb_product/udev";
        const fs::path usbDev = sys / "devices/pci0000:00/usb3/3-4";
        const fs::path scsiDev = usbDev / "3-4:1.0/host1/target1:0:0/1:0:0:0";
        const fs::path diskReal = scsiDev / "block/sdd";
        const fs::path partReal = diskReal / "sdd1";
        fs::create_directories(partReal);
        writeFile(diskReal / "dev", "8:48\n");
        writeFile(partReal / "partition", "1\n");
        fs::create_directory_symlink(scsiDev, diskReal / "device");
        writeFile(scsiDev / "model", "Storage Device\n");
        writeFile(usbDev / "idVendor", "058f\n");
        writeFile(usbDev / "product", "Flash Card Reader/Writer\n");
        fs::create_directories(sys / "dev/block");
        fs::create_directory_symlink(partReal, sys / "dev/block/8:49");
        check("USB ancestor product Flash Card Reader/Writer",
              isSdCardBlockDevice("/dev/sdd1", 8, 49, true, sys.string(), udev.string()));
    }

    // 8. Negative case: regular USB HDD / thumb drive must NOT match
    {
        const fs::path sys = tmp.path / "case_usb_hdd/sys";
        const fs::path udev = tmp.path / "case_usb_hdd/udev";
        const fs::path usbDev = sys / "devices/pci0000:00/usb2/2-2";
        const fs::path scsiDev = usbDev / "2-2:1.0/host0/target0:0:0/0:0:0:0";
        const fs::path diskReal = scsiDev / "block/sda";
        const fs::path partReal = diskReal / "sda1";
        fs::create_directories(partReal);
        writeFile(diskReal / "dev", "8:0\n");
        writeFile(partReal / "partition", "1\n");
        fs::create_directory_symlink(scsiDev, diskReal / "device");
        writeFile(scsiDev / "model", "high speed      \n");
        writeFile(scsiDev / "vendor", "USB3.0  \n");
        writeFile(usbDev / "idVendor", "2109\n");
        writeFile(usbDev / "product", "VLI Product String\n");
        fs::create_directories(sys / "dev/block");
        fs::create_directory_symlink(partReal, sys / "dev/block/8:1");
        writeFile(udev / "data/b8:0", "E:ID_BUS=usb\nE:ID_DRIVE_THUMB=1\nE:ID_MODEL=high_speed\n");
        check("regular USB drive is not SD",
              !isSdCardBlockDevice("/dev/sda1", 8, 1, true, sys.string(), udev.string()));
    }

    if (failures > 0) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("sd_detect_test: all checks passed\n");
    return 0;
}
