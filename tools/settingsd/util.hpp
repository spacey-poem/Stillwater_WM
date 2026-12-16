// Small helpers for myshell-settingsd: XDG paths, files, /proc, time, spawning.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <sys/types.h>

namespace settingsd {

std::string envOr(const char *name, std::string fallback = {});
std::string homeDir();
std::string configHome();   // $XDG_CONFIG_HOME, else ~/.config
std::string dataHome();     // $XDG_DATA_HOME, else ~/.local/share
std::string runtimeDir();   // $XDG_RUNTIME_DIR, else /tmp
// The shell's QSettings file, ~/.config/MyShell/TelemetryService.conf.
std::string telemetryConfPath();
// The shell's data folder, ~/.local/share/MyShell/TelemetryService (energy.jsonl, netusage.json).
std::string telemetryDataDir();
// $XDG_RUNTIME_DIR/myshell (suspend holds, inhibitor state), created.
std::string myshellRuntimeDir();

std::string trim(std::string_view s);
std::string lower(std::string_view s);
bool parseBool(std::string_view s, bool fallback);
std::vector<std::string> splitOn(std::string_view s, char sep, bool skipEmpty = true);

bool readFile(const std::string &path, std::string &out);
std::string readLine(const std::string &path);  // the first line, trimmed; "" if unreadable
bool writeAtomic(const std::string &path, const std::string &content);
bool mkdirs(const std::string &dir);
bool exists(const std::string &path);
int64_t mtimeNs(const std::string &path);  // -1 when missing
std::string dirName(const std::string &path);
std::string baseName(const std::string &path);

int64_t monoMs();
int64_t wallMs();
std::string dayKey(int deltaDays = 0);  // local yyyy-mm-dd
std::string isoNow();                   // local yyyy-mm-ddThh:mm:ss
int64_t parseIsoLocal(const std::string &iso);  // ms since epoch, -1 if unparsable

std::string findExecutable(const std::string &name);  // "" when not on $PATH
// Starts argv detached from our stdio (stdout/stdin to /dev/null); the pid,
// or -1. The caller reaps it (Loop::child) or the loop's SIGCHLD handler does.
pid_t spawn(const std::vector<std::string> &argv);

std::string procExe(int pid);         // /proc/<pid>/exe's target without " (deleted)"
int procPpid(int pid);                // 0 if unknown
std::string procScriptName(int pid);  // the first non-option argument's file name
bool pidAlive(int pid);

}  // namespace settingsd
