#include "services/disk_cleanup.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace stillwater::svc {
namespace fs = std::filesystem;
namespace {

std::string trimStr(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string jsonEscape(const std::string &s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else o += c;
    }
    o += '"';
    return o;
}

std::string findExe(const std::string &name) {
    if (name.empty()) return {};
    if (name.find('/') != std::string::npos) {
        return ::access(name.c_str(), X_OK) == 0 ? name : std::string();
    }
    std::vector<std::string> dirs;
    if (const char *pathEnv = std::getenv("PATH")) {
        std::istringstream ss(pathEnv);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (!dir.empty()) dirs.push_back(dir);
        }
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        dirs.push_back(std::string(home) + "/.local/bin");
    }
    for (const auto &d : dirs) {
        const std::string full = d + "/" + name;
        if (::access(full.c_str(), X_OK) == 0) return full;
    }
    return {};
}

std::vector<std::string> splitShellWords(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    bool inSingle = false, inDouble = false, esc = false, hasTok = false;
    for (char c : s) {
        if (esc) {
            cur += c;
            esc = false;
            hasTok = true;
        } else if (c == '\\' && !inSingle) {
            esc = true;
            hasTok = true;
        } else if (c == '\'' && !inDouble) {
            inSingle = !inSingle;
            hasTok = true;
        } else if (c == '"' && !inSingle) {
            inDouble = !inDouble;
            hasTok = true;
        } else if (std::isspace(static_cast<unsigned char>(c)) && !inSingle && !inDouble) {
            if (hasTok) {
                out.push_back(std::move(cur));
                cur.clear();
                hasTok = false;
            }
        } else {
            cur += c;
            hasTok = true;
        }
    }
    if (hasTok) out.push_back(std::move(cur));
    return out;
}

std::string baseName(const std::string &path) {
    const size_t sl = path.rfind('/');
    return sl == std::string::npos ? path : path.substr(sl + 1);
}

bool isPathAllowedForRm(const std::string &rawPath) {
    if (rawPath.empty() || rawPath[0] != '/') return false;
    if (rawPath.find("..") != std::string::npos) return false;
    std::string home;
    if (const char *h = std::getenv("HOME"); h && *h) home = h;

    auto startsWith = [](const std::string &s, const std::string &p) {
        return s.size() > p.size() && s.compare(0, p.size(), p) == 0 && s[p.size()] == '/';
    };
    if (startsWith(rawPath, "/var/cache") || startsWith(rawPath, "/var/tmp") ||
        startsWith(rawPath, "/var/log") || startsWith(rawPath, "/tmp")) {
        return true;
    }
    if (!home.empty()) {
        for (const char *sub : {"/.cache", "/.local/share/Trash", "/.npm", "/.cargo/registry/cache",
                                "/.cargo/registry/src", "/.rustup/tmp", "/.gradle/caches",
                                "/.m2/repository", "/Downloads"}) {
            if (startsWith(rawPath, home + sub) || rawPath == home + sub) return true;
        }
    }
    return false;
}

std::string buildScanPrompt(const std::string &findingsFile, const std::string &spaceStr) {
    std::ostringstream ss;
    ss << "You are auditing this Linux desktop for disk space that can be reclaimed. The root filesystem has "
       << spaceStr << ".\n\n"
       << "Rules\n"
       << "- READ-ONLY investigation. Never delete, modify or install anything. Never use sudo or pkexec: "
          "measure what you can read as the normal user; for root-only paths use the owning tool's own report "
          "where one exists (e.g. dnf5 --assumeno, flatpak list --unused, journalctl --disk-usage, podman system df).\n"
       << "- Be quick: aim to finish in about 5-8 minutes. Measure with `du -sb -x`, run independent measurements "
          "together, never scan the whole filesystem with find, and do not write helper scripts.\n"
       << "- Cover at least: ~/.cache and browser/Electron caches, ~/.config app caches, package-manager caches "
          "(dnf5, flatpak unused runtimes, snap, pip, npm/yarn/pnpm, cargo/rustup, go, gradle/maven, conda), "
          "container images/volumes, old kernels, journal logs, coredumps, /var/tmp, trash, build directories "
          "and node_modules, VM/ISO/disk images, and large forgotten files in Downloads.\n"
       << "- Verify before you report: every item must exist and every bytes value must come from a measurement you made.\n\n"
       << "Items (only those >= 50 MB). Per item:\n"
       << "- category: one of Package manager, Browser, Developer tools, Application cache, Desktop cache, Logs, "
          "Trash, Toolchain, Runtime, Container, Kernel, Build output, Large file, Other\n"
       << "- title: short specific name (e.g. \"Chrome cache\", \"Old kernels\")\n"
       << "- description: 1-2 plain sentences explaining what it is and what is lost\n"
       << "- command: ONE non-interactive shell command doing that cleanup. Prefer the owning tool's clean "
          "command over rm -rf. When using rm, use explicit absolute paths (no ~, no $HOME, no ..). No sudo/pkexec.\n"
       << "- elevated: true if it needs root\n"
       << "- bytes: measured reclaimable bytes (integer)\n"
       << "- risk: \"safe\" or \"caution\"\n\n"
       << "Report as you go: the moment you verify an item, append ONE line of compact JSON "
          "(keys: category, title, description, command, elevated, bytes, risk) to "
       << findingsFile << ", using:\n"
       << "  cat >> " << findingsFile << " <<'EOF'\n"
       << "  {...}\n"
       << "  EOF\n"
       << "Do not wait until the end. When finished, reply with one sentence summing up what you found.";
    return ss.str();
}

