#pragma once
// One Settings window per account: the first instance holds a lock in $XDG_RUNTIME_DIR and
// listens on a socket beside it; a later launch hands its request (the page asked for, its
// XDG_ACTIVATION_TOKEN) to the running one, which shows that page and raises its window.
//
// The request: text lines, then the connection closes.
//   page <PAGE[#SECTION]>   only when --page was given
//   token <xdg activation token>
#include <string>

namespace settings::instance {

struct Request {
    std::string page;   // empty: stay on the page shown
    std::string token;  // empty: the running instance asks for its own
};

// The first instance: the listening socket (non-blocking), >= 0.
// -1: another instance runs and was handed `req`: exit.
// -2: no runtime dir or the socket failed: run on, as the only instance we can be.
int claim(const Request &req);

// On the listening socket's POLLIN: one waiting request (false: none, or unreadable).
bool accept(int listenFd, Request &out);

}  // namespace settings::instance
