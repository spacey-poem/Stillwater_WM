// The apps' encrypted storage, from the asking side (docs/storage.md; the daemon is
// system/storage/storaged.cpp). No dependencies: stillwater-app, files and the stillwater-storage
// tool share it.
//
// An app's storage is a folder that no path reaches: the daemon mounts the app's image in its own
// mount namespace and hands the folder over as an open descriptor; the asker works beneath it
// (openat2 RESOLVE_BENEATH, or "/proc/self/fd/<n>/..." for path-based code in the same process).
//
// STILLWATER_STORAGE_DIR (tests, development; NOT encrypted): <dir>/<app id> plain folders instead
// of the daemon, made 0700 on first use.
#pragma once

#include <string>
#include <vector>

namespace stillwater::storage {

// The first thing in main() of the two programs that may open app storage (role "app": stillwater-app,
// "files": Files). An installed one becomes itself again through stillwater-storage-pass, which
// brings the pass the daemon asks for (docs/storage.md "Who can reach a space"), with the same
// arguments and pid; this returns in the second run, or at once for a program that isn't the
// installed one, or without the storage service: then it runs on, without storage.
void becomeTrusted(const char *role, int argc, char **argv);
// The second half of it, for the interface layer: its process (plugin/split/process.cpp) did the first. Before anything is
// started from here. In the core, or without a pass: nothing.
void takePass();
// This process's pass ("" none), for the network broker (libs/net), which asks the daemon whether it holds.
const std::string &passText();
// Who signed the app this process runs (plugins/signature.hpp's key, "" nobody): sent with each openApp,
// and kept by the daemon as the only one that may open that app's space from then on.
void setPublisher(std::string key);

// The daemon's socket (STILLWATER_STORAGED_SOCKET overrides it, for tests).
std::string socketPath();

// One request (docs/storage.md), its reply line ("OK ..." / "ERR ..."); "" when nobody answers.
// *fd: a descriptor that came with the reply (else -1); the caller closes it.
std::string request(const std::string &req, int *fd = nullptr, int timeoutMs = 15000);

// App `appId`'s folder, O_RDONLY | O_DIRECTORY (the caller closes it); -1 and why not.
int openApp(const std::string &appId, std::string &why);
// Plugin `appId`'s 256-bit KV encryption key (domain-separated by class: confined vs connected).
// Returns false with `why` when locked or unavailable.
// `signer`: who signed that plugin, where one process runs several (null: setPublisher's).
bool kvKey(const std::string &appId, bool confined, unsigned char out[32], std::string &why, const std::string *signer = nullptr, int timeoutMs = 15000);
// The apps that have storage (made at least once), for the files app.
std::vector<std::string> listApps(std::string &why);

enum class State { Missing, Unset, Locked, Unlocked };  // Missing: no daemon
State state(int *imagesOpen = nullptr);
// The person's password, to open storage after a sign-in that had none (autologin). "" ok, else why.
std::string unlock(const std::string &password);

}  // namespace stillwater::storage