std::string buildReportPrompt(const CleanupSnapshot &snap) {
    std::ostringstream facts;
    facts << "{\"free_bytes\":" << snap.freeBytes
          << ",\"total_bytes\":" << snap.totalBytes
          << ",\"freed_bytes\":" << snap.freedBytes
          << ",\"items\":[";
    for (size_t i = 0; i < snap.items.size(); ++i) {
        const auto &it = snap.items[i];
        if (i > 0) facts << ',';
        facts << "{\"title\":" << jsonEscape(it.title)
              << ",\"category\":" << jsonEscape(it.category)
              << ",\"state\":" << jsonEscape(it.state)
              << ",\"bytes\":" << it.bytes
              << ",\"freed\":" << it.freed
              << ",\"elevated\":" << (it.elevated ? "true" : "false") << "}";
    }
    facts << "]}";
    return "Write a short disk-cleanup report in plain Markdown for the owner of this computer from the JSON facts below. "
           "Do not run any commands or use any tools, and do not invent numbers. "
           "Include: a '# Cleanup report' title, a short summary, '## What was cleaned', and '## Still worth a look'. "
           "Sizes in MB or GB, under 250 words.\n\nFacts:\n" + facts.str();
}

std::string parseActivityFromStreamLine(const std::string &line) {
    const std::string t = trimStr(line);
    if (t.empty() || t[0] != '{') return {};
    const auto v = stillwater::json::parse(t);
    if (!v.isObject()) return {};
    if (const auto *msg = v.get("message"); msg && msg->isObject()) {
        if (const auto *content = msg->get("content"); content && content->isArray()) {
            for (const auto &c : content->a) {
                if (c.str("type") == "tool_use") {
                    const std::string name = c.str("name");
                    if (const auto *inp = c.get("input"); inp && inp->isObject()) {
                        std::string cmd = inp->str("command");
                        if (!cmd.empty()) {
                            if (cmd.size() > 64) cmd = cmd.substr(0, 61) + "...";
                            return "Running: " + cmd;
                        }
                    }
                    if (!name.empty()) return "Using " + name + "...";
                }
            }
        }
    }
    if (const auto *item = v.get("item"); item && item->isObject()) {
        std::string cmd = item->str("command");
        if (!cmd.empty()) {
            if (cmd.size() > 64) cmd = cmd.substr(0, 61) + "...";
            return "Running: " + cmd;
        }
    }
    return {};
}

std::string extractTextFromOutput(const std::string &raw) {
    std::istringstream ss(raw);
    std::string line, resultText, lastAssistant;
    bool sawJson = false;
    while (std::getline(ss, line)) {
        const std::string t = trimStr(line);
        if (t.empty() || t[0] != '{') continue;
        const auto v = stillwater::json::parse(t);
        if (!v.isObject()) continue;
        sawJson = true;
        if (const auto *res = v.get("result"); res && res->kind == stillwater::json::Value::String && !res->s.empty()) {
            resultText = res->s;
        }
        if (const auto *msg = v.get("message"); msg && msg->isObject()) {
            if (const auto *content = msg->get("content"); content && content->isArray()) {
                for (const auto &c : content->a) {
                    if (c.str("type") == "text" && !c.str("text").empty()) {
                        lastAssistant = c.str("text");
                    }
                }
            }
        }
    }
    if (!resultText.empty()) return trimStr(resultText);
    if (!lastAssistant.empty()) return trimStr(lastAssistant);
    return sawJson ? std::string() : trimStr(raw);
}

}  // namespace

