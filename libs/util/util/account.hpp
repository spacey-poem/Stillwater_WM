#pragma once

// The per-account path roots (docs/second-account.md). Everything the Skia UI reads or writes
// for an account (its apps, pins, theme, scratchpad, notifications, Desktop, screen time...)
// takes its folders from here instead of getenv, so another account on screen can be served
// from its mirror ($XDG_RUNTIME_DIR/myshell-accounts/<uid>/home, filled by its agent).
//
// Compositor-wide state (dock width, workspace limits, brightness, the shader cache, sockets in
// the runtime dir) stays the primary's and keeps using the environment.
//
// current() is the account on screen; it is a copy, safe to take from any thread.

#include <cstdint>
#include <string>

namespace stillwater::account {

struct Paths {
    uint32_t uid = 0;
    std::string home;    // $HOME
    std::string config;  // $XDG_CONFIG_HOME, else home/.config
    std::string data;    // $XDG_DATA_HOME, else home/.local/share
    std::string state;   // $XDG_STATE_HOME, else home/.local/state
    std::string cache;   // $XDG_CACHE_HOME, else home/.cache
    bool mirror = false; // served from an agent's mirror (not the primary)
};

// The primary account's, from the environment.
Paths primary();
// An account's mirror rooted at `home` (XDG folders at their defaults below it).
Paths mirrored(uint32_t uid, const std::string &home);

// The account on screen (primary() until set).
Paths current();
void setCurrent(const Paths &p);
// Bumped by every setCurrent: caches of per-account data compare it to know they're stale.
uint64_t generation();

// Shorthands on current(): the folder, or "" when there is none.
std::string home();
std::string configHome();
std::string dataHome();
std::string stateHome();
std::string cacheHome();

}  // namespace stillwater::account
