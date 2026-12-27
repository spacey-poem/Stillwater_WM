#include "services/app_menu_gen.hpp"
#include "util/json.hpp"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace stillwater::svc {

const char kAppMenuConfigSchema[] = R"json({
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "Stillwater App Menu Config v1",
  "type": "object",
  "required": ["version", "class", "menus"],
  "properties": {
    "version": { "type": "integer", "enum": [1] },
    "app_id": { "type": "string" },
    "class": {
      "type": "string",
      "enum": ["browser", "file-manager", "office", "editor", "terminal", "media", "chat", "utility", "generic"]
    },
    "generated": { "type": "boolean" },
    "generated_by": { "type": "string" },
    "shortcuts_trusted": { "type": "boolean" },
    "shortcuts": {
      "type": "array",
      "items": {
        "type": "object",
        "required": ["label", "keys"],
        "properties": {
          "label": { "type": "string" },
          "path": { "type": "string" },
          "keys": { "type": "string" },
          "role": { "type": "string" }
        }
      }
    },
    "search": {
      "type": "object",
      "properties": {
        "include_native_menus": { "type": "boolean" },
        "include_unlisted": { "type": "boolean" },
        "max_results": { "type": "integer", "minimum": 0 }
      }
    },
    "menus": {
      "type": "array",
      "minItems": 1,
      "maxItems": 6,
      "items": {
        "type": "object",
        "required": ["title", "items"],
        "properties": {
          "title": { "type": "string" },
          "items": {
            "type": "array",
            "maxItems": 18,
            "items": {
              "type": "object",
              "properties": {
                "type": { "type": "string", "enum": ["separator"] },
                "kind": { "type": "string", "enum": ["item", "separator", "submenu", "macro"] },
                "label": { "type": "string" },
                "safety": { "type": "string", "enum": ["read", "navigate", "edit", "confirm"] },
                "open_native": { "type": "boolean" },
                "match": {
                  "type": "object",
                  "properties": {
                    "source": { "type": "string" },
                    "role": { "type": "string" },
                    "keys": { "type": "string" },
                    "within": { "type": "string" },
                    "path": { "type": "string" },
                    "alt": { "type": "array", "items": { "type": "string" } }
                  }
                },
                "steps": {
                  "type": "array",
                  "items": {
                    "type": "object",
                    "required": ["op"],
                    "properties": {
                      "op": { "type": "string", "enum": ["press", "open", "shell", "scroll", "keys"] },
                      "action": { "type": "string" },
                      "match": {
                        "type": "object",
                        "properties": {
                          "source": { "type": "string" },
                          "role": { "type": "string" },
                          "keys": { "type": "string" },
                          "within": { "type": "string" },
                          "path": { "type": "string" },
                          "alt": { "type": "array", "items": { "type": "string" } }
                        }
                      }
                    }
                  }
                },
                "items": {
                  "type": "array",
                  "items": {
                    "type": "object",
                    "properties": {
                      "type": { "type": "string", "enum": ["separator"] },
                      "kind": { "type": "string", "enum": ["item", "separator", "macro"] },
                      "label": { "type": "string" },
                      "safety": { "type": "string", "enum": ["read", "navigate", "edit", "confirm"] },
                      "match": {
                        "type": "object",
                        "properties": {
                          "source": { "type": "string" },
                          "role": { "type": "string" },
                          "keys": { "type": "string" },
                          "within": { "type": "string" },
                          "path": { "type": "string" },
                          "alt": { "type": "array", "items": { "type": "string" } }
                        }
                      },
                      "steps": {
                        "type": "array",
                        "items": {
                          "type": "object",
                          "required": ["op"],
                          "properties": {
                            "op": { "type": "string", "enum": ["press", "open", "shell", "scroll", "keys"] },
                            "action": { "type": "string" },
                            "match": {
                              "type": "object",
                              "properties": {
                                "source": { "type": "string" },
                                "role": { "type": "string" },
                                "keys": { "type": "string" },
                                "within": { "type": "string" },
                                "path": { "type": "string" },
                                "alt": { "type": "array", "items": { "type": "string" } }
                              }
                            }
                          }
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
})json";

std::string buildAppMenuPrompt(std::string_view snapshotJson) {
    std::string p;
    p.reserve(snapshotJson.size() + 1400);
    p +=
        "You generate a compact, curated Stillwater app menu configuration JSON matching the provided JSON schema.\n\n"
        "Rules:\n"
        "- Return ONLY the JSON object (no prose, no markdown fences).\n"
        "- Organize into compact menus: File, Edit, View (only those that have matching actions), plus 1-2 domain-specific menus "
        "(for example, Mode for a calculator, Tabs for a browser, Go for a file manager, Data for a spreadsheet), and Help.\n"
        "- Keep each menu compact (at most 12 items; use {\"type\":\"separator\"} sparingly between logical groups).\n"
        "- Omit raw noisy controls like digits 0-9, individual punctuation keys, or duplicate unnamed buttons — they remain "
        "searchable in the command palette automatically.\n"
        "- STRICT GROUNDING: every item's match.alt / match.role / match.keys / match.path MUST match an actual control, menu entry, "
        "or shortcut in the snapshot below. Do NOT invent controls or shortcuts.\n"
        "- You may add macro items using steps with op: \"press\", \"open\", \"shell\" (window.new, window.minimize, window.close, "
        "window.quit, capture.hide, capture.show, overview.toggle, settings.open, media.toggle, media.next, media.previous, tabs.new), "
        "\"scroll\" (up, down, left, right, top, bottom), or \"keys\" (only for shortcuts present in snapshot).\n"
        "- Mark destructive/irreversible actions (Clear All, Delete, Quit) with \"safety\": \"confirm\".\n"
        "- Set \"version\": 1, \"generated\": true, \"generated_by\": \"llm\", and "
        "\"search\": {\"include_native_menus\": true, \"include_unlisted\": true}.\n\n"
        "Snapshot:\n";
    p.append(snapshotJson);
    return p;
}

namespace {
std::string lowerAscii(std::string_view s) {
    std::string o(s);
    for (char &c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool containsAny(std::string_view haystack, std::initializer_list<std::string_view> needles) {
    for (std::string_view n : needles)
        if (haystack.find(n) != std::string_view::npos) return true;
    return false;
}

bool isMostlyPrintableUtf8(std::string_view s) {
    if (s.empty()) return false;
    size_t bad = 0;
    for (unsigned char c : s) {
        if (c == 0) return false;
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') ++bad;
    }
    return bad * 20 <= s.size();  // reject binary blobs
}
}  // namespace

std::string findAppKeymapHints(std::string_view appId, std::string_view appName, std::string_view configHome) {
    std::string base(configHome);
    if (base.empty()) {
        if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) base = xdg;
        else if (const char *home = std::getenv("HOME"); home && *home) base = std::string(home) + "/.config";
    }
    if (base.empty() || !std::filesystem::is_directory(base)) return {};

    // Build candidate app directory stems (e.g. "org.blender.Blender" -> "blender").
    std::vector<std::string> stems;
    auto addStem = [&](std::string s) {
        s = lowerAscii(s);
        if (s.size() > 8 && s.compare(s.size() - 8, 8, ".desktop") == 0) s.resize(s.size() - 8);
        if (const size_t dot = s.rfind('.'); dot != std::string::npos && dot + 1 < s.size()) {
            const std::string tail = s.substr(dot + 1);
            if (tail.size() >= 3) stems.push_back(tail);
        }
        if (s.size() >= 3) stems.push_back(s);
    };
    addStem(std::string(appId));
    addStem(std::string(appName));
    if (stems.empty()) return {};

    std::string out;
    constexpr size_t kMaxTotal = 8192;
    constexpr size_t kMaxFile = 3072;
    std::error_code ec;
    for (const auto &top : std::filesystem::directory_iterator(base, ec)) {
        if (!top.is_directory(ec)) continue;
        const std::string dirName = lowerAscii(top.path().filename().string());
        bool matched = false;
        for (const std::string &stem : stems) {
            if (dirName == stem || dirName.find(stem) != std::string::npos) {
                matched = true;
                break;
            }
        }
        if (!matched) continue;

        std::filesystem::recursive_directory_iterator it(top.path(), std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; it != end && out.size() < kMaxTotal; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
            if (!it->is_regular_file(ec)) continue;
            const std::string fname = lowerAscii(it->path().filename().string());
            const std::string ext = lowerAscii(it->path().extension().string());
            if (containsAny(fname, {"cookie", "token", "secret", "auth", "password", "login", "history", "wallet", "key4", "cert"}))
                continue;
            const bool isKeymapName = containsAny(fname, {"keymap", "keybind", "shortcut", "binding", "hotkey", "accel"});
            if (!isKeymapName) {
                if (fname.rfind("userpref", 0) == 0 && out.size() + 128 < kMaxTotal) {
                    out += "Note: user preferences file exists at " + it->path().string() + " (binary/unparsed)\n";
                }
                continue;
            }
            if (!containsAny(ext, {".py", ".json", ".ini", ".conf", ".cfg", ".xml", ".kys", ".keys", ".txt", ".scm", ".toml"}) && !ext.empty())
                continue;
            const auto sz = it->file_size(ec);
            if (ec || sz == 0 || sz > 256 * 1024) continue;
            std::ifstream f(it->path(), std::ios::binary);
            if (!f) continue;
            std::string chunk(std::min<size_t>(size_t(sz), kMaxFile), '\0');
            f.read(chunk.data(), std::streamsize(chunk.size()));
            chunk.resize(size_t(f.gcount()));
            if (!isMostlyPrintableUtf8(chunk)) continue;
            const size_t room = kMaxTotal > out.size() ? kMaxTotal - out.size() : 0;
            if (room < 64) break;
            out += "--- " + it->path().string() + " ---\n";
            if (chunk.size() > room) chunk.resize(room);
            out += chunk;
            if (!out.empty() && out.back() != '\n') out += '\n';
        }
    }
    return out;
}

std::string buildAppMenuShortcutPrompt(std::string_view appId, std::string_view appName,
                                       std::string_view windowTitle, std::string_view keymapHints) {
    std::string p;
    p.reserve(keymapHints.size() + 1800);
    p +=
        "You generate a compact, curated Stillwater app menu configuration JSON matching the provided JSON schema.\n\n"
        "Context:\n"
        "This application exposes NO accessibility (AT-SPI) tree and NO dbusmenu. Build its menu and searchable command index "
        "purely from its keyboard shortcuts (preferring any customized bindings in Local keymap hints below; if you are not confident "
        "of an app's shortcuts, use web search to check its official documentation before answering).\n\n"
        "Rules:\n"
        "- Return ONLY the JSON object (no prose, no markdown fences).\n"
        "- Set \"version\": 1, \"generated\": true, \"generated_by\": \"llm-shortcuts\", \"shortcuts_trusted\": true, "
        "and \"search\": {\"include_native_menus\": true, \"include_unlisted\": true}.\n"
        "- Organize \"menus\" into 4-6 compact menus: File, Edit, View, plus 1-2 essential domain menus appropriate to the app, and Help.\n"
        "- Keep each menu compact (at most 12 items; use {\"type\":\"separator\"} sparingly).\n"
        "- IMPORTANT: because there is no AT-SPI tree, every menu entry MUST be \"kind\": \"macro\" with steps using "
        "ONLY \"op\": \"keys\" (e.g., {\"op\":\"keys\",\"action\":\"Ctrl+S\"}) or \"op\": \"shell\" (window.new, window.minimize, "
        "window.close, window.quit, capture.hide, capture.show, overview.toggle, settings.open). Do NOT use \"press\" or \"open\".\n"
        "- Populate the top-level \"shortcuts\" array with essential, real keyboard shortcuts for this app "
        "(each with \"label\", \"path\", \"keys\") so the command palette search covers the app's full command set.\n"
        "- Use exact chord notation: Ctrl+, Alt+, Shift+, Super+, F1..F12, Enter, Esc, Tab, Space, Delete, Home, End, Left/Right/Up/Down, "
        "single letters/digits/punctuation (e.g. \"G\", \"Shift+A\", \"Ctrl+Shift+Z\", \"Alt+Z\").\n"
        "- Only include shortcuts you are confident are real or verified via web search / local config. Mark destructive actions (Delete, Quit, Revert) with \"safety\": \"confirm\".\n\n";
    p += "App:\n";
    p += "- app_id: "; p.append(appId); p += '\n';
    p += "- name: "; p.append(appName); p += '\n';
    if (!windowTitle.empty()) { p += "- window_title: "; p.append(windowTitle); p += '\n'; }
    if (!keymapHints.empty()) {
        p += "\nLocal keymap hints (prefer these if they override defaults):\n";
        p.append(keymapHints);
    }
    return p;
}

bool unwrapAgyJsonOutput(std::string_view raw, std::string &configJson, std::string &error) {
    const json::Value outer = json::parse(raw);
    if (!outer.isObject()) {
        // Not an envelope: let downstream extractJsonObject handle plain/fenced JSON.
        configJson = std::string(raw);
        return true;
    }
    if (const json::Value *st = outer.get("status"); st && st->kind == json::Value::String && st->s != "SUCCESS") {
        error = "agy status: " + st->s;
        if (const json::Value *err = outer.get("error"); err && err->kind == json::Value::String && !err->s.empty())
            error += " (" + err->s + ")";
        return false;
    }
    if (const json::Value *so = outer.get("structured_output"); so && so->isObject()) {
        configJson = json::dump(*so);
        return true;
    }
    if (const json::Value *resp = outer.get("response"); resp && resp->kind == json::Value::String) {
        configJson = resp->s;
        return true;
    }
    configJson = std::string(raw);
    return true;
}

std::string findAgyBinary() {
    auto executable = [](const std::string &path) {
        return !path.empty() && ::access(path.c_str(), X_OK) == 0;
    };
    if (const char *envPath = std::getenv("PATH")) {
        std::istringstream ss(envPath);
        for (std::string dir; std::getline(ss, dir, ':');) {
            if (dir.empty()) continue;
            const std::string cand = dir + "/agy";
            if (executable(cand)) return cand;
        }
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        const std::string cand = std::string(home) + "/.local/bin/agy";
        if (executable(cand)) return cand;
    }
    for (const char *cand : {"/usr/local/bin/agy", "/usr/bin/agy"}) {
        if (executable(cand)) return cand;
    }
    return {};
}

namespace {
std::string writeTempSchema() {
    static std::atomic<uint64_t> seq{0};
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    const std::string base = (rt && *rt) ? std::string(rt) : std::string("/tmp");
    const std::string path = base + "/stillwater-appmenu-schema-" + std::to_string(::getpid()) + "-" + std::to_string(++seq) + ".json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return {};
    f << kAppMenuConfigSchema;
    f.close();
    return f ? path : std::string();
}
}  // namespace

std::string AppMenuGenerator::start(std::string appId, std::string snapshotJson) {
    return startWithPrompt(std::move(appId), buildAppMenuPrompt(snapshotJson));
}

std::string AppMenuGenerator::startWithPrompt(std::string appId, std::string prompt) {
    if (active_.load()) return "already generating menu for " + appId_;
    if (worker_.joinable()) worker_.join();

    const std::string agy = findAgyBinary();
    if (agy.empty()) return "agy binary not found (checked PATH and ~/.local/bin/agy)";

    const std::string schemaPath = writeTempSchema();
    if (schemaPath.empty()) return "failed to write temp JSON schema";

    appId_ = std::move(appId);
    status_ = "generating for " + appId_;
    done_.store(false);
    active_.store(true);
    {
        std::lock_guard<std::mutex> lk(mu_);
        result_ = {};
    }
    worker_ = std::thread([this, agy, prompt = std::move(prompt), schemaPath]() mutable {
        run(agy, std::move(prompt), schemaPath);
    });
    return {};
}

void AppMenuGenerator::run(std::string agyPath, std::string prompt, std::string schemaPath) {
    AppMenuGenResult res;
    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (::pipe(outPipe) != 0 || ::pipe(errPipe) != 0) {
        if (outPipe[0] >= 0) ::close(outPipe[0]), ::close(outPipe[1]);
        if (errPipe[0] >= 0) ::close(errPipe[0]), ::close(errPipe[1]);
        std::error_code ec;
        std::filesystem::remove(schemaPath, ec);
        res.error = "pipe failed";
        std::lock_guard<std::mutex> lk(mu_);
        result_ = std::move(res);
        done_.store(true);
        active_.store(false);
        return;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(outPipe[0]), ::close(outPipe[1]);
        ::close(errPipe[0]), ::close(errPipe[1]);
        std::error_code ec;
        std::filesystem::remove(schemaPath, ec);
        res.error = "fork failed";
        std::lock_guard<std::mutex> lk(mu_);
        result_ = std::move(res);
        done_.store(true);
        active_.store(false);
        return;
    }
    if (pid == 0) {
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::dup2(errPipe[1], STDERR_FILENO);
        ::close(outPipe[0]), ::close(outPipe[1]);
        ::close(errPipe[0]), ::close(errPipe[1]);
        // Direct execvp: no shell interpretation of snapshot contents.
        std::vector<char *> argv = {
            const_cast<char *>(agyPath.c_str()),
            const_cast<char *>("--disable-slash-commands"),
            const_cast<char *>("--output-format"),
            const_cast<char *>("json"),
            const_cast<char *>("--json-schema"),
            const_cast<char *>(schemaPath.c_str()),
            const_cast<char *>("--print-timeout"),
            const_cast<char *>("120s"),
            const_cast<char *>("-p"),
            const_cast<char *>(prompt.c_str()),
            nullptr,
        };
        ::execvp(agyPath.c_str(), argv.data());
        _exit(127);
    }

    childPid_.store(int(pid));
    ::close(outPipe[1]);
    ::close(errPipe[1]);

    // Read stdout and stderr concurrently so neither pipe deadlocks.
    std::string errText;
    struct pollfd fds[2] = {
        {outPipe[0], POLLIN, 0},
        {errPipe[0], POLLIN, 0},
    };
    char buf[4096];
    int openCount = 2;
    while (openCount > 0) {
        const int pr = ::poll(fds, 2, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const ssize_t n = ::read(fds[i].fd, buf, sizeof buf);
            if (n > 0) {
                std::string &dst = (i == 0) ? res.output : errText;
                if (dst.size() < 256 * 1024) dst.append(buf, size_t(n));
            } else {
                ::close(fds[i].fd);
                fds[i].fd = -1;
                --openCount;
            }
        }
    }
    if (fds[0].fd >= 0) ::close(fds[0].fd);
    if (fds[1].fd >= 0) ::close(fds[1].fd);

    int status = 0;
    ::waitpid(pid, &status, 0);
    childPid_.store(-1);

    std::error_code ec;
    std::filesystem::remove(schemaPath, ec);

    if (WIFEXITED(status)) {
        res.exitCode = WEXITSTATUS(status);
        res.ok = (res.exitCode == 0);
        if (!res.ok) {
            res.error = errText.empty() ? "agy exited with code " + std::to_string(res.exitCode) : errText;
        } else {
            std::string unwrapped, unwrapErr;
            if (unwrapAgyJsonOutput(res.output, unwrapped, unwrapErr)) {
                res.output = std::move(unwrapped);
            } else {
                res.ok = false;
                res.error = unwrapErr.empty() ? "invalid agy JSON response" : unwrapErr;
            }
        }
    } else if (WIFSIGNALED(status)) {
        res.error = "cancelled (signal " + std::to_string(WTERMSIG(status)) + ")";
    } else {
        res.error = "agy terminated unexpectedly";
    }

    {
        std::lock_guard<std::mutex> lk(mu_);
        result_ = std::move(res);
    }
    done_.store(true);
    active_.store(false);
}

bool AppMenuGenerator::take(AppMenuGenResult &out) {
    if (!done_.exchange(false)) return false;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lk(mu_);
    out = std::move(result_);
    status_ = out.ok ? "done (" + appId_ + ")" : "failed: " + out.error;
    return true;
}

void AppMenuGenerator::cancel() {
    const int pid = childPid_.load();
    if (pid > 0) ::kill(pid_t(pid), SIGTERM);
    if (worker_.joinable()) worker_.join();
    active_.store(false);
    done_.store(false);
    childPid_.store(-1);
    status_ = "cancelled";
}

}  // namespace stillwater::svc
