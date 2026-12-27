#pragma once
// Built-in asynchronous LLM menu-map generator using the local `agy` CLI (`agy -p`).
// Captures the target app's snapshot before spawning, runs `agy` off the compositor thread
// with execvp (no shell), enforces the JSON schema via --json-schema, and delivers raw stdout
// back for deterministic validation (validateAppMenuConfig).
//
// Zero runtime overhead when idle; destructor cancels and joins any active worker so plugin
// hot-reloads never leak a thread or child process.

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace stillwater::svc {

// Compact JSON Schema embedded directly so the plugin never depends on checkout paths.
extern const char kAppMenuConfigSchema[];

// Builds the strict-grounding prompt from an app snapshot JSON string.
std::string buildAppMenuPrompt(std::string_view snapshotJson);

// Finds small, safe, plain-text keymap/shortcut config excerpts under $XDG_CONFIG_HOME
// for apps without an accessibility tree (e.g., Blender, GIMP, Krita). Skips binaries/secrets
// and caps output at 8 KiB total.
std::string findAppKeymapHints(std::string_view appId, std::string_view appName,
                               std::string_view configHome = "");

// Builds a shortcuts-only generation prompt for apps exposing no AT-SPI or dbusmenu controls.
std::string buildAppMenuShortcutPrompt(std::string_view appId, std::string_view appName,
                                       std::string_view windowTitle, std::string_view keymapHints = "");

// Unwraps `agy --output-format json` envelope (prefers `structured_output`, falls back to `response`).
// Returns false and fills `error` if the envelope reports a non-SUCCESS status.
bool unwrapAgyJsonOutput(std::string_view raw, std::string &configJson, std::string &error);

// Finds the `agy` binary in PATH, falling back to $HOME/.local/bin/agy, /usr/local/bin/agy, /usr/bin/agy.
std::string findAgyBinary();

struct AppMenuGenResult {
    bool ok = false;
    int exitCode = -1;
    std::string output;
    std::string error;
};

class AppMenuGenerator {
public:
    AppMenuGenerator() = default;
    ~AppMenuGenerator() { cancel(); }
    AppMenuGenerator(const AppMenuGenerator &) = delete;
    AppMenuGenerator &operator=(const AppMenuGenerator &) = delete;

    bool active() const { return active_.load(); }
    const std::string &appId() const { return appId_; }
    const std::string &statusText() const { return status_; }

    // Starts a background `agy -p` run for `snapshotJson`. Returns "" if started, else error.
    std::string start(std::string appId, std::string snapshotJson);
    // Starts a background `agy -p` run with a prebuilt prompt (e.g. shortcuts-only mode).
    std::string startWithPrompt(std::string appId, std::string prompt);

    // Non-blocking poll on the compositor thread. Returns true once when a job finishes.
    bool take(AppMenuGenResult &out);

    // Cancels any running job (SIGTERM to child) and joins the worker thread.
    void cancel();

private:
    void run(std::string agyPath, std::string prompt, std::string schemaPath);

    std::atomic<bool> active_{false};
    std::atomic<bool> done_{false};
    std::atomic<int> childPid_{-1};
    std::mutex mu_;
    AppMenuGenResult result_;
    std::thread worker_;
    std::string appId_;
    std::string status_ = "idle";
};

}  // namespace stillwater::svc
