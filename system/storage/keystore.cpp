#include "keystore.hpp"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <string.h>  // explicit_bzero
#include <type_traits>
#include <sys/random.h>

namespace stillwater::storage {

namespace {

constexpr char kMagic[6] = {'S', 'W', 'K', 'S', '1', '\0'};
constexpr size_t kHead = 6 + 12, kSalt = 16, kNonce = 12, kCt = 32, kTag = 16;
constexpr size_t kFile = kHead + kSalt + kNonce + kCt + kTag;

void putU32(std::string &s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(char((v >> (8 * i)) & 0xff));
}
uint32_t getU32(const std::string &s, size_t at) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t(uint8_t(s[at + i])) << (8 * i);
    return v;
}

// Argon2id from libargon2 (the reference implementation), opened at run time: cryptsetup, which app
// storage needs anyway, depends on it on every distribution, and its one call has been stable since
// 2016. OpenSSL has Argon2id only from 3.2 (Debian 12 has 3.0). Same function, same bytes: key files
// written by the OpenSSL version unwrap here (checked when this replaced it).
using Argon2idHashRaw = int (*)(uint32_t t, uint32_t mKiB, uint32_t lanes, const void *pwd, size_t pwdLen, const void *salt,
                                size_t saltLen, void *hash, size_t hashLen);

Argon2idHashRaw argon2Lib(std::string &why) {
    static const Argon2idHashRaw fn = [] {
        for (const char *name : {"libargon2.so.1", "libargon2.so"})
            if (void *h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL)) return reinterpret_cast<Argon2idHashRaw>(::dlsym(h, "argon2id_hash_raw"));
        return Argon2idHashRaw{};
    }();
    if (!fn) why = "libargon2 isn't installed (the argon2 / libargon2 package)";
    return fn;
}

bool argon2id(const std::string &password, const uint8_t *salt, const KdfCost &c, uint8_t out[32], std::string &why) {
    const Argon2idHashRaw fn = argon2Lib(why);
    if (!fn) return false;
    // Lanes run in threads of their own (libargon2 starts one per lane).
    const int rc = fn(c.t, c.mKiB, c.lanes, password.data(), password.size(), salt, kSalt, out, 32);
    if (rc != 0) why = "Argon2id failed (" + std::to_string(rc) + ")";
    return rc == 0;
}

// libcrypto, opened at run time like libargon2: distributions ship OpenSSL 3 (libcrypto.so.3) or 4
// (libcrypto.so.4, Fedora 45+), and a release binary linked to one won't start with the other. The
// headers (3.x) give the types and constants; these functions have the same signatures in 3.0 and 4.0.
struct Crypto {
    decltype(&EVP_CIPHER_CTX_new) ctxNew;
    decltype(&EVP_CIPHER_CTX_free) ctxFree;
    decltype(&EVP_CIPHER_CTX_ctrl) ctxCtrl;
    decltype(&EVP_EncryptInit_ex) encInit;
    decltype(&EVP_EncryptUpdate) encUpdate;
    decltype(&EVP_EncryptFinal_ex) encFinal;
    decltype(&EVP_DecryptInit_ex) decInit;
    decltype(&EVP_DecryptUpdate) decUpdate;
    decltype(&EVP_DecryptFinal_ex) decFinal;
    decltype(&EVP_aes_256_gcm) aes256gcm;
    decltype(&EVP_sha512) sha512;
    decltype(&HMAC) hmac;
};

const Crypto *cryptoLib() {
    static const Crypto *lib = []() -> const Crypto * {
        static Crypto c;
        for (const char *name : {"libcrypto.so.4", "libcrypto.so.3"}) {
            void *h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            bool all = true;
            auto get = [&](auto &fn, const char *sym) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(::dlsym(h, sym));
                all = all && fn;
            };
            get(c.ctxNew, "EVP_CIPHER_CTX_new");
            get(c.ctxFree, "EVP_CIPHER_CTX_free");
            get(c.ctxCtrl, "EVP_CIPHER_CTX_ctrl");
            get(c.encInit, "EVP_EncryptInit_ex");
            get(c.encUpdate, "EVP_EncryptUpdate");
            get(c.encFinal, "EVP_EncryptFinal_ex");
            get(c.decInit, "EVP_DecryptInit_ex");
            get(c.decUpdate, "EVP_DecryptUpdate");
            get(c.decFinal, "EVP_DecryptFinal_ex");
            get(c.aes256gcm, "EVP_aes_256_gcm");
            get(c.sha512, "EVP_sha512");
            get(c.hmac, "HMAC");
            if (all) return &c;
            ::dlclose(h);
        }
        return nullptr;
    }();
    return lib;
}

