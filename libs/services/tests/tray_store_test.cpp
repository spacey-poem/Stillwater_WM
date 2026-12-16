#include "services/tray_store.hpp"

#include <cassert>
#include <filesystem>
#include <unistd.h>

using namespace stillwater::svc;

int main() {
    const std::string path = "/tmp/sw_tray_store_test_" + std::to_string(getpid()) + ".ini";
    std::filesystem::remove(path);

    {
        TrayStore s(path);
        assert(!s.load());
        assert(s.recordSeen("stillwater-test-tray", "Stillwater Test Tray", "network-wireless"));
        assert(s.records().size() == 1);
        assert(!s.isHidden("stillwater-test-tray"));

        assert(s.setHidden("stillwater-test-tray", true));
        assert(s.isHidden("stillwater-test-tray"));
    }

    {
        TrayStore s2(path);
        assert(s2.load());
        assert(s2.records().size() == 1);
        assert(s2.records()[0].title == "Stillwater Test Tray");
        assert(s2.records()[0].iconName == "network-wireless");
        assert(s2.isHidden("stillwater-test-tray"));

        assert(s2.setHidden("stillwater-test-tray", false));
        assert(!s2.isHidden("stillwater-test-tray"));

        assert(s2.forget("stillwater-test-tray"));
        assert(s2.records().empty());
    }

    std::filesystem::remove(path);
    return 0;
}
