// Reading out and dictation (docs/speech.md): two programs beside the core and what is said to them. Neither speaking nor listening is done
// here, so nothing of it can hold the interface up:
//   stillwater-reader    the screen reader, and texts read aloud: by the system's speech service. There while the reader is on, else as long
//                        as there is something to say
//   stillwater-dictate   the microphone, and an engine that makes text of it: one process a dictation, started by the person only
// What is dictated is typed into the window it was begun in and no other, and never as a key that does something: no Enter, no Tab.
#pragma once

#include "stillwater/plugin.hpp"

#include <deque>
#include <functional>
#include <iosfwd>
#include <string>

namespace stillwater::iface {

class SpeechPart {
public:
    struct Needs {
        std::function<std::string(const std::string &name)> program;  // its path, "": not installed
        std::function<void()> changed;                                // the pill
        std::function<void(uint64_t window, const std::string &text)> type;
        std::function<void(const std::string &title, const std::string &why)> tell;  // a notification
    };
    SpeechPart(Host &host, Needs needs) : host_(host), needs_(std::move(needs)) {}
    SpeechPart(const SpeechPart &) = delete;
    SpeechPart &operator=(const SpeechPart &) = delete;

    void setReader(bool on);
    bool reader() const { return reader_; }
    void setFront(uint32_t pid);  // the program in front: only what happens in it is said
    // `title`, then `text`, a paragraph a line, instead of what is being read.
    void read(const std::string &title, const std::string &text);
    void readStop();
    // Something of the interface's own has the keyboard (the palette, Alt+Tab): `words` are said, the reader says nothing of apps meanwhile.
    // `after`: once what is being said is over.
    void shellSays(const std::string &words, bool after = false);
    // The key a finger is on, on the screen's keyboard: said over whatever is being said, and the app in front goes on being read.
    void keySays(const std::string &words);
    // It is gone. `last`, if any, is said in place of what the app in front would be told of by itself.
    void shellGone(const std::string &last = {});
    bool reading() const { return !title_.empty(); }

    static constexpr uint64_t kCard = ~0ull;  // in a window's place: the agent's card (glue/web_agent_talk.cpp)
    void dictate(uint64_t window);
    // Nothing is said or written down at the moment.
    bool waiting() const { return window_ && heard_ == "listening"; }
    void dictateEnd();  // what was said is still written
    uint64_t dictating() const { return window_; }

    // The screen is locked or somebody else's: nothing is read aloud, and the microphone is off at once. Locked, the reader still says what
    // shellSays() hands it (the lock's words); away, nothing.
    void hold(bool locked, bool away);
    bool ready() const { return reader_ && !away_ && readerConn_; }  // what is said now is heard
    // What the pill says, "": it is away.
    std::string step() const;

    void hello(ms_handle conn, const std::string &role, const std::string &exe, bool verified);
    void closed(ms_handle conn);
    bool said(ms_handle conn, const std::string &cmd, std::istream &args);
    void processOpen(ms_handle process, std::string_view tag);
    bool processExit(ms_handle process, int status);
    bool timer(ms_handle t);
    void stash(std::ostream &o) const;
    void restore(std::istream &in);
    std::string status() const;

private:
    void start();
    void flush();
    void drop();

    Host &host_;
    Needs needs_;
    bool reader_ = false, held_ = false, away_ = false, shell_ = false;
    ms_handle readerProcess_ = 0, readerConn_ = 0, retry_ = 0;
    int failed_ = 0;
    uint64_t startedMs_ = 0;
    uint32_t front_ = 0;
    std::deque<std::string> say_;  // lines for it, once it is there
    std::string title_, fault_;

    ms_handle dictateProcess_ = 0, dictateConn_ = 0;
    uint64_t window_ = 0;
    std::string heard_;  // its state
    bool ending_ = false, wrote_ = false, faulted_ = false;
};

// Text as it may be typed: characters only, what keyboards have no key for as what they have (a curly quote), nothing cut in half.
std::string typeable(std::string_view text);

}  // namespace stillwater::iface
