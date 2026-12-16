// The lock PIN (compositor/src/lock_pin.cpp): a crypt(3) yescrypt hash of
// 4-8 digits in $XDG_CONFIG_HOME/myshell/lock-pin, its digit count on the
// second line. Only for the account the session runs as. Shared by
// myshell-lock (checks it) and the interface layer (GET/SET/CLEAR_LOCK_PIN).
#pragma once

#include <cstddef>
#include <string>

namespace lockpin {

std::string path();
bool valid(const std::string &pin);
bool isSet();
size_t length();  // the digits of the PIN set (0: unknown or none)
bool check(const std::string &pin);
bool store(const std::string &pin);
bool clear();
// The same for another account's file: the compositor's account reads and writes a person's
// PIN in their mirror (docs/updates.md, phase 7), which their agent keeps in step with their home.
bool isSetAt(const std::string &file);
size_t lengthAt(const std::string &file);
bool checkAt(const std::string &pin, const std::string &file);
bool storeAt(const std::string &pin, const std::string &file);
bool clearAt(const std::string &file);

// PAM for the calling process's account (myshell-lock, then swaylock, then
// login): ~2 s on a wrong password, so off the main thread.
bool checkOwnPassword(const std::string &password);

}  // namespace lockpin