DiskCleanup::DiskCleanup() {
    eventFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    loadState();
    refreshSpace();
}

DiskCleanup::~DiskCleanup() {
    cancelScan();
    if (worker_.joinable()) worker_.join();
    if (reportWorker_.joinable()) reportWorker_.join();
    if (eventFd_ >= 0) ::close(eventFd_);
}

void DiskCleanup::notify() {
    if (eventFd_ >= 0) {
        const uint64_t one = 1;
        if (::write(eventFd_, &one, sizeof one) < 0) {}
    }
}

bool DiskCleanup::take(CleanupSnapshot &out) {
    std::lock_guard lock(mu_);
    if (!dirty_) return false;
    out = snap_;
    dirty_ = false;
    return true;
}

CleanupSnapshot DiskCleanup::snapshot() const {
    std::lock_guard lock(mu_);
    return snap_;
}

std::string DiskCleanup::stateDir() {
    if (const char *env = std::getenv("MYSHELL_CLEANUP_DIR"); env && *env) return env;
    std::string state;
    if (const char *s = std::getenv("XDG_STATE_HOME"); s && *s) state = s;
    else if (const char *h = std::getenv("HOME"); h && *h) state = std::string(h) + "/.local/state";
    if (state.empty()) return {};
    return state + "/myshell/cleanup";
}

namespace {
std::string agentConfigPath() {
    if (const char *env = std::getenv("MYSHELL_AGENT_CONFIG"); env && *env) return env;
    std::string cfg;
    if (const char *c = std::getenv("XDG_CONFIG_HOME"); c && *c) cfg = c;
    else if (const char *h = std::getenv("HOME"); h && *h) cfg = std::string(h) + "/.config";
    if (cfg.empty()) return {};
    return cfg + "/myshell/ai_agent.json";
}
}  // namespace

AgentConfig DiskCleanup::loadAgentConfig() {
    AgentConfig out;
    const std::string path = agentConfigPath();
    if (path.empty()) return out;
    std::ifstream in(path);
    if (!in) return out;
    std::ostringstream ss;
    ss << in.rdbuf();
    const auto v = stillwater::json::parse(ss.str());
    if (!v.isObject()) return out;
    out.selectedAgent = v.str("selectedAgent", "auto");
    out.customCommand = v.str("customCommand");
    return out;
}

void DiskCleanup::saveAgentConfig(const AgentConfig &cfg) {
    const std::string path = agentConfigPath();
    if (path.empty()) return;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return;
        f << "{\"selectedAgent\":" << jsonEscape(cfg.selectedAgent)
          << ",\"customCommand\":" << jsonEscape(cfg.customCommand) << "}";
        if (!f.flush()) return;
    }
    std::rename(tmp.c_str(), path.c_str());
}

std::string DiskCleanup::resolveAgentCommand(const AgentConfig &cfg, std::string *resolvedIdOut) {
    if (cfg.selectedAgent == "custom") {
        const std::string cmd = trimStr(cfg.customCommand);
        if (resolvedIdOut) *resolvedIdOut = cmd.empty() ? std::string() : std::string("custom");
        return cmd;
    }
    const auto agents = detectAgents();
    std::string want = cfg.selectedAgent;
    if (want == "auto" || want.empty()) {
        for (const auto &a : agents) {
            if (a.available()) {
                if (resolvedIdOut) *resolvedIdOut = a.id;
                return a.path;
            }
        }
        if (resolvedIdOut) resolvedIdOut->clear();
        return {};
    }
    for (const auto &a : agents) {
        if (a.id == want && a.available()) {
            if (resolvedIdOut) *resolvedIdOut = a.id;
            return a.path;
        }
    }
    if (resolvedIdOut) resolvedIdOut->clear();
    return {};
}

std::string DiskCleanup::runtimeFile() {
    std::string rt;
    if (const char *r = std::getenv("XDG_RUNTIME_DIR"); r && *r) rt = r;
    else rt = "/tmp";
    return rt + "/stillwater-cleanup-scan-" + std::to_string(::getpid()) + ".jsonl";
}

