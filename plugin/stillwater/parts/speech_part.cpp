#include "speech_part.hpp"

#include <algorithm>
#include <csignal>
#include <sstream>
#include <utility>

namespace stillwater::iface {

namespace {
constexpr size_t kMostLines = 400, kMostText = 60'000, kPiece = 900;

std::string plainLine(std::string_view s) {
    std::string o;
    for (const char c : s) o += (unsigned char)c < 0x20 || c == 0x7f ? ' ' : c;
    const size_t a = o.find_first_not_of(' '), b = o.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : o.substr(a, b - a + 1);
}
}  // namespace

std::string typeable(std::string_view text) {
    std::string o;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = (unsigned char)text[i];
        const size_t n = c < 0x80 ? 1 : c >= 0xf0 && c < 0xf5 ? 4 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xc2 && c < 0xe0 ? 2 : 0;
        bool whole = n && i + n <= text.size();
        for (size_t k = 1; whole && k < n; ++k) whole = ((unsigned char)text[i + k] & 0xc0) == 0x80;
        if (!whole) {
            ++i;
            continue;
        }
        const std::string_view l = text.substr(i, n);
        i += n;
        if (n == 1) o += c < 0x20 || c == 0x7f ? ' ' : char(c);
        else if (l == "\u2018" || l == "\u2019") o += '\'';
        else if (l == "\u201c" || l == "\u201d") o += '"';
        else if (l == "\u2013" || l == "\u2014") o += '-';
        else if (l == "\u2026") o += "...";
        else if (n == 2 && c == 0xc2 && (unsigned char)l[1] < 0xa0) continue;  // the other control characters
        else if (l == "\u00a0") o += ' ';
        else o += l;
    }
    return o;
}

void SpeechPart::setReader(bool on) {
    if (on == reader_) return;
    reader_ = on;
    failed_ = 0, fault_.clear();
    if (readerConn_) host_.sendLine(readerConn_, on && !away_ ? "EVENT:READER_MODE on" : "EVENT:READER_MODE off");
    else if (on) start();
}

void SpeechPart::setFront(uint32_t pid) {
    if (pid == front_) return;
    front_ = pid;
    if (readerConn_ && reader_) host_.sendLine(readerConn_, "EVENT:READER_FRONT " + std::to_string(pid));
}

void SpeechPart::read(const std::string &title, const std::string &text) {
    if (held_) return;
    title_ = plainLine(title);
    if (title_.empty()) title_ = "this window";
    say_.clear();
    say_.push_back("EVENT:READER_SAY " + title_);
    std::string_view rest = std::string_view(text).substr(0, kMostText);
    while (!rest.empty() && say_.size() < kMostLines) {
        const size_t end = std::min(rest.find('\n'), rest.size());
        std::string l = plainLine(rest.substr(0, end));
        rest.remove_prefix(std::min(end + 1, rest.size()));
        // In pieces, so that Stop and the next thing said don't wait for a page.
        while (!l.empty()) {
            size_t cut = l.size() <= kPiece ? l.size() : l.rfind(' ', kPiece);
            if (cut == std::string::npos || !cut) cut = kPiece;
            say_.push_back("EVENT:READER_ADD " + l.substr(0, cut));
            l.erase(0, cut);
        }
    }
    if (readerConn_) flush();
    else start();
    needs_.changed();
}

void SpeechPart::readStop() {
    say_.clear();
    if (readerConn_) host_.sendLine(readerConn_, "EVENT:READER_STOP");
    if (std::exchange(title_, {}).empty()) return;
    needs_.changed();
}

void SpeechPart::shellSays(const std::string &words, bool after) {
    if (!reader_ || away_) return;
    if (!std::exchange(shell_, true) && readerConn_) host_.sendLine(readerConn_, "EVENT:READER_SHELL on");
    if (const std::string l = plainLine(words).substr(0, kPiece); readerConn_ && !l.empty()) host_.sendLine(readerConn_, (after ? "EVENT:READER_ADD " : "EVENT:READER_SAY ") + l);
}

