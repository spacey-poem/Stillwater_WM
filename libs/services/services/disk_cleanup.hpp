#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace stillwater::svc {

struct CleanupItem {
    std::string id;
    std::string category;
    std::string title;
    std::string description;
    std::string command;
    bool elevated = false;
    int64_t bytes = 0;
    std::string risk = "safe";      // "safe" | "caution"
    std::string blocked;            // non-empty if flagged by safety check
    std::string state = "pending";  // "pending" | "done" | "failed"
    int64_t freed = 0;
    bool operator==(const CleanupItem &) const = default;
};

struct CleanupAgentInfo {
    std::string id;     // "agy" | "claude" | "codex"
    std::string label;  // "Antigravity (agy)" | "Claude Code (claude)" | "Codex (codex)"
    std::string path;   // resolved executable path, empty if not installed
    bool available() const { return !path.empty(); }
    bool operator==(const CleanupAgentInfo &) const = default;
};

struct AgentConfig {
    std::string selectedAgent = "auto";  // "auto" | "agy" | "claude" | "codex" | "custom"
    std::string customCommand;
    bool operator==(const AgentConfig &) const = default;
};

struct CleanupSnapshot {
    bool connected = false;
    std::string scanState = "idle";  // "idle" | "running" | "done" | "failed"
    std::string scanActivity;
    std::string scanError;
    int64_t scanTime = 0;
    std::string reportState = "none";  // "none" | "writing" | "ready" | "failed"
    std::string reportText;
    std::string reportError;
    int64_t reportTime = 0;
    int64_t freeBytes = 0;
    int64_t totalBytes = 0;
    int64_t freedBytes = 0;
    std::string selectedAgent = "auto";  // "auto" | "agy" | "claude" | "codex" | "custom"
    std::string customCommand;
    std::string activeAgent;             // resolved agent id or custom binary
    std::vector<CleanupAgentInfo> agents;
    std::vector<CleanupItem> items;
    bool operator==(const CleanupSnapshot &) const = default;
};

// Runs AI-assisted read-only disk cleanup scans using any configured CLI
// (agy, claude, codex, or a custom command template), persists findings and
// reports to $XDG_STATE_HOME/myshell/cleanup/cleanup.json, and signals an
// eventfd whenever state changes.
class DiskCleanup {
public:
    DiskCleanup();
    ~DiskCleanup();
    DiskCleanup(const DiskCleanup &) = delete;
    DiskCleanup &operator=(const DiskCleanup &) = delete;

    int fd() const { return eventFd_; }
    bool take(CleanupSnapshot &out);
    CleanupSnapshot snapshot() const;

    void setAgent(const std::string &agentId, const std::string &customCommand);
    void refreshSpace();
    void startScan();
    void cancelScan();
    void writeReport();
    void markItemState(const std::string &id, const std::string &state, int64_t freedDelta = 0);
    void clearItems();

    static std::string toJson(const CleanupSnapshot &s);
    static bool fromJson(const std::string &json, CleanupSnapshot &out);
    static std::string blockReason(const std::string &command);
    static std::string formatSize(int64_t bytes);
    static std::vector<CleanupAgentInfo> detectAgents();
    static AgentConfig loadAgentConfig();
    static void saveAgentConfig(const AgentConfig &cfg);
    static std::string resolveAgentCommand(const AgentConfig &cfg, std::string *resolvedIdOut = nullptr);
    static std::vector<std::string> buildAgentArgv(const std::string &agentId,
                                                   const std::string &exeOrTemplate,
                                                   const std::string &prompt,
                                                   bool allowTools);

private:
    void notify();
    void loadState();
    void saveStateLocked() const;
    void scanThread(std::string agentId, std::string exeOrTemplate, std::string findingsFile, int64_t freeBytes, int64_t totalBytes);
    void reportThread(std::string agentId, std::string exeOrTemplate, std::string prompt);
    void readFindingsLocked(const std::string &findingsFile, size_t &offset);

    static std::string stateDir();
    static std::string runtimeFile();
    static std::pair<int64_t, int64_t> querySpace();

    int eventFd_ = -1;
    mutable std::mutex mu_;
    CleanupSnapshot snap_;
    bool dirty_ = false;
    std::atomic<bool> cancelRequested_{false};
    std::atomic<int> childPid_{-1};
    std::thread worker_;
    std::thread reportWorker_;
};

}  // namespace stillwater::svc
