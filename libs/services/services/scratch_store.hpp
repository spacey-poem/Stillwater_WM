#pragma once
// The scratchpad's pages without the shell: the shell's ScratchpadManager (the MyShell repo's
// core/scratchpad.cpp) over the same file, ~/.local/share/MyShell/TelemetryService/
// scratchpad.json, version 2, every field kept. An edit here is marked as the shell marks one
// (updated, device, dirty, seq), so the shell's cloud sync uploads it the next time a shell runs.
// Pages are ordered by creation time, then id; there is always at least one.
//
// The plugin uses it while no shell serves the pages (ui/topbar_glue.cpp); a shell that is
// connected keeps them, as before. Every change is written at once (atomic rename).
#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::svc {

class ScratchStore {
public:
    struct Note {
        std::string id, text, device;
        int64_t created = 0, updated = 0, rev = 0;
        bool dirty = false, deleted = false;
        uint64_t seq = 0;
        // A conflict cloud sync found: "edited" | "deleted", with the other machine's side.
        std::string conflict, theirText, theirDevice;
        int64_t theirRev = 0, theirUpdated = 0;
    };

    // `path` "": the shell's file under $XDG_DATA_HOME. `device`: this machine's name as pages
    // record it ("": $MYSHELL_SYNC_DEVICE, else the host name).
    explicit ScratchStore(std::string path = {}, std::string device = {});

    // (Re-)reads the file; a missing or unreadable one leaves one blank page.
    void load();

    // The pages on show (not removed), in order, and the current one's id.
    std::vector<const Note *> pages() const;
    const std::string &currentId() const { return currentId_; }
    const std::string &path() const { return path_; }

    // The shell's verbs (DesktopShell.qml scratchInput). Each returns true if it changed
    // anything (and wrote the file). add() makes the new page current.
    bool set(const std::string &id, const std::string &text);
    bool add();
    bool remove(const std::string &id);
    bool current(const std::string &id);
    // choice: mine | theirs | both (as ScratchpadManager::resolveConflict).
    bool resolve(const std::string &id, const std::string &choice);

private:
    int find(const std::string &id) const;
    int visibleCount() const;
    void touch(Note &n);
    void sort();
    void ensurePage();
    void fixCurrent(int indexBefore);
    int indexOf(const std::string &id) const;
    bool save();

    std::string path_, device_;
    std::vector<Note> notes_;
    std::string currentId_;
};

}  // namespace stillwater::svc
