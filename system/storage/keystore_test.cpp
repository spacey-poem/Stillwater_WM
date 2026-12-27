// keystore: wrap, unwrap, a wrong password, another uid, a re-wrap, the image keys (no root needed).
#include "keystore.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace stillwater::storage;

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

int main() {
    Master m{}, back{};
    CHECK(randomMaster(m));
    std::string why;
    const auto t0 = std::chrono::steady_clock::now();
    const std::string f = wrap(m, 1001, "correct horse", why);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(!f.empty());
    CHECK(f.size() == 94);
    CHECK(unwrap(f, 1001, "correct horse", back, why) && back == m);
    CHECK(!unwrap(f, 1001, "wrong", back, why) && why == "wrong password");
    CHECK(!unwrap(f, 1002, "correct horse", back, why));        // another account
    std::string bad = f;
    bad[8] ^= 1;                                                 // the cost, tampered
    CHECK(!unwrap(bad, 1001, "correct horse", back, why));
    CHECK(!unwrap(f.substr(0, 50), 1001, "correct horse", back, why));
    const std::string f2 = wrap(m, 1001, "new password", why);   // a new password, the same master key
    CHECK(unwrap(f2, 1001, "new password", back, why) && back == m);
    CHECK(!unwrap(f2, 1001, "correct horse", back, why));
    const std::string k1 = imageKeyHex(m, "dev.stillwater.music"), k2 = imageKeyHex(m, "dev.stillwater.files");
    CHECK(k1.size() == 128 && k1 != k2 && k1 == imageKeyHex(m, "dev.stillwater.music"));
    Master kvConn{}, kvConf{}, kvOther{}, kvAgain{};
    CHECK(!kvKey(m, "other", "dev.stillwater.music", kvConn));
    CHECK(kvKey(m, "connected", "dev.stillwater.music", kvConn));
    CHECK(kvKey(m, "connected", "dev.stillwater.music", kvAgain) && kvConn == kvAgain);
    CHECK(kvKey(m, "confined", "dev.stillwater.music", kvConf) && kvConf != kvConn);
    CHECK(kvKey(m, "connected", "dev.stillwater.files", kvOther) && kvOther != kvConn);
    std::printf("keystore_test: ok (wrap %lld ms)\n", static_cast<long long>(ms));
}
