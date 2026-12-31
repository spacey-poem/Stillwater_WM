// Sound follows its window: what each app plays is heard from its window's side of the screen (docs/spatial-audio-plan.md).
//
// This part says whose sound is where; `stillwater-spatial` (tools/spatial, a program beside the core) does the sound, so nothing here
// is ever heard: not a reload, not a hang. The program is started when there is first something to place, hears of it on
// myshell-wm.sock (HELLO spatial), lets everything go when told to end or when we are gone, and ends itself.
//
// A stream once placed stays with the program: letting go or taking over is 40 ms of silence. So of a minimized window it is
// only told that it is (what is done with its sound, if anything, is the engine's to say); so does that of an app whose window was closed and that plays on.
#pragma once

#include "sound_places.hpp"
#include "stillwater/plugin.hpp"

#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace stillwater::svc {
struct Audio;
struct Media;
}

namespace stillwater::iface {

class SpatialPart {
public:
    // What on the screen a window's sound comes from: itself, or the card it is carried as. The core tells the program where that is, frame
    // by frame (Host::placeShare): nothing is said while it moves, only when it is another thing.
    struct Live {
        ms_handle item = 0;
        std::optional<ms_frect> part;  // of a node
        bool fades = true;             // spatial::where
    };
    struct Needs {
        std::function<std::string()> program;                                    // its path, "": not installed
        std::function<std::vector<sound::Win>()> windows;                        // scopes left empty
        std::function<std::optional<sound::Place>(uint64_t window)> place;       // none: it has no place
        std::function<std::optional<Live>(uint64_t window)> live;                // none: as place says
        std::function<spatial::Screen()> screen;
    };
    SpatialPart(Host &host, Needs needs) : host_(host), needs_(std::move(needs)) {}
    SpatialPart(const SpatialPart &) = delete;
    SpatialPart &operator=(const SpatialPart &) = delete;

    struct Prefs {
        bool speakers = true, headphones = false;  // each its own: panned between two speakers; through the ears' filters
        std::string engine;            // the package whose engine does it, "": the one that comes with us
        std::set<std::string> out;     // app ids the person took out
        bool operator==(const Prefs &) const = default;
    };
    void setPrefs(const Prefs &p);
    const Prefs &prefs() const { return prefs_; }
    bool on() const { return prefs_.speakers || prefs_.headphones; }
    bool follows() const { return on_(present_ && !speakers_); }  // on the output in use
    bool installed() const { return !needs_.program().empty(); }
    bool headphones() const { return present_ && !speakers_; }  // they are the output in use
    const std::string &fault() const { return fault_; }         // why it can't be done on headphones, "": it can, or nobody asked
    const std::string &engine() const { return engine_; }            // the package in use, "": not known, "-": none
    const std::string &engineNote() const { return engineNote_; }    // why it isn't the chosen one
    // What plays, for Settings: an app once, `note` why it isn't placed ("": it is).
    struct App {
        std::string id, name, note;  // id: its window's app id, "" when that isn't known
    };
    std::vector<App> apps() const;
    bool background(uint32_t pid) const;  // that process plays with no window open
    void status(const svc::Audio &a, const svc::Media &m);  // what plays, on what, and what players say of it
    void windowsChanged();            // one came, went or changed
    void viewMoved();                 // the same windows, elsewhere on the screen

    // The program's side. hello: false if it isn't ours.
    bool hello(ms_handle conn, const std::string &exe, bool verified);
    void closed(ms_handle conn);
    bool said(ms_handle conn, const std::string &cmd, std::istream &args);
    void processOpen(ms_handle process) { process_ = process; }  // after a reload
    bool processExit(ms_handle process);
    bool timer(ms_handle t);

    void stash(std::ostream &o) const;  // lines "spatial\t..."
    void restore(std::istream &in);
    std::string status() const;

private:
    struct Playing {
        uint32_t node = 0;
        std::string app;
        sound::Item item;
        std::string id;                    // its window's app id
        std::optional<sound::Place> told;  // what the program was last told
        std::string state;                 // what it said
        uint64_t toldMs = 0;
        int slot = -1;  // of the core's page, what is in it
        Live live;
        bool left = false;                 // someone sent it elsewhere, or it can't be done: not again
    };
    bool on_(bool phones) const { return phones ? prefs_.headphones && fault_.empty() : prefs_.speakers; }
    bool wanted() const { return on_(!speakers_); }
    bool placed(const Playing &p) const { return p.item.match.window && !prefs_.out.count(p.id); }
    void rematch();
    void sayEngine();
    void tell();
    void live();
    void end();
    void later(uint32_t ms);
    const std::string &scopeOf(uint32_t pid);

    Host &host_;
    Needs needs_;
    Prefs prefs_;
    bool present_ = false, speakers_ = false;
    std::string outKind_, fault_, engine_, engineNote_, mode_;  // mode_: the last the program was told
    std::vector<sound::Player> players_;
    uint64_t settleAt_ = 0;  // streams or players changed: looked at again then (0: settled)
    std::map<uint32_t, Playing> playing_;          // by the stream's index
    std::map<uint32_t, std::pair<uint64_t, bool>> had_;  // node -> window and Stream::own, from before a reload, until its stream is seen
    std::map<uint32_t, std::string> scopes_;       // of windows' processes
    ms_handle process_ = 0, conn_ = 0, timer_ = 0;
    bool ending_ = false;
    uint32_t slots_ = 0;  // taken, a bit each
    spatial::Screen screen_;
    int failed_ = 0;
    uint64_t startedMs_ = 0, retryMs_ = 0, toldMs_ = 0;
};

}  // namespace stillwater::iface
