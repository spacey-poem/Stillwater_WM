// The vault's cryptography, with OpenSSL's libcrypto and libargon2 opened at run time (as app
// storage's keystore does): distributions ship libcrypto.so.3 or .so.4, and a release binary linked
// to one won't start with the other; OpenSSL has Argon2id only from 3.2, so libargon2 (which
// cryptsetup brings everywhere) comes first and OpenSSL's ARGON2ID is the fallback.
//
// Byte strings are std::string throughout (the Qt version's QByteArray).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace vault::crypto {

// "" when libcrypto (and an Argon2id) can be had, else why not.
std::string available();

// AES-256-GCM: sealed = ciphertext ‖ 16-byte tag. False (and *out cleared) on any failure, or a
// tag that doesn't match.
bool gcm(bool seal, const std::string &key, const std::string &nonce, const std::string &aad,
         const std::string &in, std::string *out);

// AES-256-CTR from a 16-byte initial counter (the whole block is the counter, big-endian, as
// OpenSSL increments it), in place.
bool ctr(const std::string &key, const unsigned char counter[16], unsigned char *data, size_t length,
         size_t skip = 0);

// HMAC-SHA256, SHA-256.
std::string hmacSha256(const std::string &key, const std::string &data);
std::string sha256(const std::string &data);

// HKDF-SHA256 (RFC 5869) with no salt, `length` bytes.
std::string hkdfSha256(const std::string &key, const std::string &info, size_t length);

// Argon2id (RFC 9106), 32 bytes. "" on failure (*why says).
std::string argon2id(const std::string &password, const std::string &salt, uint32_t iterations,
                     uint32_t memKiB, uint32_t lanes, std::string *why = nullptr);
// The same through each implementation, for the test: "" when that one isn't there.
std::string argon2idLib(const std::string &password, const std::string &salt, uint32_t t, uint32_t m, uint32_t p);
std::string argon2idOpenssl(const std::string &password, const std::string &salt, uint32_t t, uint32_t m, uint32_t p);

// Random bytes (getrandom); aborts if the kernel has none.
std::string randomBytes(size_t n);

// Overwrites and empties.
void wipe(std::string &s);

}  // namespace vault::crypto
