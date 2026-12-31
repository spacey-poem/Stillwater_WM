// A person's storage key (docs/storage.md): 32 random bytes made the first time they sign in with a
// password, kept on disk only wrapped by that password, so the apps' encrypted images open only
// after a sign-in (or an explicit unlock with the password).
//
//   <state>/<uid>/key   "SWKS1\0" | u32 t | u32 m (KiB) | u32 lanes | salt[16] | nonce[12] | ct[32] | tag[16]
//
// The wrapping key is Argon2id(password, salt; t, m, lanes) (libargon2); the master key is
// sealed with AES-256-GCM under it, the header and the uid as associated data (a file copied to
// another account doesn't open). A wrong password fails the tag. A new password re-wraps the same
// master key, so the images never change.
//
// Each image's key is derived, never stored: HMAC-SHA512(master, "stillwater-storage app <id>").
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace stillwater::storage {

using Master = std::array<uint8_t, 32>;

struct KdfCost {
    uint32_t t = 2, mKiB = 64 * 1024, lanes = 4;  // 64 MiB, 4 threads: a few hundred ms at sign-in
};

// Wraps `master` for `uid` with `password`: the file's bytes, or "" with why.
std::string wrap(const Master &master, uint32_t uid, const std::string &password, std::string &why, KdfCost cost = {});
// Unwraps a key file's bytes; false with why ("wrong password" when the tag fails).
bool unwrap(const std::string &file, uint32_t uid, const std::string &password, Master &out, std::string &why);
// 32 random bytes from the kernel; false if it has none to give.
bool randomMaster(Master &out);
// The key of app `id`'s image, as 128 hex digits (what cryptsetup reads from its key file).
std::string imageKeyHex(const Master &master, const std::string &id);
// 32-byte key for plugin `id`'s KV storage under `cls` ("confined" or "connected").
// Domain-separated from app image keys and across classes.
bool kvKey(const Master &master, const std::string &cls, const std::string &id, Master &out);
// The key of the person's sealed settings (settings.hpp).
bool settingsKey(const Master &master, Master &out);
// AES-256-GCM: nonce, text, tag. `what` it is, is bound in: it opens as nothing else. "" / false: it can't be done.
std::string sealText(const Master &key, const std::string &what, const std::string &text);
bool openText(const Master &key, const std::string &what, const std::string &sealed, std::string &text);
// Overwrites memory the compiler may not optimise away.
void wipe(void *p, size_t n);
inline void wipe(std::string &s) { wipe(s.data(), s.size()), s.clear(); }

}  // namespace stillwater::storage