void SpeechPart::keySays(const std::string &words) {
    if (!reader_ || away_ || held_ || !readerConn_) return;
    if (const std::string l = plainLine(words).substr(0, kPiece); !l.empty()) host_.sendLine(readerConn_, "EVENT:READER_SAY " + l);
}

void SpeechPart::shellGone(const std::string &last) {
    if (!std::exchange(shell_, false) || !readerConn_) return;
    const std::string l = away_ ? std::string() : plainLine(last).substr(0, kPiece);
    host_.sendLine(readerConn_, l.empty() ? "EVENT:READER_SHELL off" : "EVENT:READER_SHELL told");
    if (!l.empty()) host_.sendLine(readerConn_, "EVENT:READER_SAY " + l);
}

void SpeechPart::start() {
    if (readerProcess_ || away_ || retry_) return;
    const std::string exe = needs_.program("stillwater-reader");
    if (exe.empty()) {
        title_.clear(), say_.clear();
        const std::string why = "stillwater-reader isn't installed";
        if (std::exchange(fault_, why) != why) needs_.tell("Nothing can be read out", why + ".");
        return;
    }
    startedMs_ = host_.timeMs();
    readerProcess_ = host_.processSpawn("exec '" + exe + "'", "speech reader");
}

void SpeechPart::flush() {
    for (const std::string &l : say_) host_.sendLine(readerConn_, l);
    say_.clear();
}

void SpeechPart::dictate(uint64_t window) {
    if (held_ || !window || window_ || dictateProcess_) return;
    const std::string exe = needs_.program("stillwater-dictate");
    if (exe.empty()) return needs_.tell("Dictation", "stillwater-dictate isn't installed.");
    if (title_.size()) readStop();  // it would hear itself
    window_ = window;
    heard_.clear();
    ending_ = wrote_ = faulted_ = false;
    dictateProcess_ = host_.processSpawn("exec '" + exe + "'", "speech dictate");
    if (!dictateProcess_) window_ = 0;
    needs_.changed();
}

void SpeechPart::dictateEnd() {
    if (!window_ || ending_) return;
    ending_ = true;
    if (dictateConn_) host_.sendLine(dictateConn_, "EVENT:DICTATE_END");
    needs_.changed();
}

// At once, what was said with it.
void SpeechPart::drop() {
    if (dictateProcess_) host_.processSignal(dictateProcess_, SIGTERM);
    if (std::exchange(window_, 0)) needs_.changed();
}

void SpeechPart::hold(bool locked, bool away) {
    if (!std::exchange(held_, locked || away) && held_) readStop(), drop();
    if (std::exchange(away_, away) == away) return;
    if (readerConn_ && reader_) host_.sendLine(readerConn_, away_ ? "EVENT:READER_MODE off" : "EVENT:READER_MODE on");
    else if (!away_ && reader_) start();
}

std::string SpeechPart::step() const {
    if (window_) return ending_ ? "Writing what you said" : heard_ == "hearing" ? "Hearing you" : heard_ == "working" ? "Writing it down" : heard_.empty() ? "Turning on the microphone" : "Listening";
    return title_.empty() ? std::string() : "Reading \u201c" + title_ + "\u201d";
}

void SpeechPart::hello(ms_handle conn, const std::string &role, const std::string &exe, bool verified) {
    if (!verified || exe.empty()) return;
    if (role == "reader" && !readerConn_ && exe == needs_.program("stillwater-reader")) {
        readerConn_ = conn;
        host_.sendLine(conn, "EVENT:READER_FRONT " + std::to_string(front_));
        host_.sendLine(conn, shell_ ? "EVENT:READER_SHELL on" : "EVENT:READER_SHELL off");  // (after a reload it may think otherwise)
        if (reader_ && !away_) host_.sendLine(conn, "EVENT:READER_MODE on");
        flush();
    } else if (role == "dictate" && !dictateConn_ && window_ && exe == needs_.program("stillwater-dictate")) {
        dictateConn_ = conn;
        if (ending_) host_.sendLine(conn, "EVENT:DICTATE_END");
    }
}

void SpeechPart::closed(ms_handle conn) {
    if (conn == readerConn_) readerConn_ = 0;
    if (conn == dictateConn_) dictateConn_ = 0;
}