std::pair<int64_t, int64_t> DiskCleanup::querySpace() {
    struct statvfs st{};
    if (::statvfs("/", &st) != 0) return {0, 0};
    const int64_t total = int64_t(st.f_blocks) * int64_t(st.f_frsize);
    const int64_t avail = int64_t(st.f_bavail) * int64_t(st.f_frsize);
    return {avail, total};
}

std::vector<CleanupAgentInfo> DiskCleanup::detectAgents() {
    return {
        {"agy", "Antigravity (agy)", findExe("agy")},
        {"claude", "Claude Code (claude)", findExe("claude")},
        {"codex", "Codex (codex)", findExe("codex")},
    };
}

std::vector<std::string> DiskCleanup::buildAgentArgv(const std::string &agentId,
                                                      const std::string &exeOrTemplate,
                                                      const std::string &prompt,
                                                      bool allowTools) {
    if (agentId == "agy") {
        std::vector<std::string> argv = {exeOrTemplate, "--sandbox"};
        if (allowTools) {
            argv.push_back("--output-format");
            argv.push_back("stream-json");
        }
        argv.push_back("-p");
        argv.push_back(prompt);
        return argv;
    }
    if (agentId == "claude") {
        std::vector<std::string> argv = {exeOrTemplate, "-p", prompt};
        if (allowTools) {
            argv.push_back("--output-format");
            argv.push_back("stream-json");
            argv.push_back("--verbose");
            argv.push_back("--allowedTools");
            argv.push_back("Bash,Read");
        } else {
            argv.push_back("--tools");
            argv.push_back("");
        }
        return argv;
    }
    if (agentId == "codex") {
        std::vector<std::string> argv = {exeOrTemplate, "exec", "--sandbox", "read-only"};
        if (allowTools) argv.push_back("--json");
        argv.push_back(prompt);
        return argv;
    }
    auto words = splitShellWords(exeOrTemplate);
    if (words.empty()) return {};
    const std::string exe = findExe(words[0]);
    if (!exe.empty()) words[0] = exe;
    bool replaced = false;
    for (auto &w : words) {
        const size_t pos = w.find("{prompt}");
        if (pos != std::string::npos) {
            w.replace(pos, 8, prompt);
            replaced = true;
        }
    }
    if (!replaced) words.push_back(prompt);
    return words;
}

std::string DiskCleanup::blockReason(const std::string &command) {
    const std::string cmd = trimStr(command);
    if (cmd.empty()) return "No command provided";
    for (const char *bad : {";", "&&", "||", "|", "`", "$(", ">", "<", "\n"}) {
        if (cmd.find(bad) != std::string::npos) {
            return std::string("Contains disallowed shell operator '") + bad + "'";
        }
    }
    const auto argv = splitShellWords(cmd);
    if (argv.empty()) return "Empty command";
    const std::string prog = baseName(argv[0]);
    if (prog == "sudo" || prog == "pkexec" || prog == "su" || prog == "doas") {
        return "Must not invoke privilege escalation directly";
    }
    if (prog == "rm" || prog == "rmdir" || prog == "truncate") {
        int paths = 0;
        for (size_t i = 1; i < argv.size(); ++i) {
            const std::string &a = argv[i];
            if (a == "--") continue;
            if (!a.empty() && a[0] == '-') {
                if (prog == "truncate" && a == "-s" && i + 1 < argv.size()) ++i;
                continue;
            }
            if (!isPathAllowedForRm(a)) {
                return "Deletes '" + a + "', outside allowed cache/log/trash/temp locations";
            }
            ++paths;
        }
        if (paths == 0) return "'" + prog + "' names nothing to remove";
    }
    return {};
}

std::string DiskCleanup::formatSize(int64_t bytes) {
    if (bytes <= 0) return "0 MB";
    static constexpr const char *kUnits[] = {"B", "kB", "MB", "GB", "TB"};
    double v = double(bytes);
    int i = 0;
    while (v >= 1000.0 && i < 4) {
        v /= 1000.0;
        ++i;
    }
    char buf[32];
    if (i >= 2) std::snprintf(buf, sizeof buf, "%.1f %s", v, kUnits[i]);
    else std::snprintf(buf, sizeof buf, "%d %s", int(std::llround(v)), kUnits[i]);
    return buf;
}

