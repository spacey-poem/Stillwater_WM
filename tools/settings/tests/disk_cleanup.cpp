#include "services/disk_cleanup.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
using stillwater::svc::CleanupSnapshot;
using stillwater::svc::DiskCleanup;

namespace {

void check(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << '\n';
        std::exit(1);
    }
}

}  // namespace

int main() {
    check(DiskCleanup::formatSize(0) == "0 MB", "formatSize 0");
    check(DiskCleanup::formatSize(250000000) == "250.0 MB", "formatSize 250MB");
    check(DiskCleanup::formatSize(1500000000LL) == "1.5 GB", "formatSize 1.5GB");

    // Command safety checks
    check(DiskCleanup::blockReason("dnf5 clean all").empty(), "allow dnf5 clean all");
    check(DiskCleanup::blockReason("flatpak uninstall --unused").empty(), "allow flatpak uninstall --unused");
    check(DiskCleanup::blockReason("journalctl --vacuum-size=100M").empty(), "allow journalctl vacuum");
    check(DiskCleanup::blockReason("rm -rf /var/cache/test-pkg").empty(), "allow rm in /var/cache");
    check(!DiskCleanup::blockReason("rm -rf /").empty(), "block rm -rf /");
    check(!DiskCleanup::blockReason("rm -rf /etc/passwd").empty(), "block rm in /etc");
    check(!DiskCleanup::blockReason("sudo dnf5 clean all").empty(), "block sudo");
    check(!DiskCleanup::blockReason("dnf5 clean all && rm -rf /").empty(), "block && chaining");
    check(!DiskCleanup::blockReason("rm -rf").empty(), "block rm with no paths");

    // Multi-CLI argv builders
    {
        const auto agy = DiskCleanup::buildAgentArgv("agy", "/usr/bin/agy", "scan prompt", true);
        check(agy.size() == 6 && agy[0] == "/usr/bin/agy" && agy[1] == "--sandbox" && agy[4] == "-p" && agy[5] == "scan prompt",
              "agy argv");

        const auto claudeScan = DiskCleanup::buildAgentArgv("claude", "/usr/bin/claude", "scan prompt", true);
        check(claudeScan.size() == 8 && claudeScan[1] == "-p" && claudeScan[2] == "scan prompt" &&
                  claudeScan[6] == "--allowedTools" && claudeScan[7] == "Bash,Read",
              "claude scan argv");

        const auto claudeRep = DiskCleanup::buildAgentArgv("claude", "/usr/bin/claude", "rep prompt", false);
        check(claudeRep.size() == 5 && claudeRep[3] == "--tools" && claudeRep[4].empty(), "claude report argv");

        const auto codex = DiskCleanup::buildAgentArgv("codex", "/usr/bin/codex", "scan prompt", true);
        check(codex.size() == 6 && codex[1] == "exec" && codex[3] == "read-only" && codex[4] == "--json" && codex[5] == "scan prompt",
              "codex argv");

        const auto customSub = DiskCleanup::buildAgentArgv("custom", "gemini -p {prompt}", "hello", true);
        check(customSub.size() == 3 && customSub[0] == "gemini" && customSub[1] == "-p" && customSub[2] == "hello",
              "custom {prompt} argv");

        const auto customApp = DiskCleanup::buildAgentArgv("custom", "my-cli --quiet", "hello", true);
        check(customApp.size() == 3 && customApp[0] == "my-cli" && customApp[1] == "--quiet" && customApp[2] == "hello",
              "custom append argv");
    }

    // End-to-end scan with a mock custom CLI script
    const fs::path tmpDir = fs::temp_directory_path() / ("sw-disk-cleanup-test-" + std::to_string(::getpid()));
    fs::remove_all(tmpDir);
    fs::create_directories(tmpDir);
    ::setenv("MYSHELL_CLEANUP_DIR", tmpDir.c_str(), 1);

    const fs::path mockCli = tmpDir / "mock-agent.sh";
    {
        std::ofstream out(mockCli);
        out << "#!/bin/sh\n"
            << "PROMPT=\"$1\"\n"
            << "OUT=$(printf '%s' \"$PROMPT\" | sed -n 's/.*cat >> \\([^ ]*\\) .*/\\1/p')\n"
            << "printf '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"name\":\"Bash\",\"input\":{\"command\":\"du -sb /var/cache\"}}]}}\\n'\n"
            << "cat >> \"$OUT\" <<'EOF'\n"
            << "{\"category\":\"Package manager\",\"title\":\"DNF cache\",\"description\":\"Cached package metadata\",\"command\":\"dnf5 clean all\",\"elevated\":true,\"bytes\":120000000,\"risk\":\"safe\"}\n"
            << "EOF\n";
    }
    ::chmod(mockCli.c_str(), 0755);

    {
        DiskCleanup dc;
        dc.setAgent("custom", mockCli.string());
        dc.startScan();

        CleanupSnapshot snap;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            pollfd pfd{dc.fd(), POLLIN, 0};
            ::poll(&pfd, 1, 100);
            uint64_t val = 0;
            (void)::read(dc.fd(), &val, sizeof val);
            dc.take(snap);
            if (snap.scanState == "done" || snap.scanState == "failed") break;
        }
        check(snap.scanState == "done", "mock scan finished");
        check(snap.items.size() == 1, "mock scan produced 1 item");
        check(snap.items[0].title == "DNF cache" && snap.items[0].elevated && snap.items[0].bytes == 120000000,
              "mock item fields");
        check(snap.items[0].blocked.empty(), "mock item command allowed");
        dc.markItemState(snap.items[0].id, "done", 50000000);
    }

    // Verify persistence across reload
    {
        DiskCleanup reloaded;
        CleanupSnapshot snap;
        reloaded.take(snap);
        check(snap.selectedAgent == "custom", "reloaded agent");
        check(snap.items.size() == 1 && snap.items[0].state == "done", "reloaded item state");
        check(snap.freedBytes == 50000000, "reloaded freedBytes");
    }

    fs::remove_all(tmpDir);
    std::cout << "DiskCleanup safety checks, multi-CLI argv, scan, and persistence verified\n";
    return 0;
}
