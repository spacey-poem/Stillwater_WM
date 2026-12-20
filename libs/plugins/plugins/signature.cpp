#include "plugins/signature.hpp"

#include "plugins/package.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dlfcn.h>
#include <set>
#include <sys/stat.h>
#include <type_traits>

namespace stillwater::plugins::signature {

namespace {

constexpr const char *kMagic = "stillwater-signature 1\n";
constexpr const char *kDomain = "stillwater-package 1\n";
constexpr const char *kKeyMagic = "stillwater-signing-key 1\n";
constexpr int kEd25519 = 1087;  // NID_ED25519

// What is taken from libcrypto: the same in 3 and 4, declared here so its headers aren't needed.
struct Lib {
    void *(*newPrivate)(int, void *, const unsigned char *, size_t);
    void *(*newPublic)(int, void *, const unsigned char *, size_t);
    int (*getPublic)(const void *, unsigned char *, size_t *);
    void (*pkeyFree)(void *);
    void *(*ctxNew)();
    void (*ctxFree)(void *);
    int (*signInit)(void *, void **, const void *, void *, void *);
    int (*sign)(void *, unsigned char *, size_t *, const unsigned char *, size_t);
    int (*verifyInit)(void *, void **, const void *, void *, void *);
    int (*verify)(void *, const unsigned char *, size_t, const unsigned char *, size_t);
    const void *(*sha256)();
    int (*digest)(const void *, size_t, unsigned char *, unsigned *, const void *, void *);
    int (*random)(unsigned char *, int);
};

const Lib *lib() {
    static const Lib *l = []() -> const Lib * {
        static Lib c;
        for (const char *name : {"libcrypto.so.4", "libcrypto.so.3"}) {
            void *h = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (!h) continue;
            bool all = true;
            auto get = [&](auto &fn, const char *sym) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(::dlsym(h, sym));
                all = all && fn;
            };
            get(c.newPrivate, "EVP_PKEY_new_raw_private_key");
            get(c.newPublic, "EVP_PKEY_new_raw_public_key");
            get(c.getPublic, "EVP_PKEY_get_raw_public_key");
            get(c.pkeyFree, "EVP_PKEY_free");
            get(c.ctxNew, "EVP_MD_CTX_new");
            get(c.ctxFree, "EVP_MD_CTX_free");
            get(c.signInit, "EVP_DigestSignInit");
            get(c.sign, "EVP_DigestSign");
            get(c.verifyInit, "EVP_DigestVerifyInit");
            get(c.verify, "EVP_DigestVerify");
            get(c.sha256, "EVP_sha256");
            get(c.digest, "EVP_Digest");
            get(c.random, "RAND_bytes");
            if (all) return &c;
            ::dlclose(h);
        }
        return nullptr;
    }();
    return l;
}

constexpr const char *kNoLib = "OpenSSL's libcrypto (libcrypto.so.4 or .so.3) isn't installed";

std::string hex(const unsigned char *p, size_t n) {
    static const char *d = "0123456789abcdef";
    std::string o;
    o.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) o += d[p[i] >> 4], o += d[p[i] & 15];
    return o;
}

