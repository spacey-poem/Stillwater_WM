#include "crypto.hpp"

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/params.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string_view>
#include <sys/random.h>
#include <type_traits>

namespace vault::crypto {

namespace {

// The functions we take from libcrypto: their signatures are the same in 3.0 and 4.0 (the headers
// give the types; nothing is linked).
struct Lib {
    decltype(&EVP_CIPHER_CTX_new) ctxNew;
    decltype(&EVP_CIPHER_CTX_free) ctxFree;
    decltype(&EVP_CIPHER_CTX_ctrl) ctxCtrl;
    decltype(&EVP_CipherInit_ex) cipherInit;
    decltype(&EVP_CipherUpdate) cipherUpdate;
    decltype(&EVP_CipherFinal_ex) cipherFinal;
    decltype(&EVP_aes_256_gcm) aes256gcm;
    decltype(&EVP_aes_256_ctr) aes256ctr;
    decltype(&EVP_sha256) sha256;
    decltype(&EVP_Digest) digest;
    decltype(&HMAC) hmac;
    // Argon2id (3.2+): optional
    decltype(&EVP_KDF_fetch) kdfFetch = nullptr;
    decltype(&EVP_KDF_free) kdfFree = nullptr;
    decltype(&EVP_KDF_CTX_new) kdfCtxNew = nullptr;
    decltype(&EVP_KDF_CTX_free) kdfCtxFree = nullptr;
    decltype(&EVP_KDF_derive) kdfDerive = nullptr;
    int (*setMaxThreads)(OSSL_LIB_CTX *, uint64_t) = nullptr;
};

const Lib *lib() {
    static const Lib *l = []() -> const Lib * {
        static Lib c;
        for (const char *name : {"libcrypto.so.4", "libcrypto.so.3"}) {
            void *h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            bool all = true;
            auto get = [&](auto &fn, const char *sym, bool needed = true) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(::dlsym(h, sym));
                if (needed) all = all && fn;
            };
            get(c.ctxNew, "EVP_CIPHER_CTX_new");
            get(c.ctxFree, "EVP_CIPHER_CTX_free");
            get(c.ctxCtrl, "EVP_CIPHER_CTX_ctrl");
            get(c.cipherInit, "EVP_CipherInit_ex");
            get(c.cipherUpdate, "EVP_CipherUpdate");
            get(c.cipherFinal, "EVP_CipherFinal_ex");
            get(c.aes256gcm, "EVP_aes_256_gcm");
            get(c.aes256ctr, "EVP_aes_256_ctr");
            get(c.sha256, "EVP_sha256");
            get(c.digest, "EVP_Digest");
            get(c.hmac, "HMAC");
            get(c.kdfFetch, "EVP_KDF_fetch", false);
            get(c.kdfFree, "EVP_KDF_free", false);
            get(c.kdfCtxNew, "EVP_KDF_CTX_new", false);
            get(c.kdfCtxFree, "EVP_KDF_CTX_free", false);
            get(c.kdfDerive, "EVP_KDF_derive", false);
            get(c.setMaxThreads, "OSSL_set_max_threads", false);
            if (all) return &c;
            ::dlclose(h);
        }
        return nullptr;
    }();
    return l;
}

using Argon2idHashRaw = int (*)(uint32_t t, uint32_t mKiB, uint32_t lanes, const void *pwd, size_t pwdLen,
                                const void *salt, size_t saltLen, void *hash, size_t hashLen);

Argon2idHashRaw argon2Lib() {
    static const Argon2idHashRaw fn = [] {
        for (const char *name : {"libargon2.so.1", "libargon2.so"})
            if (void *h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL))
                if (auto f = reinterpret_cast<Argon2idHashRaw>(::dlsym(h, "argon2id_hash_raw"))) return f;
        return Argon2idHashRaw{};
    }();
    return fn;
}

const unsigned char *u(const std::string &s) { return reinterpret_cast<const unsigned char *>(s.data()); }

}  // namespace