void DiskCleanup::setAgent(const std::string &agentId, const std::string &customCommand) {
    std::lock_guard lock(mu_);
    snap_.selectedAgent = agentId;
    snap_.customCommand = customCommand;
    snap_.agents = detectAgents();
    if (agentId == "custom") {
        snap_.activeAgent = customCommand;
    } else if (agentId == "auto") {
        snap_.activeAgent.clear();
        for (const auto &a : snap_.agents) {
            if (a.available()) {
                snap_.activeAgent = a.id;
                break;
            }
        }
    } else {
        snap_.activeAgent = agentId;
    }
    saveAgentConfig({agentId, customCommand});
    saveStateLocked();
    dirty_ = true;
    notify();
}

void DiskCleanup::refreshSpace() {
    const auto [avail, total] = querySpace();
    std::lock_guard lock(mu_);
    snap_.agents = detectAgents();
    if (snap_.selectedAgent == "auto") {
        snap_.activeAgent.clear();
        for (const auto &a : snap_.agents) {
            if (a.available()) {
                snap_.activeAgent = a.id;
                break;
            }
        }
    } else if (snap_.selectedAgent == "custom") {
        snap_.activeAgent = snap_.customCommand;
    } else {
        snap_.activeAgent.clear();
        for (const auto &a : snap_.agents) {
            if (a.id == snap_.selectedAgent && a.available()) {
                snap_.activeAgent = a.id;
                break;
            }
        }
    }
    snap_.freeBytes = avail;
    snap_.totalBytes = total;
    dirty_ = true;
    notify();
}

void DiskCleanup::markItemState(const std::string &id, const std::string &state, int64_t freedDelta) {
    const auto [avail, total] = querySpace();
    std::lock_guard lock(mu_);
    snap_.freeBytes = avail;
    snap_.totalBytes = total;
    for (auto &it : snap_.items) {
        if (it.id == id) {
            it.state = state;
            if (freedDelta > 0) {
                it.freed += freedDelta;
                snap_.freedBytes += freedDelta;
            }
            break;
        }
    }
    saveStateLocked();
    dirty_ = true;
    notify();
}

void DiskCleanup::clearItems() {
    std::lock_guard lock(mu_);
    snap_.items.clear();
    snap_.freedBytes = 0;
    snap_.scanState = "idle";
    snap_.scanError.clear();
    saveStateLocked();
    dirty_ = true;
    notify();
}

void DiskCleanup::startScan() {
    std::string resolvedId, exeOrTpl;
    int64_t freeB = 0, totalB = 0;
    {
        std::lock_guard lock(mu_);
        if (snap_.scanState == "running") return;
        snap_.agents = detectAgents();
        if (snap_.selectedAgent == "custom") {
            resolvedId = "custom";
            exeOrTpl = trimStr(snap_.customCommand);
        } else {
            std::string want = snap_.selectedAgent;
            if (want == "auto") {
                for (const auto &a : snap_.agents) {
                    if (a.available()) {
                        want = a.id;
                        break;
                    }
                }
            }
            for (const auto &a : snap_.agents) {
                if (a.id == want && a.available()) {
                    resolvedId = a.id;
                    exeOrTpl = a.path;
                    break;
                }
            }
        }
        if (exeOrTpl.empty()) {
            snap_.scanState = "failed";
            snap_.scanError = snap_.selectedAgent == "custom"
                ? "Enter a custom CLI command first."
                : "No supported CLI agent found (agy, claude, or codex).";
            dirty_ = true;
            notify();
            return;
        }
        const auto [avail, total] = querySpace();
        snap_.freeBytes = freeB = avail;
        snap_.totalBytes = totalB = total;
        snap_.activeAgent = resolvedId;
        snap_.scanState = "running";
        snap_.scanActivity = "Starting " + (resolvedId == "custom" ? std::string("custom agent") : resolvedId) + "…";
        snap_.scanError.clear();
        snap_.items.clear();
        snap_.freedBytes = 0;
        dirty_ = true;
        notify();
    }

    if (worker_.joinable()) worker_.join();
    cancelRequested_.store(false);
    const std::string ffile = runtimeFile();
    std::error_code ec;
    fs::remove(ffile, ec);
    worker_ = std::thread(&DiskCleanup::scanThread, this, resolvedId, exeOrTpl, ffile, freeB, totalB);
}

void DiskCleanup::cancelScan() {
    cancelRequested_.store(true);
    const int pid = childPid_.load();
    if (pid > 0) ::kill(pid, SIGTERM);
}