// AES-256-GCM, one shot, of `size` bytes. aad: what they belong to.
bool gcm(bool seal, const uint8_t key[32], const uint8_t *nonce, const std::string &aad, const uint8_t *in, uint8_t *out,
         uint8_t *tag, size_t size = kCt) {
    const Crypto *L = cryptoLib();
    if (!L) return false;
    EVP_CIPHER_CTX *c = L->ctxNew();
    if (!c) return false;
    int n = 0;
    bool ok = (seal ? L->encInit(c, L->aes256gcm(), nullptr, nullptr, nullptr)
                    : L->decInit(c, L->aes256gcm(), nullptr, nullptr, nullptr)) == 1 &&
              L->ctxCtrl(c, EVP_CTRL_GCM_SET_IVLEN, int(kNonce), nullptr) == 1 &&
              (seal ? L->encInit(c, nullptr, nullptr, key, nonce) : L->decInit(c, nullptr, nullptr, key, nonce)) == 1;
    if (ok) {
        ok = (seal ? L->encUpdate(c, nullptr, &n, reinterpret_cast<const uint8_t *>(aad.data()), int(aad.size()))
                   : L->decUpdate(c, nullptr, &n, reinterpret_cast<const uint8_t *>(aad.data()), int(aad.size()))) == 1;
    }
    n = 0;
    if (ok && size) ok = (seal ? L->encUpdate(c, out, &n, in, int(size)) : L->decUpdate(c, out, &n, in, int(size))) == 1;
    if (ok && seal) {
        ok = L->encFinal(c, out + n, &n) == 1 && L->ctxCtrl(c, EVP_CTRL_GCM_GET_TAG, int(kTag), tag) == 1;
    } else if (ok) {
        ok = L->ctxCtrl(c, EVP_CTRL_GCM_SET_TAG, int(kTag), tag) == 1 && L->decFinal(c, out + n, &n) == 1;
    }
    L->ctxFree(c);
    return ok;
}

std::string aadOf(const std::string &head, uint32_t uid) { return head + "uid=" + std::to_string(uid); }

}  // namespace

void wipe(void *p, size_t n) {
    if (p && n) ::explicit_bzero(p, n);
}

bool randomMaster(Master &out) {
    size_t got = 0;
    while (got < out.size()) {
        const ssize_t n = ::getrandom(out.data() + got, out.size() - got, 0);
        if (n <= 0) return false;
        got += size_t(n);
    }
    return true;
}

std::string wrap(const Master &master, uint32_t uid, const std::string &password, std::string &why, KdfCost cost) {
    std::string head(kMagic, sizeof kMagic);
    putU32(head, cost.t);
    putU32(head, cost.mKiB);
    putU32(head, cost.lanes);
    uint8_t salt[kSalt], nonce[kNonce], kek[32], ct[kCt], tag[kTag];
    if (::getrandom(salt, sizeof salt, 0) != ssize_t(sizeof salt) || ::getrandom(nonce, sizeof nonce, 0) != ssize_t(sizeof nonce)) {
        why = "no random bytes";
        return {};
    }
    if (!cryptoLib()) {
        why = "OpenSSL's libcrypto (libcrypto.so.4 or .so.3) isn't installed";
        return {};
    }
    if (!argon2id(password, salt, cost, kek, why)) return {};
    const bool ok = gcm(true, kek, nonce, aadOf(head, uid), master.data(), ct, tag);
    wipe(kek, sizeof kek);
    if (!ok) {
        why = "AES-GCM failed";
        return {};
    }
    std::string out = head;
    out.append(reinterpret_cast<char *>(salt), kSalt);
    out.append(reinterpret_cast<char *>(nonce), kNonce);
    out.append(reinterpret_cast<char *>(ct), kCt);
    out.append(reinterpret_cast<char *>(tag), kTag);
    return out;
}

