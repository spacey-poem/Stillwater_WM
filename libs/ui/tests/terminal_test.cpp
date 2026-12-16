// kit::Terminal without a window: a program on the pty, its output in the screen (colours aside),
// the working folder, input and echo, Ctrl+D, scrollback, resize by draw() is left to the probes.
#include "ui/kit/terminal.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

#include <xkbcommon/xkbcommon-keysyms.h>

using stillwater::ui::kit::Terminal;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

// Pumps until done() or 5 s
template <class F> static bool until(Terminal &t, F done) {
    for (int i = 0; i < 500; ++i) {
        t.pump();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

static std::string screen(const Terminal &t) {
    std::string s;
    for (int i = 0; i < t.rows(); ++i) s += t.lineText(i) + "\n";
    return s;
}

int main() {
    const std::string tmp = std::filesystem::canonical(std::filesystem::temp_directory_path()).string();
    {
        Terminal t(nullptr);
        Terminal::Options o;
        o.cwd = tmp;
        o.argv = {"/bin/sh", "-c", "printf 'a\\033[31mb\\033[0m\\n'; pwd; echo \"$TERM\"; exit 3"};
        std::string err;
        CHECK(t.start(o, 10, 40, &err));
        CHECK(until(t, [&] { return t.exited(); }));
        CHECK(t.exitStatus() == 3);
        CHECK(t.lineText(0) == "ab");
        CHECK(t.lineText(1) == tmp);
        CHECK(t.lineText(2) == "xterm-256color");
        if (failures) std::fprintf(stderr, "screen:\n%s", screen(t).c_str());
    }
    {
        // sendWhenQuiet: held until the program has spoken (its prompt) and gone quiet, so the
        // line is typed at the prompt, not before it (where the pty's echo would show it twice)
        Terminal t(nullptr);
        Terminal::Options o;
        o.argv = {"/bin/sh", "-c", "sleep 0.4; printf '> '; read l; echo \"got:$l\""};
        CHECK(t.start(o, 10, 40, nullptr));
        t.sendWhenQuiet("hello\r");
        CHECK(until(t, [&] { return t.lineText(1) == "got:hello"; }));
        CHECK(t.lineText(0) == "> hello");
        if (failures) std::fprintf(stderr, "screen:\n%s", screen(t).c_str());
    }
    {
        // Input: cat echoes what's typed (the pty's echo, then cat's copy); Ctrl+D ends it
        Terminal t(nullptr);
        Terminal::Options o;
        o.argv = {"cat"};
        CHECK(t.start(o, 10, 40, nullptr));
        std::this_thread::sleep_for(std::chrono::milliseconds(200));  // let it start
        for (char c : std::string("hi")) t.key(uint32_t(c), 0, std::string(1, c));
        t.key(XKB_KEY_Return, 0, "\r");
        CHECK(until(t, [&] { return t.lineText(1) == "hi"; }));
        CHECK(t.lineText(0) == "hi");
        CHECK(!t.lineTyped());
        t.key(XKB_KEY_d, 1u << 1, "\x04");  // Ctrl+D
        CHECK(until(t, [&] { return t.exited(); }));
        CHECK(t.exitStatus() == 0);
    }
    {
        // Scrollback: 40 lines through 10 rows
        Terminal t(nullptr);
        Terminal::Options o;
        o.argv = {"/bin/sh", "-c", "i=1; while [ $i -le 40 ]; do echo line$i; i=$((i+1)); done"};
        CHECK(t.start(o, 10, 40, nullptr));
        CHECK(until(t, [&] { return t.exited(); }));
        CHECK(t.scrollbackLines() >= 30);
        bool found = false;
        for (int l = -t.scrollbackLines(); l < 0; ++l) if (t.lineText(l) == "line1") found = true;
        CHECK(found);
    }
    {
        // The working folder follows the shell
        Terminal t(nullptr);
        Terminal::Options o;
        o.cwd = tmp;
        o.argv = {"/bin/sh"};
        CHECK(t.start(o, 10, 40, nullptr));
        CHECK(until(t, [&] { return t.cwd() == tmp; }));
        t.send("cd /\r");
        CHECK(until(t, [&] { return t.cwd() == "/"; }));
        CHECK(!t.busy());
        t.send("sleep 3\r");
        CHECK(until(t, [&] { return t.busy(); }));
    }
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("terminal_test: ok\n");
    return failures ? 1 : 0;
}