void DiskCleanup::readFindingsLocked(const std::string &findingsFile, size_t &offset) {
    std::ifstream in(findingsFile);
    if (!in) return;
    in.seekg(std::streamoff(offset));
    std::string line;
    while (std::getline(in, line)) {
        offset += line.size() + 1;
        const std::string t = trimStr(line);
        if (t.empty() || t[0] != '{') continue;
        const auto v = stillwater::json::parse(t);
        if (!v.isObject()) continue;
        CleanupItem item;
        item.category = v.str("category", "Other");
        item.title = v.str("title");
        item.description = v.str("description");
        item.command = v.str("command");
        if (const auto *el = v.get("elevated")) item.elevated = el->kind == stillwater::json::Value::Bool && el->b;
        item.bytes = int64_t(v.num("bytes", 0));
        if (item.title.empty() || item.bytes < 1000000) continue;
        item.risk = v.str("risk", "safe");
        item.blocked = blockReason(item.command);
        item.id = "item_" + std::to_string(snap_.items.size() + 1);
        snap_.items.push_back(std::move(item));
        dirty_ = true;
    }
}

void DiskCleanup::scanThread(std::string agentId, std::string exeOrTemplate, std::string findingsFile,
                             int64_t freeBytes, int64_t totalBytes) {
    char spaceBuf[64];
    std::snprintf(spaceBuf, sizeof spaceBuf, "%.1f GB free of %.0f GB",
                  double(freeBytes) / 1e9, double(totalBytes) / 1e9);
    const std::string prompt = buildScanPrompt(findingsFile, spaceBuf);
    const auto argv = buildAgentArgv(agentId, exeOrTemplate, prompt, true);

    int outPipe[2]{-1, -1};
    if (argv.empty() || ::pipe(outPipe) != 0) {
        std::lock_guard lock(mu_);
        snap_.scanState = "failed";
        snap_.scanError = "Failed to start CLI process.";
        dirty_ = true;
        notify();
        return;
    }

    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(outPipe[0]);
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::dup2(outPipe[1], STDERR_FILENO);
        ::close(outPipe[1]);
        std::vector<char *> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto &a : argv) cargv.push_back(const_cast<char *>(a.c_str()));
        cargv.push_back(nullptr);
        ::execvp(cargv[0], cargv.data());
        ::_exit(127);
    }

    ::close(outPipe[1]);
    if (pid < 0) {
        ::close(outPipe[0]);
        std::lock_guard lock(mu_);
        snap_.scanState = "failed";
        snap_.scanError = "fork() failed.";
        dirty_ = true;
        notify();
        return;
    }

    childPid_.store(pid);
    size_t findingsOffset = 0;
    std::string outBuf, lastLine;
    bool eof = false;
    int status = 0;
    bool exited = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(25);

    while (!eof || !exited) {
        if (cancelRequested_.load() || std::chrono::steady_clock::now() > deadline) {
            ::kill(pid, SIGTERM);
        }
        if (!eof) {
            pollfd pfd{outPipe[0], POLLIN, 0};
            if (::poll(&pfd, 1, 300) > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
                char buf[4096];
                const ssize_t n = ::read(outPipe[0], buf, sizeof buf);
                if (n <= 0) {
                    eof = true;
                } else {
                    outBuf.append(buf, size_t(n));
                    size_t nl = 0;
                    while ((nl = outBuf.find('\n')) != std::string::npos) {
                        const std::string line = outBuf.substr(0, nl);
                        outBuf.erase(0, nl + 1);
                        const std::string act = parseActivityFromStreamLine(line);
                        if (!act.empty()) {
                            std::lock_guard lock(mu_);
                            snap_.scanActivity = act;
                            dirty_ = true;
                        } else if (!trimStr(line).empty() && trimStr(line)[0] != '{') {
                            lastLine = trimStr(line);
                        }
                    }
                }
            }
        }
        {
            std::lock_guard lock(mu_);
            readFindingsLocked(findingsFile, findingsOffset);
            if (dirty_) notify();
        }
        if (!exited) {
            const pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = true;
        }
        if (eof && !exited) {
            const pid_t w = ::waitpid(pid, &status, 0);
            if (w == pid) exited = true;
        }
    }

    ::close(outPipe[0]);
    childPid_.store(-1);

    std::lock_guard lock(mu_);
    readFindingsLocked(findingsFile, findingsOffset);
    std::error_code ec;
    fs::remove(findingsFile, ec);
    snap_.scanActivity.clear();
    if (cancelRequested_.load()) {
        snap_.scanState = snap_.items.empty() ? "idle" : "done";
    } else if (snap_.items.empty() && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
        snap_.scanState = "failed";
        snap_.scanError = lastLine.empty() ? "The scan stopped before finding anything." : lastLine;
    } else {
        snap_.scanState = "done";
        snap_.scanTime = int64_t(std::time(nullptr));
        saveStateLocked();
    }
    dirty_ = true;
    notify();
}

