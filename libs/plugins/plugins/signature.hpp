// Who made a package (docs/plugins.md "Signed packages"): an Ed25519 signature over everything in it,
// in a member of its own at the package's root, named SIGNATURE:
//
//   stillwater-signature 1
//   key <64 hex: the publisher's public key>
//   sig <128 hex: over the domain line "stillwater-package 1\n" and all the file lines below>
//   file <64 hex SHA-256> <size> <name>        every other file, sorted by name
//   ...
//
// The key says nothing about who a person is: it says that two packages come from the same hands. The
// first one installed is trusted for its review; from then on the id is that key's (EnabledList's
// publishers), and an update signed by anyone else is refused.
//
// libcrypto (3 or 4) is opened at run time, as everywhere here.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::plugins::signature {

inline constexpr const char *kMember = "SIGNATURE";
inline constexpr size_t kMaxText = 2u << 20;

struct File {
    std::string name;
    uint64_t size = 0;
    std::string sha256;  // hex
};

struct Signed {
    std::string key;  // hex
    std::vector<File> files;
    const File *find(const std::string &name) const;
};

std::string sha256Hex(const void *data, size_t n);  // "" without libcrypto

// A signing key: its secret half (64 hex) and its public one. False with why.
bool generate(std::string &secret, std::string &key, std::string &err);
std::string publicOf(const std::string &secret);  // "" if it isn't one

// The member's text for these files; "" with why.
std::string make(const std::string &secret, std::vector<File> files, std::string &err);
// Reads the member and checks the signature. That the files are the ones it lists is the caller's.
bool parse(const std::string &text, Signed &out, std::string &err);

// For people: "3f2a 91c0 77de 5b18", the key's first eight bytes.
std::string fingerprint(const std::string &key);

// This person's own signing key (<config home>/stillwater/signing.key, 0600), made by `stillwater-pkg
// keygen`; readKey: "" with why ("" why: there is none).
std::string keyPath();
std::string readKey(const std::string &path, std::string &why);

}  // namespace stillwater::plugins::signature