bool SpeechPart::said(ms_handle conn, const std::string &cmd, std::istream &args) {
    if (cmd.rfind("READER_", 0) != 0 && cmd.rfind("DICTATE_", 0) != 0) return false;
    std::string rest;
    std::getline(args >> std::ws, rest);
    if (conn == readerConn_ && cmd == "READER_STATE") {
        if (rest == "idle" && say_.empty() && !title_.empty()) title_.clear(), needs_.changed();
    } else if (conn == readerConn_ && cmd == "READER_FAULT") {
        const std::string why = plainLine(rest).substr(0, 200);
        if (std::exchange(fault_, why) != why) needs_.tell("Nothing can be read out", why + ".");
        say_.clear();
        if (!title_.empty()) title_.clear(), needs_.changed();
    } else if (conn == dictateConn_ && window_ && cmd == "DICTATE_STATE") {
        const std::string now = rest == "hearing" || rest == "working" ? rest : "listening";
        if (std::exchange(heard_, now) != now) needs_.changed();
    } else if (conn == dictateConn_ && window_ && cmd == "DICTATE_TEXT") {
        const std::string text = typeable(rest);
        if (text.find_first_not_of(' ') != std::string::npos) needs_.type(window_, (std::exchange(wrote_, true) ? " " : "") + text);
    } else if (conn == dictateConn_ && window_ && cmd == "DICTATE_FAULT") {
        faulted_ = true;
        needs_.tell("Dictation", plainLine(rest).substr(0, 200) + ".");
    }
    return true;
}

void SpeechPart::processOpen(ms_handle process, std::string_view tag) {
    if (tag == "speech reader") readerProcess_ = process;
    if (tag == "speech dictate") {
        if (window_) dictateProcess_ = process;
        else host_.processSignal(process, SIGTERM);  // (nobody knows where to it types)
    }
}

bool SpeechPart::processExit(ms_handle process, int status) {
    if (!process) return false;
    if (process == dictateProcess_) {
        dictateProcess_ = 0, dictateConn_ = 0;
        const bool cut = window_ && !faulted_ && status != 0;
        if (std::exchange(window_, 0)) needs_.changed();
        if (cut) needs_.tell("Dictation", "It ended by itself.");
        return true;
    }
    if (process != readerProcess_) return false;
    readerProcess_ = 0, readerConn_ = 0;
    if (!say_.empty()) return start(), true;  // it was going as this was asked
    if (!title_.empty()) title_.clear(), needs_.changed();
    if (!reader_ || away_) return true;
    if (host_.timeMs() - startedMs_ > 60'000) failed_ = 0;
    host_.warn("speech: stillwater-reader ended by itself");
    if (!retry_) retry_ = host_.timerStart(1000u << std::min(failed_++, 6), false);
    return true;
}

bool SpeechPart::timer(ms_handle t) {
    if (!t || t != retry_) return false;
    retry_ = 0;
    if (reader_) start();
    return true;
}

void SpeechPart::stash(std::ostream &o) const {
    if (reader_) o << "speech\treader\n";
    if (window_) o << "speech\tdictate " << window_ << ' ' << ending_ << ' ' << wrote_ << '\n';
    if (!title_.empty()) o << "speech\treading " << title_ << '\n';
}

void SpeechPart::restore(std::istream &in) {
    std::string what;
    in >> what;
    if (what == "reader") reader_ = true;
    else if (what == "dictate") in >> window_ >> ending_ >> wrote_;
    else if (what == "reading") std::getline(in >> std::ws, title_);
}

std::string SpeechPart::status() const {
    std::ostringstream o;
    o << "reader " << (reader_ ? "on" : "off") << (held_ ? " (held)" : "") << " program=" << (readerConn_ ? "running" : readerProcess_ ? "starting" : "no") << " front=" << front_;
    if (!title_.empty()) o << " reading \"" << title_ << '"';
    if (!fault_.empty()) o << " fault \"" << fault_ << '"';
    o << "\ndictation " << (window_ ? "on" : "off");
    if (window_) o << " window=" << window_ << ' ' << (heard_.empty() ? "starting" : heard_) << (ending_ ? " ending" : "");
    return o.str();
}

}  // namespace stillwater::iface
