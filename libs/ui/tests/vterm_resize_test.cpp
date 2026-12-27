// libvterm's resize with re-wrapped lines (vendor/libvterm, our fix in src/screen.c resize_buffer): a wrapped line that no
// longer fits, the cursor on its last row, ended the program ("screen_resize failed to update cursor position", abort()); one that began above the screen was read from
// before the buffer.
// The known cases, then a sweep of texts, cursor places and sizes. After each the cursor is on the screen and typing goes on.
#include <vterm.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Scrollback as kit::Terminal keeps it: a resize pushes lines out to it and takes them back.
using Lines = std::vector<std::vector<VTermScreenCell>>;
static int push(int cols, const VTermScreenCell *cells, void *user) {
    static_cast<Lines *>(user)->emplace_back(cells, cells + cols);
    return 1;
}
static int pop(int cols, VTermScreenCell *cells, void *user) {
    auto &lines = *static_cast<Lines *>(user);
    if (lines.empty()) return 0;
    VTermScreenCell blank{};
    blank.width = 1;
    for (int i = 0; i < cols; ++i) cells[i] = i < int(lines.back().size()) ? lines.back()[size_t(i)] : blank;
    lines.pop_back();
    return 1;
}

static int failures = 0, cases = 0;

static void resizeTo(int rows, int cols, const std::string &text, int toRows, int toCols, bool scrollback = false) {
    // Said first: the fault is an abort().
    static char at[160];
    std::snprintf(at, sizeof at, "%dx%d, %zu bytes, to %dx%d%s", rows, cols, text.size(), toRows, toCols, scrollback ? ", scrollback" : "");
    ++cases;
    VTerm *vt = vterm_new(rows, cols);
    vterm_set_utf8(vt, 1);
    VTermScreen *screen = vterm_obtain_screen(vt);
    vterm_screen_enable_reflow(screen, true);
    vterm_screen_enable_altscreen(screen, 1);
    Lines lines;
    VTermScreenCallbacks callbacks{};
    callbacks.sb_pushline = push;
    callbacks.sb_popline = pop;
    if (scrollback) vterm_screen_set_callbacks(screen, &callbacks, &lines);
    vterm_screen_reset(screen, 1);
    vterm_input_write(vt, text.data(), text.size());
    std::fprintf(stderr, "\r%s        ", at);
    vterm_set_size(vt, toRows, toCols);
    VTermPos pos{-1, -1};
    vterm_state_get_cursorpos(vterm_obtain_state(vt), &pos);
    if (pos.row < 0 || pos.row >= toRows || pos.col < 0 || pos.col >= toCols) {
        std::fprintf(stderr, "\n%s: the cursor is at %d,%d\n", at, pos.row, pos.col);
        ++failures;
    }
    // What is typed next lands where the cursor is.
    vterm_input_write(vt, "\rZ", 2);
    VTermScreenCell cell{};
    vterm_screen_get_cell(screen, VTermPos{pos.row, 0}, &cell);
    if (cell.chars[0] != 'Z') {
        std::fprintf(stderr, "\n%s: typing doesn't land at the cursor\n", at);
        ++failures;
    }
    vterm_free(vt);
}

int main() {
    resizeTo(10, 80, std::string(300, 'x'), 10, 20);
    resizeTo(10, 80, std::string(300, 'x'), 3, 80);
    resizeTo(6, 80, std::string(200, 'x'), 2, 80);

    const int sizes[][2] = {{2, 10}, {2, 40}, {3, 17}, {5, 10}, {6, 40}, {10, 23}, {12, 80}};
    const char *moves[] = {"", "\r", "\x1b[A", "\x1b[H", "\x1b[99;99H", "\x1b[2;5H"};  // where the cursor goes after the text
    for (const auto &from : sizes)
        for (const auto &to : sizes)
            for (int n : {0, 1, 9, 10, 11, 40, 41, 80, 119, 200, 400})
                for (const char *before : {"", "one\r\ntwo\r\n"})
                    for (const char *move : moves)
                        for (const char *screen : {"", "\x1b[?1049h"})  // the alternate screen too
                            for (bool scrollback : {false, true})
                                resizeTo(from[0], from[1], std::string(screen) + before + std::string(size_t(n), 'x') + move, to[0], to[1], scrollback);
    std::fprintf(stderr, "\n");
    std::printf("vterm_resize_test: %d cases, %d failure(s)\n", cases, failures);
    return failures ? 1 : 0;
}