bool unwrap(const std::string &file, uint32_t uid, const std::string &password, Master &out, std::string &why) {
    if (file.size() != kFile || std::memcmp(file.data(), kMagic, sizeof kMagic) != 0) {
        why = "not a storage key file";
        return false;
    }
    KdfCost cost{getU32(file, 6), getU32(file, 10), getU32(file, 14)};
    // Within what this machine would make: a crafted file can't make the KDF take all memory.
    if (cost.t < 1 || cost.t > 16 || cost.mKiB < 8 * 1024 || cost.mKiB > 1024 * 1024 || cost.lanes < 1 || cost.lanes > 16) {
        why = "the key file's cost is out of range";
        return false;
    }
    if (!cryptoLib()) {
        why = "OpenSSL's libcrypto (libcrypto.so.4 or .so.3) isn't installed";
        return false;
    }
    const std::string head = file.substr(0, kHead);
    const auto *p = reinterpret_cast<const uint8_t *>(file.data()) + kHead;
    uint8_t kek[32], tag[kTag];
    std::memcpy(tag, p + kSalt + kNonce + kCt, kTag);
    if (!argon2id(password, p, cost, kek, why)) return false;
    const bool ok = gcm(false, kek, p + kSalt, aadOf(head, uid), p + kSalt + kNonce, out.data(), tag);
    wipe(kek, sizeof kek);
    if (!ok) {
        wipe(out.data(), out.size());
        why = "wrong password";
    }
    return ok;
}

std::string imageKeyHex(const Master &master, const std::string &id) {
    const std::string label = "stillwater-storage app " + id;
    uint8_t mac[64];
    unsigned len = 0;
    const Crypto *L = cryptoLib();
    if (!L || !L->hmac(L->sha512(), master.data(), int(master.size()), reinterpret_cast<const uint8_t *>(label.data()), label.size(), mac, &len) ||
        len != 64)
        return {};
    static const char *hex = "0123456789abcdef";
    std::string out;
    out.reserve(128);
    for (uint8_t b : mac) out.push_back(hex[b >> 4]), out.push_back(hex[b & 15]);
    wipe(mac, sizeof mac);
    return out;
}

bool kvKey(const Master &master, const std::string &cls, const std::string &id, Master &out) {
    if (cls != "confined" && cls != "connected") return false;
    const std::string label = "stillwater-storage kv " + cls + " " + id;
    uint8_t mac[64];
    unsigned len = 0;
    const Crypto *L = cryptoLib();
    const bool ok = L && L->hmac(L->sha512(), master.data(), int(master.size()),
                                 reinterpret_cast<const uint8_t *>(label.data()), label.size(), mac, &len) &&
                    len == 64;
    if (ok) std::memcpy(out.data(), mac, out.size());
    else wipe(out.data(), out.size());
    wipe(mac, sizeof mac);
    return ok;
}

bool settingsKey(const Master &master, Master &out) {
    static const std::string label = "stillwater-storage settings";
    uint8_t mac[64];
    unsigned len = 0;
    const Crypto *L = cryptoLib();
    const bool ok = L && L->hmac(L->sha512(), master.data(), int(master.size()), reinterpret_cast<const uint8_t *>(label.data()), label.size(), mac, &len) && len == 64;
    if (ok) std::memcpy(out.data(), mac, out.size());
    else wipe(out.data(), out.size());
    wipe(mac, sizeof mac);
    return ok;
}

std::string sealText(const Master &key, const std::string &what, const std::string &text) {
    Master fresh;
    if (text.size() > (1u << 30) || !randomMaster(fresh)) return {};
    std::string out(kNonce + text.size() + kTag, '\0');
    uint8_t *p = reinterpret_cast<uint8_t *>(out.data());
    std::memcpy(p, fresh.data(), kNonce);
    return gcm(true, key.data(), p, what, reinterpret_cast<const uint8_t *>(text.data()), p + kNonce, p + kNonce + text.size(), text.size()) ? out : std::string();
}

bool openText(const Master &key, const std::string &what, const std::string &sealed, std::string &text) {
    if (sealed.size() < kNonce + kTag) return false;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(sealed.data());
    const size_t size = sealed.size() - kNonce - kTag;
    uint8_t tag[kTag];
    std::memcpy(tag, p + kNonce + size, kTag);
    text.assign(size, '\0');
    if (gcm(false, key.data(), p, what, p + kNonce, reinterpret_cast<uint8_t *>(text.data()), tag, size)) return true;
    wipe(text);
    return false;
}

}  // namespace stillwater::storage
