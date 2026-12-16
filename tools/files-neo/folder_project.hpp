#pragma once
// A folder as a code project (its item page's Git and Run cards): what builds it, read from the
// names at its top (CMakeLists.txt, Cargo.toml, package.json's scripts, meson.build, a Makefile's
// targets, go.mod, pyproject.toml, build.sh / install.sh), and the git repository it is in.
//
// Nothing of the folder's runs here. Git does, carefully: a repository's own config can name
// programs that `git status` would start (core.fsmonitor; a filter's clean or process command
// when a file's stat changed), so git runs with fsmonitor and hooks off, and not at all when the
// repository's own config has a filter or includes another file (`trusted` false: the card says
// so and offers the terminal). The page asks from a thread: git status can take a while.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace files::project {

struct Command {
    std::string label;      // what the button says ("cmake --build build")
    std::string command;    // what the terminal runs (usually the same)
    std::string from;       // the file it came from ("CMakeLists.txt")
};

struct Change {
    std::string code;       // "M", "A", "D", "R", "??", "U" (conflict)
    std::string path;       // from the repository's top
    bool staged = false;
};

struct Git {
    bool repo = false;      // in one
    bool trusted = true;    // its config may be read by git (see above); false: status not asked
    std::string why;        // !trusted: what in its config
    std::string top;        // its top folder
    std::string branch;     // "" detached
    std::string head;       // short commit
    std::string upstream;
    int ahead = 0, behind = 0;
    std::vector<Change> changes;   // up to 50
    size_t changed = 0;            // all of them
    size_t untracked = 0;
    std::string lastSubject, lastWhen, lastAuthor;
    int64_t lastTime = 0;
    bool error = false;            // git said no (a broken repository, not owned by us)
};

struct Info {
    std::vector<std::string> kinds;    // "Git repository", "CMake", "Cargo", ...
    std::vector<Command> commands;     // up to 10, in the order a person would reach for them
    Git git;
    bool isProject() const { return git.repo || !kinds.empty(); }
};

// Runs argv, its stdout into *out; the exit code (spawn.hpp's runWait in Files, a fake in tests)
using Runner = std::function<int(const std::vector<std::string> &argv, std::string *out)>;

Info read(const std::string &dir, const Runner &run, bool withGit = true);

// The repository's own config names a program git status could start: "" when not, else why
std::string untrustedConfig(const std::string &gitDir);

}  // namespace files::project
