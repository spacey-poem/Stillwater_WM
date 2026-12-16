// digest.cpp against published test vectors: SHA-1 and SHA-256 (FIPS 180), PBKDF2-HMAC-SHA256
// (RFC 7914 section 11 and the widely used RFC 6070-style vectors). These are the values OpenSSL
// gives, so vault PIN hashes and archive ids made before the switch still match.
#include "digest.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;

std::string hex(const uint8_t *p, size_t n) {
    static const char *d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += d[p[i] >> 4], s += d[p[i] & 15];
    return s;
}

void expect(const char *what, const std::string &got, const char *want) {
    if (got == want) return;
    ++failures;
    std::printf("FAIL %s\n  got  %s\n  want %s\n", what, got.c_str(), want);
}

void pbkdf2(const char *what, const std::string &pw, const std::string &salt, int rounds, size_t len, const char *want) {
    std::vector<uint8_t> out(len);
    if (!files::digest::pbkdf2Sha256(pw, reinterpret_cast<const uint8_t *>(salt.data()), salt.size(), rounds, out.data(), len)) {
        ++failures;
        std::printf("FAIL %s: returned false\n", what);
        return;
    }
    expect(what, hex(out.data(), len), want);
}

}  // namespace

int main() {
    using namespace files::digest;
    auto s1 = sha1("abc");
    expect("sha1 abc", hex(s1.data(), s1.size()), "a9993e364706816aba3e25717850c26c9cd0d89d");
    s1 = sha1("");
    expect("sha1 empty", hex(s1.data(), s1.size()), "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    auto s2 = sha256("abc");
    expect("sha256 abc", hex(s2.data(), s2.size()), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    pbkdf2("pbkdf2 c=1", "password", "salt", 1, 32, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b");
    pbkdf2("pbkdf2 c=2", "password", "salt", 2, 32, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43");
    pbkdf2("pbkdf2 c=4096", "password", "salt", 4096, 32, "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a");
    pbkdf2("pbkdf2 40 bytes (two blocks)", "passwordPASSWORDpassword", "saltSALTsaltSALTsaltSALTsaltSALTsalt", 4096, 40,
           "348c89dbcbd32b2f32d814b8116e84cf2b17347ebc1800181c4e2a1fb8dd53e1c635518c7dac47e9");
    pbkdf2("pbkdf2 rfc7914", "passwd", "salt", 1, 64,
           "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");

    uint8_t a[32] = {}, b[32] = {};
    if (!randomBytes(a, sizeof(a)) || !randomBytes(b, sizeof(b)) || constantTimeCompare(a, b, sizeof(a)) == 0) {
        ++failures;
        std::printf("FAIL randomBytes\n");
    }
    if (constantTimeCompare("same", "same", 4) != 0 || constantTimeCompare("same", "sane", 4) == 0) {
        ++failures;
        std::printf("FAIL constantTimeCompare\n");
    }

    std::printf(failures ? "%d failures\n" : "digest: all passed\n", failures);
    return failures ? 1 : 0;
}