// Exactly n bytes of lower-case hex (one spelling of a key: they are compared as text).
bool unhex(const std::string &s, unsigned char *out, size_t n) {
    if (s.size() != n * 2) return false;
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (size_t i = 0; i < n; ++i) {
        const int a = v(s[2 * i]), b = v(s[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        out[i] = (unsigned char)(a << 4 | b);
    }
    return true;
}

struct Key {
    void *k;
    ~Key() {
        if (k) lib()->pkeyFree(k);
    }
};
struct Ctx {
    void *c = lib()->ctxNew();
    ~Ctx() {
        if (c) lib()->ctxFree(c);
    }
};
const unsigned char *u(const std::string &s) { return reinterpret_cast<const unsigned char *>(s.data()); }

}  // namespace

const File *Signed::find(const std::string &name) const {
    for (const File &f : files)
        if (f.name == name) return &f;
    return nullptr;
}

std::string sha256Hex(const void *data, size_t n) {
    unsigned char md[64];
    unsigned len = 0;
    if (!lib() || lib()->digest(data, n, md, &len, lib()->sha256(), nullptr) != 1 || len != 32) return {};
    return hex(md, 32);
}

bool generate(std::string &secret, std::string &key, std::string &err) {
    unsigned char seed[32];
    if (!lib()) return err = kNoLib, false;
    if (lib()->random(seed, 32) != 1) return err = "no random bytes", false;
    secret = hex(seed, 32);
    key = publicOf(secret);
    return key.empty() ? (err = "libcrypto can't make an Ed25519 key", false) : true;
}

std::string publicOf(const std::string &secret) {
    unsigned char seed[32], pub[32];
    size_t n = 32;
    if (!lib() || !unhex(secret, seed, 32)) return {};
    const Key k{lib()->newPrivate(kEd25519, nullptr, seed, 32)};
    return k.k && lib()->getPublic(k.k, pub, &n) == 1 && n == 32 ? hex(pub, 32) : std::string();
}

std::string make(const std::string &secret, std::vector<File> files, std::string &err) {
    if (!lib()) return err = kNoLib, std::string();
    const std::string key = publicOf(secret);
    unsigned char seed[32], sig[64];
    if (key.empty() || !unhex(secret, seed, 32)) return err = "not a signing key", std::string();
    std::sort(files.begin(), files.end(), [](const File &a, const File &b) { return a.name < b.name; });
    std::string list;
    for (const File &f : files) list += "file " + f.sha256 + " " + std::to_string(f.size) + " " + f.name + "\n";
    const std::string msg = kDomain + list;
    const Key k{lib()->newPrivate(kEd25519, nullptr, seed, 32)};
    const Ctx c;
    size_t n = sizeof sig;
    if (!k.k || !c.c || lib()->signInit(c.c, nullptr, nullptr, nullptr, k.k) != 1 || lib()->sign(c.c, sig, &n, u(msg), msg.size()) != 1 || n != 64)
        return err = "can't sign", std::string();
    return kMagic + ("key " + key) + "\nsig " + hex(sig, 64) + "\n" + list;
}

bool parse(const std::string &text, Signed &out, std::string &err) {
    out = {};
    if (!lib()) return err = std::string("its signature can't be checked: ") + kNoLib, false;
    const size_t m = std::strlen(kMagic);
    const char *bad = "its signature can't be read";
    // magic | "key " 64 "\n" | "sig " 128 "\n" | the list
    const size_t at = m + 4 + 64 + 1 + 4 + 128 + 1;
    if (text.size() < at || text.compare(0, m, kMagic) != 0 || text.compare(m, 4, "key ") != 0 || text[m + 68] != '\n' ||
        text.compare(m + 69, 4, "sig ") != 0 || text[at - 1] != '\n')
        return err = bad, false;
    const std::string key = text.substr(m + 4, 64), list = text.substr(at);
    unsigned char pub[32], sig[64];
    if (!unhex(key, pub, 32) || !unhex(text.substr(m + 73, 128), sig, 64)) return err = bad, false;
    const std::string msg = kDomain + list;
    const Key k{lib()->newPublic(kEd25519, nullptr, pub, 32)};
    const Ctx c;
    if (!k.k || !c.c || lib()->verifyInit(c.c, nullptr, nullptr, nullptr, k.k) != 1 || lib()->verify(c.c, sig, 64, u(msg), msg.size()) != 1)
        return err = "its signature is wrong", false;
    std::set<std::string> names;
    for (size_t p = 0; p < list.size();) {
        const size_t e = list.find('\n', p);
        if (e == std::string::npos) return err = bad, false;
        const std::string l = list.substr(p, e - p);
        p = e + 1;
        const size_t sp = l.size() > 70 ? l.find(' ', 70) : std::string::npos;
        if (l.compare(0, 5, "file ") != 0 || sp == std::string::npos || l[69] != ' ' || sp == 70 || sp > 85) return err = bad, false;
        File f;
        f.sha256 = l.substr(5, 64);
        for (size_t i = 70; i < sp; ++i) {
            if (l[i] < '0' || l[i] > '9') return err = bad, false;
            f.size = f.size * 10 + uint64_t(l[i] - '0');
        }
        f.name = l.substr(sp + 1);
        if (!names.insert(f.name).second) return err = bad, false;
        out.files.push_back(std::move(f));
    }
    out.key = key;
    return true;
}

std::string fingerprint(const std::string &key) {
    std::string o;
    for (size_t i = 0; i < 16 && i < key.size(); ++i) o += (i && i % 4 == 0 ? " " : "") + std::string(1, key[i]);
    return o;
}

std::string keyPath() {
    const std::string c = account::configHome();
    return c.empty() ? std::string() : c + "/stillwater/signing.key";
}

std::string readKey(const std::string &path, std::string &why) {
    why.clear();
    struct stat st{};
    if (path.empty() || (::stat(path.c_str(), &st) != 0 && errno == ENOENT)) return {};
    std::string text;
    if (!readFile(path, text, 4096)) return why = "can't read " + path, std::string();
    const size_t m = std::strlen(kKeyMagic);
    const std::string s = text.compare(0, m, kKeyMagic) == 0 ? text.substr(m, 64) : std::string();
    if (publicOf(s).empty()) return why = path + " isn't a signing key", std::string();
    if (st.st_mode & 077) return why = path + " can be read by others: chmod 600 it", std::string();
    return s;
}

}  // namespace stillwater::plugins::signature
