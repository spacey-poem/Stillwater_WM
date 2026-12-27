// The lock PINs, root's: /var/lib/stillwater-pins/<uid>, a yescrypt hash and the PIN's length. They
// were in each home folder, where any program of that account could put its own PIN in, or take the
// hash away and try all 4-8 digits. Only myshell-userswitchd reads or writes them; it counts tries.
#pragma once

#include <cstddef>
#include <string>
#include <sys/types.h>

namespace pinstore {

constexpr int kTries = 3;  // wrong in a row, then not before the password again

bool valid(const std::string &pin);
size_t length(uid_t uid);  // 0: no PIN
bool check(uid_t uid, const std::string &pin);
bool store(uid_t uid, const std::string &pin);
bool clear(uid_t uid);

}  // namespace pinstore
