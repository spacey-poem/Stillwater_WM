// Hashes, a key derivation and random bytes for files-neo, on GLib (GChecksum, GHmac) and the
// kernel's getrandom(): no OpenSSL, whose soname differs between distributions (libcrypto.so.3
// vs .so.4), so a prebuilt files-neo starts on all of them. Outputs match OpenSSL's byte for
// byte (digest_test checks the published test vectors), so stored PIN hashes and archive ids
// stay valid.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace files::digest {

std::array<uint8_t, 20> sha1(std::string_view data);
std::array<uint8_t, 32> sha256(std::string_view data);

// PBKDF2 with HMAC-SHA256 (RFC 8018), as OpenSSL's PKCS5_PBKDF2_HMAC(..., EVP_sha256(), ...).
// False only for a bad argument (no output, no rounds).
bool pbkdf2Sha256(std::string_view password, const uint8_t *salt, size_t saltLen, int rounds,
                  uint8_t *out, size_t outLen);

// Cryptographically secure random bytes (getrandom); false if the kernel could not supply them.
bool randomBytes(void *out, size_t n);

// Constant-time comparison (CRYPTO_memcmp): 0 when equal.
int constantTimeCompare(const void *a, const void *b, size_t n);

}  // namespace files::digest
