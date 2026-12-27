#pragma once
// Starting other programs without a shell and without leaving zombies.
//
// spawnDetached: the program runs on its own (double fork: the intermediate
// child is reaped at once, the program is re-parented to init), so nothing
// has to wait for it. runWait: runs it to the end and gives its exit code.
// Neither goes through /bin/sh, so arguments (paths, volume labels) are
// never parsed as shell syntax.
#include <string>
#include <vector>

namespace files {

// false when the program couldn't be started at all (no fork).
// stdinData, when given, is written to the program's stdin.
bool spawnDetached(const std::vector<std::string> &argv, const std::string &cwd = {},
                   const std::string *stdinData = nullptr);

// The same, with variables added to (or replacing) the environment ("NAME=value") and stdout +
// stderr written to logPath (truncated) when it is given, else /dev/null.
bool spawnDetached(const std::vector<std::string> &argv, const std::string &cwd,
                   const std::vector<std::string> &env, const std::string &logPath);

// spawnDetached, with the program's stdout read into out until it closes it or timeoutMs pass: the
// program may run on after it has said what it had to (an app answering an offer, stacks_ui.cpp).
// false when it couldn't be started.
bool spawnDetachedReading(const std::vector<std::string> &argv, std::string &out, int timeoutMs);

// spawnDetached, and once the program and everything it started have ended, `then` is run. What
// waits is this program again (runThen, first in main), so none of this window's files stay open.
bool spawnDetachedThen(const std::vector<std::string> &argv, const std::vector<std::string> &then);
// main's part of it: "--then <n> THEN... PROGRAM...". false: not such a start.
bool runThen(int argc, char **argv);

// The exit code (0..255), or -1 when it couldn't run or was killed. out takes
// stdout; in is written to stdin (keep it small: it is written before stdout
// is read). stderr goes to errOut when given, else /dev/null.
int runWait(const std::vector<std::string> &argv, std::string *out = nullptr,
            const std::string *in = nullptr, std::string *errOut = nullptr);

// The text on the Wayland clipboard (through wl-copy).
void copyText(const std::string &text);

// The full path of name in $PATH, or "".
std::string findExecutable(const std::string &name);

// Opens a terminal in dir: $TERMINAL, then the first installed of the usual
// ones (the original Files' list). false when none is installed.
bool openTerminal(const std::string &dir);

// A terminal in dir running cmd (no shell parses it), each terminal's own way of being given
// one; $TERMINAL is given it after -e. false when none is installed.
bool openTerminalRunning(const std::string &dir, const std::vector<std::string> &cmd);

}  // namespace files