void DiskCleanup::writeReport() {
    std::string resolvedId, exeOrTpl, prompt;
    {
        std::lock_guard lock(mu_);
        if (snap_.reportState == "writing" || snap_.items.empty()) return;
        snap_.agents = detectAgents();
        if (snap_.selectedAgent == "custom") {
            resolvedId = "custom";
            exeOrTpl = trimStr(snap_.customCommand);
        } else {
            std::string want = snap_.activeAgent.empty() ? snap_.selectedAgent : snap_.activeAgent;
            for (const auto &a : snap_.agents) {
                if (a.id == want && a.available()) {
                    resolvedId = a.id;
                    exeOrTpl = a.path;
                    break;
                }
            }
        }
        if (exeOrTpl.empty()) return;
        prompt = buildReportPrompt(snap_);
        snap_.reportState = "writing";
        snap_.reportError.clear();
        dirty_ = true;
        notify();
    }
    if (reportWorker_.joinable()) reportWorker_.join();
    reportWorker_ = std::thread(&DiskCleanup::reportThread, this, resolvedId, exeOrTpl, prompt);
}

void DiskCleanup::reportThread(std::string agentId, std::string exeOrTemplate, std::string prompt) {
    const auto argv = buildAgentArgv(agentId, exeOrTemplate, prompt, false);
    int outPipe[2]{-1, -1};
    if (argv.empty() || ::pipe(outPipe) != 0) {
        std::lock_guard lock(mu_);
        snap_.reportState = "failed";
        snap_.reportError = "Couldn't start CLI for report.";
        dirty_ = true;
        notify();
        return;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::close(outPipe[0]);
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::dup2(outPipe[1], STDERR_FILENO);
        ::close(outPipe[1]);
        std::vector<char *> cargv;
        cargv.reserve(argv.size() + 1);
        for (const auto &a : argv) cargv.push_back(const_cast<char *>(a.c_str()));
        cargv.push_back(nullptr);
        ::execvp(cargv[0], cargv.data());
        ::_exit(127);
    }
    ::close(outPipe[1]);
    std::string raw;
    if (pid > 0) {
        char buf[4096];
        ssize_t n = 0;
        while ((n = ::read(outPipe[0], buf, sizeof buf)) > 0) raw.append(buf, size_t(n));
        int st = 0;
        ::waitpid(pid, &st, 0);
    }
    ::close(outPipe[0]);
    const std::string text = extractTextFromOutput(raw);
    std::lock_guard lock(mu_);
    if (text.empty()) {
        snap_.reportState = "failed";
        snap_.reportError = "Report came back empty.";
    } else {
        snap_.reportState = "ready";
        snap_.reportText = text;
        snap_.reportTime = int64_t(std::time(nullptr));
        saveStateLocked();
    }
    dirty_ = true;
    notify();
}

void DiskCleanup::loadState() {
    const std::string dir = stateDir();
    if (!dir.empty()) {
        std::ifstream in(dir + "/cleanup.json");
        if (in) {
            std::ostringstream ss;
            ss << in.rdbuf();
            fromJson(ss.str(), snap_);
        }
    }
    const AgentConfig shared = loadAgentConfig();
    if (!shared.selectedAgent.empty()) snap_.selectedAgent = shared.selectedAgent;
    if (!shared.customCommand.empty() || shared.selectedAgent == "custom") snap_.customCommand = shared.customCommand;
}

void DiskCleanup::saveStateLocked() const {
    const std::string dir = stateDir();
    if (dir.empty()) return;
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string tmp = dir + "/cleanup.json.tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return;
        f << toJson(snap_);
        if (!f.flush()) return;
    }
    std::rename(tmp.c_str(), (dir + "/cleanup.json").c_str());
}