std::string available() {
    if (!lib()) return "OpenSSL's libcrypto (libcrypto.so.4 or .so.3) isn't installed";
    if (!argon2Lib() && !lib()->kdfFetch) return "no Argon2id: install libargon2 (or OpenSSL 3.2 or later)";
    return {};
}

bool gcm(bool seal, const std::string &key, const std::string &nonce, const std::string &aad, const std::string &in,
         std::string *out) {
    out->clear();
    const Lib *L = lib();
    if (!L || key.size() != 32 || nonce.size() != 12) return false;
    if (!seal && in.size() < 16) return false;
    const size_t body = seal ? in.size() : in.size() - 16;
    EVP_CIPHER_CTX *c = L->ctxNew();
    if (!c) return false;
    std::string o(seal ? body + 16 : body, '\0');
    int n = 0, tail = 0;
    const int enc = seal ? 1 : 0;
    bool ok = L->cipherInit(c, L->aes256gcm(), nullptr, nullptr, nullptr, enc) == 1 &&
              L->ctxCtrl(c, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
              L->cipherInit(c, nullptr, nullptr, u(key), u(nonce), enc) == 1 &&
              (aad.empty() || L->cipherUpdate(c, nullptr, &n, u(aad), int(aad.size())) == 1);
    if (ok && body > 0)
        ok = L->cipherUpdate(c, reinterpret_cast<unsigned char *>(o.data()), &n, u(in), int(body)) == 1;
    if (ok && !seal) ok = L->ctxCtrl(c, EVP_CTRL_GCM_SET_TAG, 16, const_cast<char *>(in.data() + body)) == 1;
    if (ok)
        ok = L->cipherFinal(c, reinterpret_cast<unsigned char *>(o.data()) + (body > 0 ? n : 0), &tail) == 1;
    if (ok && seal) ok = L->ctxCtrl(c, EVP_CTRL_GCM_GET_TAG, 16, o.data() + body) == 1;
    L->ctxFree(c);
    if (!ok) {
        wipe(o);
        return false;
    }
    *out = std::move(o);
    return true;
}

bool ctr(const std::string &key, const unsigned char counter[16], unsigned char *data, size_t length, size_t skip) {
    const Lib *L = lib();
    if (!L || key.size() != 32) return false;
    EVP_CIPHER_CTX *c = L->ctxNew();
    if (!c) return false;
    bool ok = L->cipherInit(c, L->aes256ctr(), nullptr, u(key), counter, 1) == 1;
    int n = 0;
    // Into the block: the keystream's first bytes belong to earlier offsets.
    if (ok && skip) {
        unsigned char scratch[16] = {};
        ok = L->cipherUpdate(c, scratch, &n, scratch, int(skip)) == 1;
    }
    while (ok && length > 0) {
        const int chunk = int(std::min<size_t>(length, size_t(1) << 30));
        ok = L->cipherUpdate(c, data, &n, data, chunk) == 1;
        data += chunk;
        length -= size_t(chunk);
    }
    L->ctxFree(c);
    return ok;
}

std::string hmacSha256(const std::string &key, const std::string &data) {
    const Lib *L = lib();
    if (!L) return {};
    unsigned char out[32];
    unsigned int len = 0;
    if (!L->hmac(L->sha256(), key.data(), int(key.size()), u(data), data.size(), out, &len) || len != 32) return {};
    return std::string(reinterpret_cast<char *>(out), 32);
}

std::string sha256(const std::string &data) {
    const Lib *L = lib();
    if (!L) return {};
    unsigned char out[32];
    unsigned int len = 0;
    if (L->digest(data.data(), data.size(), out, &len, L->sha256(), nullptr) != 1 || len != 32) return {};
    return std::string(reinterpret_cast<char *>(out), 32);
}

std::string hkdfSha256(const std::string &key, const std::string &info, size_t length) {
    // Extract with no salt: HMAC keyed with 32 zero bytes (RFC 5869 2.2), as OpenSSL's HKDF.
    const std::string prk = hmacSha256(std::string(32, '\0'), key);
    if (prk.empty()) return {};
    std::string out, t;
    for (unsigned char i = 1; out.size() < length; ++i) {
        t = hmacSha256(prk, t + info + char(i));
        if (t.empty()) return {};
        out += t;
    }
    out.resize(length);
    return out;
}

std::string argon2idLib(const std::string &password, const std::string &salt, uint32_t t, uint32_t m, uint32_t p) {
    const Argon2idHashRaw fn = argon2Lib();
    if (!fn) return {};
    std::string out(32, '\0');
    if (fn(t, m, p, password.data(), password.size(), salt.data(), salt.size(), out.data(), out.size()) != 0) return {};
    return out;
}

std::string argon2idOpenssl(const std::string &password, const std::string &salt, uint32_t t, uint32_t m, uint32_t p) {
    const Lib *L = lib();
    if (!L || !L->kdfFetch) return {};
    static const bool threads = L->setMaxThreads && L->setMaxThreads(nullptr, 4) == 1;
    EVP_KDF *kdf = L->kdfFetch(nullptr, "ARGON2ID", nullptr);
    if (!kdf) return {};
    EVP_KDF_CTX *ctx = L->kdfCtxNew(kdf);
    L->kdfFree(kdf);
    if (!ctx) return {};
    uint32_t iterations = t, mem = m, lanes = p, nthreads = threads ? std::min(p, 4u) : 1;
    // OSSL_PARAMs filled by hand: the construct_* helpers would be more symbols to look up.
    auto octets = [](const char *key, const std::string &s) {
        OSSL_PARAM q{};
        q.key = key;
        q.data_type = OSSL_PARAM_OCTET_STRING;
        q.data = const_cast<char *>(s.data());
        q.data_size = s.size();
        q.return_size = OSSL_PARAM_UNMODIFIED;
        return q;
    };
    auto u32 = [](const char *key, uint32_t *v) {
        OSSL_PARAM q{};
        q.key = key;
        q.data_type = OSSL_PARAM_UNSIGNED_INTEGER;
        q.data = v;
        q.data_size = sizeof *v;
        q.return_size = OSSL_PARAM_UNMODIFIED;
        return q;
    };
    // ARGON2's own names as strings: OpenSSL's headers have them only from 3.2 (EL9 builds with 3.0)
    OSSL_PARAM params[] = {
        octets(OSSL_KDF_PARAM_PASSWORD, password), octets(OSSL_KDF_PARAM_SALT, salt),
        u32(OSSL_KDF_PARAM_ITER, &iterations),     u32("memcost", &mem),
        u32("lanes", &lanes),                      u32("threads", &nthreads),
        OSSL_PARAM{},
    };
    std::string out(32, '\0');
    const bool ok = L->kdfDerive(ctx, reinterpret_cast<unsigned char *>(out.data()), out.size(), params) == 1;
    L->kdfCtxFree(ctx);
    return ok ? out : std::string();
}

std::string argon2id(const std::string &password, const std::string &salt, uint32_t iterations, uint32_t memKiB,
                     uint32_t lanes, std::string *why) {
    std::string out = argon2idLib(password, salt, iterations, memKiB, lanes);
    if (out.empty()) out = argon2idOpenssl(password, salt, iterations, memKiB, lanes);
    if (out.empty() && why) {
        const std::string a = available();
        *why = a.empty() ? "Argon2id failed (not enough memory?)" : a;
    }
    return out;
}

std::string randomBytes(size_t n) {
    std::string out(n, '\0');
    size_t got = 0;
    while (got < n) {
        const ssize_t r = ::getrandom(out.data() + got, n - got, 0);
        if (r <= 0) {
            std::fprintf(stderr, "myshell-vault: no random bytes\n");
            std::abort();
        }
        got += size_t(r);
    }
    return out;
}

void wipe(std::string &s) {
    if (!s.empty()) ::explicit_bzero(s.data(), s.size());
    s.clear();
}

}  // namespace vault::crypto
