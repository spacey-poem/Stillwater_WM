#pragma once
// Windows programs (.exe, .msi) run from Files, with Wine or with Proton through umu-run.
//
//   Runner   plain Wine (`wine`, quick to start) or a Proton build (GE-Proton, Steam's) started by
//            umu-run (DXVK, VKD3D, protonfixes, the Steam runtime; the first start is slow)
//   Prefix   where the program's Windows lives:
//            - a program already inside a prefix (…/drive_c/…) runs in that prefix, with the runner
//              that made it (the .stillwater-runner marker, else Proton's own files tell);
//            - an installer (.msi, "setup", "install" in its name) gets a prefix of its own,
//              $XDG_DATA_HOME/stillwater/windows/<name>, so what it installs is kept apart;
//            - anything else runs in the runner's shared prefix (windows/shared-wine, shared-proton).
//   Lutris   "Add to Lutris" writes a small install script and hands it to `lutris -i`.
//
// Output goes to $XDG_STATE_HOME/stillwater/windows/<name>.log, the one place to look when a
// program doesn't come up.
#include <string>
#include <vector>

namespace files::winapps {

enum class RunnerKind { Wine, Proton };

struct Runner {
    RunnerKind kind = RunnerKind::Wine;
    std::string path;    // wine: the wine binary; proton: the build's folder (holds `proton`)
    std::string label;   // "Wine 10.0", "GE-Proton11-17"
};

// .exe with an MZ header, or .msi with a compound-file header. Reads the file: cache it.
bool isWindowsProgram(const std::string &path);
bool isMsi(const std::string &path);
// An installer by its name (.msi, "setup", "install")
bool isInstaller(const std::string &path);

// What is installed. umu-run: $PATH, then Lutris's copy; "" when there is none.
std::string umuRun();
std::vector<Runner> protonBuilds();  // newest first
bool wineAvailable();
Runner wine();                       // path "" when there is none
bool protonAvailable();              // a Proton build and umu-run

// The prefix folder that holds path (the parent of a drive_c with system.reg beside it), or "".
std::string enclosingPrefix(const std::string &path);
// The runner a prefix was made with: its marker, else Proton's own files; Wine when neither says.
RunnerKind prefixKind(const std::string &prefix);

// $XDG_DATA_HOME/stillwater/windows
std::string prefixRoot();
std::string sharedPrefix(RunnerKind kind);
// The installer's own prefix: prefixRoot()/<its name, made safe>
std::string installerPrefix(const std::string &path);

struct Plan {
    Runner runner;
    std::string prefix;
    bool newPrefix = false;    // the prefix doesn't exist yet: its first start sets it up
    bool ownPrefix = false;    // an installer's own
    bool insidePrefix = false; // the program is in a prefix already
    bool isolated = false;     // run inside bwrap (Wine only): isolatedCommand
};

// preferred: "auto" (Proton when it can, else Wine), "wine" or "proton"; a program inside a prefix
// keeps that prefix's runner unless forced. shared: an installer runs in the shared prefix.
// false when no runner fits.
bool plan(const std::string &path, const std::string &preferred, bool forced, bool shared, Plan *out);

// Isolation for programs you don't trust (Wine only: Proton's runtime is a bwrap container of its
// own). bwrap shows the program the system read-only, its prefix read-write and its own folder
// read-only; your home, the rest of $XDG_RUNTIME_DIR, the session bus and other processes are
// out of sight. The display (Wayland, X11), audio and the GPU stay; so does the network.
bool isolationAvailable();  // bwrap and Wine are installed
// The bwrap command line that runs `inner` so: env-free, `home` the home folder hidden, `runtime`
// $XDG_RUNTIME_DIR. Pure (no file system changes), for the test.
struct Isolation {
    std::string bwrap, home, runtime, wayland, x11Dir = "/tmp/.X11-unix", xauthority;
};
std::vector<std::string> isolatedCommand(const Isolation &iso, const std::string &program, const Plan &p,
                                         const std::vector<std::string> &inner);

// Starts it detached in its folder, the prefix and runner of the plan (the marker is written).
bool run(const std::string &path, const Plan &p);
std::string logPath(const std::string &path);

// Writes the install script and starts `lutris -i`. false: Lutris isn't installed or it couldn't start.
bool lutrisAvailable();
bool addToLutris(const std::string &path, std::string *error = nullptr);

// Safe as a folder and Lutris slug: lowercase letters, digits and '-' ("My Game Setup.exe" → "my-game-setup")
std::string slug(const std::string &name);

}  // namespace files::winapps