std::string DiskCleanup::toJson(const CleanupSnapshot &s) {
    std::ostringstream out;
    out << "{\"scanState\":" << jsonEscape(s.scanState)
        << ",\"scanActivity\":" << jsonEscape(s.scanActivity)
        << ",\"scanError\":" << jsonEscape(s.scanError)
        << ",\"scanTime\":" << s.scanTime
        << ",\"reportState\":" << jsonEscape(s.reportState)
        << ",\"reportText\":" << jsonEscape(s.reportText)
        << ",\"reportError\":" << jsonEscape(s.reportError)
        << ",\"reportTime\":" << s.reportTime
        << ",\"freeBytes\":" << s.freeBytes
        << ",\"totalBytes\":" << s.totalBytes
        << ",\"freedBytes\":" << s.freedBytes
        << ",\"selectedAgent\":" << jsonEscape(s.selectedAgent)
        << ",\"customCommand\":" << jsonEscape(s.customCommand)
        << ",\"activeAgent\":" << jsonEscape(s.activeAgent)
        << ",\"agents\":[";
    for (size_t i = 0; i < s.agents.size(); ++i) {
        const auto &a = s.agents[i];
        if (i > 0) out << ',';
        out << "{\"id\":" << jsonEscape(a.id)
            << ",\"label\":" << jsonEscape(a.label)
            << ",\"path\":" << jsonEscape(a.path) << "}";
    }
    out << "],\"items\":[";
    for (size_t i = 0; i < s.items.size(); ++i) {
        const auto &it = s.items[i];
        if (i > 0) out << ',';
        out << "{\"id\":" << jsonEscape(it.id)
            << ",\"category\":" << jsonEscape(it.category)
            << ",\"title\":" << jsonEscape(it.title)
            << ",\"description\":" << jsonEscape(it.description)
            << ",\"command\":" << jsonEscape(it.command)
            << ",\"elevated\":" << (it.elevated ? "true" : "false")
            << ",\"bytes\":" << it.bytes
            << ",\"risk\":" << jsonEscape(it.risk)
            << ",\"blocked\":" << jsonEscape(it.blocked)
            << ",\"state\":" << jsonEscape(it.state)
            << ",\"freed\":" << it.freed << "}";
    }
    out << "]}";
    return out.str();
}

bool DiskCleanup::fromJson(const std::string &json, CleanupSnapshot &out) {
    const auto v = stillwater::json::parse(json);
    if (!v.isObject()) return false;
    out = {};
    out.connected = true;
    out.scanState = v.str("scanState", "idle");
    out.scanActivity = v.str("scanActivity");
    out.scanError = v.str("scanError");
    out.scanTime = int64_t(v.num("scanTime", 0));
    out.reportText = v.str("reportText");
    out.reportTime = int64_t(v.num("reportTime", 0));
    out.reportState = v.str("reportState", out.reportText.empty() ? "none" : "ready");
    out.reportError = v.str("reportError");
    out.freeBytes = int64_t(v.num("freeBytes", 0));
    out.totalBytes = int64_t(v.num("totalBytes", 0));
    out.freedBytes = int64_t(v.num("freedBytes", 0));
    out.selectedAgent = v.str("selectedAgent", "auto");
    out.customCommand = v.str("customCommand");
    out.activeAgent = v.str("activeAgent");
    if (const auto *agents = v.get("agents"); agents && agents->isArray()) {
        for (const auto &a : agents->a) {
            out.agents.push_back({a.str("id"), a.str("label"), a.str("path")});
        }
    }
    if (const auto *arr = v.get("items"); arr && arr->isArray()) {
        for (const auto &e : arr->a) {
            CleanupItem it;
            it.id = e.str("id");
            it.category = e.str("category", "Other");
            it.title = e.str("title");
            it.description = e.str("description");
            it.command = e.str("command");
            if (const auto *el = e.get("elevated")) it.elevated = el->kind == stillwater::json::Value::Bool && el->b;
            it.bytes = int64_t(e.num("bytes", 0));
            it.risk = e.str("risk", "safe");
            it.blocked = e.str("blocked", blockReason(it.command));
            it.state = e.str("state", "pending");
            it.freed = int64_t(e.num("freed", 0));
            if (!it.title.empty()) out.items.push_back(std::move(it));
        }
        if (out.scanState == "idle" && !out.items.empty()) out.scanState = "done";
    }
    return true;
}

}  // namespace stillwater::svc
