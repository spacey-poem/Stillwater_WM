#pragma once
// A terminal drawn by the kit: a shell on a pseudo-terminal, its screen kept by libvterm
// (vendor/libvterm), drawn into a Box in the system's monospace font and the theme's colours.
//
//   The window's thread   start(), the input (key, send, paste, wheel, press/drag), pump(),
//                         draw(). libvterm lives here only.
//   A reader thread       reads the pty into a buffer for pump() and calls wake().
//
// One shell per Terminal. It ends with the Terminal: SIGHUP to its session, reaped off the
// window's thread. In its own library (sw_ui_terminal): only programs that show a terminal
// link it, never the hot-reloaded interface layer.
//
// Keys: what a terminal sends (libvterm's xterm encoding), except Shift+PageUp/PageDown/Home/End
// (the scrollback) and Ctrl+Shift+C / Ctrl+Shift+V (copy, paste: the owner's, see key()).
// The wheel scrolls the scrollback; in a full-screen program it is the program's (its mouse
// mode, else arrow keys, as xterm's alternateScroll). A drag selects; a double click a word.
#include "ui/kit/ui.hpp"

#include <atomic>
#include <cstdint>
#include <deque>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace stillwater::ui::kit {

class Terminal {
public:
    struct Options {
        std::string cwd;                                          // where the shell starts
        std::vector<std::string> argv;                            // empty: $SHELL (else /bin/sh), interactive
        std::vector<std::pair<std::string, std::string>> env;     // set over the program's own
        size_t scrollback = 5000;                                 // lines kept above the screen
        float fontSize = 13.f;
    };

    explicit Terminal(std::function<void()> wake);  // wake: any thread, "call pump() soon"
    ~Terminal();
    Terminal(const Terminal &) = delete;
    Terminal &operator=(const Terminal &) = delete;

    // Starts the program at rows x cols (draw() fits it to its box from then on).
    bool start(const Options &o, int rows, int cols, std::string *err);
    bool started() const { return pid_ > 0; }
    bool exited() const { return exited_; }   // the program ended (its screen stays)
    int exitStatus() const { return status_; }
    pid_t pid() const { return pid_; }

    // The window's thread: what the program wrote, into the screen. True: something to draw.
    bool pump();

    // Draws it into b (resizing the terminal to what fits); registers `id` over it for the
    // pointer (kDrag | kWheel). The caller sends that region's Press to press(), the moves while
    // it's held to drag(), its Release to release().
    void draw(Ui &ui, const std::string &id, Box b, bool focused);
    // The cell size draw() used last (logical px), and the grid
    float cellWidth() const { return cellW_; }
    float cellHeight() const { return cellH_; }
    int rows() const { return rows_; }
    int cols() const { return cols_; }

    // A key with its text (xkb keysym, MS_MOD_* modifiers, utf8 from xkb). True: it was the
    // terminal's. Ctrl+Shift+C copies the selection through copy(); Ctrl+Shift+V calls
    // pasteRequest() (the owner reads the clipboard and calls paste()).
    bool key(uint32_t keysym, uint32_t mods, const std::string &utf8);
    std::function<void(const std::string &)> copy;
    std::function<void()> pasteRequest;
    void paste(const std::string &text);            // bracketed when the program asked for it
    void send(const std::string &bytes);            // raw to the program ("make\r")
    void queue(const std::string &bytes);           // any thread: sent at the next pump()
    void queuePaste(const std::string &text);       // any thread: paste()d at the next pump()
    // Sent once the program has written something and then been quiet for 150 ms: a shell just
    // started is at its prompt (typed before it, the line would show twice). 3 s at most.
    void sendWhenQuiet(const std::string &bytes);

    void wheel(float lines, uint32_t mods);        // + down; fractional lines add up
    void press(float x, float y, uint32_t button, uint32_t mods);  // in the box from draw()
    void drag(float x, float y);
    void release(float x, float y, uint32_t button);
    bool hasSelection() const { return selOn_; }
    std::string selectionText() const;
    void clearSelection() { selOn_ = false; }
    bool scrolledBack() const { return viewOffset_ > 0; }
    // A line's text (0: the screen's top, below 0: the scrollback), trailing blanks dropped
    std::string lineText(int line) const;
    int scrollbackLines() const;
    void scrollToBottom() { viewOffset_ = 0; }

    // The shell's state, for the owner: the foreground program's working folder (/proc), whether
    // something other than the shell is in the foreground, and whether a line has been typed
    // since the last Enter (so following a folder with "cd" would clobber it).
    std::string cwd() const;
    bool busy() const;
    bool lineTyped() const { return lineTyped_; }
    const std::string &title() const { return title_; }

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
    std::function<void()> wake_;
    int master_ = -1;
    pid_t pid_ = -1;
    bool exited_ = false;
    int status_ = 0;
    int rows_ = 24, cols_ = 80;
    float cellW_ = 8.f, cellH_ = 17.f, fontSize_ = 13.f;
    float wheelAcc_ = 0.f;
    int viewOffset_ = 0;               // lines scrolled back
    bool lineTyped_ = false;
    std::string title_;

    // selection, in absolute lines (scrollback < 0 <= screen)
    bool selOn_ = false, selecting_ = false;
    int selAL = 0, selAC = 0, selBL = 0, selBC = 0;
    uint64_t lastClickMs_ = 0;
    int lastClickLine_ = -1, lastClickCol_ = -1;
    Box box_{};

    // the reader
    struct Shared {
        std::mutex mu;
        std::string in;                // read, not yet fed
        std::string queued;            // queue()'d, not yet sent
        std::string pasted;            // queuePaste()'d
        bool eof = false;
    };
    std::shared_ptr<Shared> sh_ = std::make_shared<Shared>();
    std::thread reader_;
    int stopPipe_[2] = {-1, -1};
    std::string out_;                  // to the program, not yet written (the pty was full)
    std::string held_;                 // sendWhenQuiet()'s, until the program is quiet
    std::chrono::steady_clock::time_point heldSince_{}, lastIn_{};
    bool heard_ = false;               // the program has written something
    void sendHeld();

    void write(const char *s, size_t n);
    void flush();
    void resize(int rows, int cols);
    void select(int line, int col, bool extend);
    void wordAt(int line, int col);
    std::pair<int, int> cellAt(float x, float y) const;  // absolute line, column
    void hangUp();
    friend struct TerminalCallbacks;
};

}  // namespace stillwater::ui::kit
