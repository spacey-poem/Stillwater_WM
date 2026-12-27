// The lock PIN: 4-8 digits instead of the password, while someone is signed in. Root keeps it
// (myshell-userswitchd, system/userswitch/pin_store.*), checks it and counts the tries: without that
// service there is no PIN. The lock asks here; the interface layer (GET/SET/CLEAR_LOCK_PIN) asks the
// service itself and shares checkOwnPassword.
#pragma once

#include <cstddef>
#include <string>

namespace lockpin {

struct State {
    bool known = false;  // the service answered
    size_t length = 0;   // the PIN's digits, 0: none set
    int left = 0;        // tries before the password is wanted
    bool usable() const { return length > 0 && left > 0; }
};
enum class Answer { Right, Wrong, PasswordFirst };

std::string ownName();  // the calling process's account
State state(const std::string &user);
Answer check(const std::string &user, const std::string &pin);
// `password` was just right for `user`: the PIN's tries start over (the service checks it itself).
void passwordWas(const std::string &user, const std::string &password);

// PAM for the calling process's account (myshell-lock, then swaylock, then
// login): ~2 s on a wrong password, so off the main thread.
bool checkOwnPassword(const std::string &password);

}  // namespace lockpin
