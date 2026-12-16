#include "digest.hpp"

#include <glib.h>

#include <cerrno>
#include <cstring>
#include <sys/random.h>

namespace files::digest {

namespace {

template <size_t N>
std::array<uint8_t, N> checksum(GChecksumType type, std::string_view data) {
    std::array<uint8_t, N> out{};
    GChecksum *c = g_checksum_new(type);
    g_checksum_update(c, reinterpret_cast<const guchar *>(data.data()), gssize(data.size()));
    gsize len = out.size();
    g_checksum_get_digest(c, out.data(), &len);
    g_checksum_free(c);
    return out;
}

}  // namespace

std::array<uint8_t, 20> sha1(std::string_view data) { return checksum<20>(G_CHECKSUM_SHA1, data); }
std::array<uint8_t, 32> sha256(std::string_view data) { return checksum<32>(G_CHECKSUM_SHA256, data); }

bool pbkdf2Sha256(std::string_view password, const uint8_t *salt, size_t saltLen, int rounds,
                  uint8_t *out, size_t outLen) {
    if (!out || outLen == 0 || rounds < 1) return false;
    constexpr size_t kLen = 32;
    // The password is the HMAC key throughout: key it once and copy the keyed state per block.
    GHmac *keyed = g_hmac_new(G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(password.data()), password.size());
    uint8_t u[kLen], t[kLen];
    for (uint32_t block = 1; outLen > 0; ++block) {
        const uint8_t be[4] = {uint8_t(block >> 24), uint8_t(block >> 16), uint8_t(block >> 8), uint8_t(block)};
        GHmac *h = g_hmac_copy(keyed);
        if (saltLen) g_hmac_update(h, salt, gssize(saltLen));
        g_hmac_update(h, be, 4);
        gsize len = kLen;
        g_hmac_get_digest(h, u, &len);
        g_hmac_unref(h);
        std::memcpy(t, u, kLen);
        for (int i = 1; i < rounds; ++i) {
            h = g_hmac_copy(keyed);
            g_hmac_update(h, u, kLen);
            len = kLen;
            g_hmac_get_digest(h, u, &len);
            g_hmac_unref(h);
            for (size_t j = 0; j < kLen; ++j) t[j] ^= u[j];
        }
        const size_t n = outLen < kLen ? outLen : kLen;
        std::memcpy(out, t, n);
        out += n;
        outLen -= n;
    }
    g_hmac_unref(keyed);
    explicit_bzero(u, sizeof(u));
    explicit_bzero(t, sizeof(t));
    return true;
}

bool randomBytes(void *out, size_t n) {
    auto *p = static_cast<uint8_t *>(out);
    while (n > 0) {
        const ssize_t r = getrandom(p, n, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += r;
        n -= size_t(r);
    }
    return true;
}

int constantTimeCompare(const void *a, const void *b, size_t n) {
    const auto *x = static_cast<const volatile uint8_t *>(a);
    const auto *y = static_cast<const volatile uint8_t *>(b);
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i) d |= uint8_t(x[i] ^ y[i]);
    return d;
}

}  // namespace files::digest
