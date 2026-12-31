// keystore: wrap, unwrap, a wrong password, another uid, a re-wrap, the image keys (no root needed).
#include "keystore.hpp"
#include "settings.hpp"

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
    // Sealed settings.
    {
        namespace ss = settings;
        char dir[] = "/tmp/keystore-test-XXXXXX";
        CHECK(::mkdtemp(dir));
        const std::string d = dir;
        const ss::Store a(d, 1001, m);
        std::string t;
        CHECK(a.write("agent", "url=https://a\n").empty() && a.read("agent", t).empty() && t == "url=https://a\n");
        CHECK(a.write("agent", "").empty() && a.read("agent", t).empty() && t.empty());
        CHECK(!a.add("agent-history/1", "zero\n").empty() && a.write("agent-history/1", "one\n").empty() && a.add("agent-history/1", "two\n").empty() && a.read("agent-history/1", t).empty() && t == "one\ntwo\n");
        CHECK(a.list("agent-history/").size() == 1 && a.list("agent-history/")[0].first == "agent-history/1");
        const std::string f1 = d + "/agent-history@1";
        std::string raw;
        { std::ifstream in(f1, std::ios::binary); raw.assign(std::istreambuf_iterator<char>(in), {}); }
        CHECK(raw.find("one") == std::string::npos);
        const auto put = [&](const std::string &to, const std::string &s) { std::ofstream(to, std::ios::binary | std::ios::trunc) << s; };
        put(f1, raw.substr(0, raw.size() - 3));  // cut off
        CHECK(a.read("agent-history/1", t).empty() && t == "one\n" && a.add("agent-history/1", "three\n").empty() && a.read("agent-history/1", t).empty() && t == "one\nthree\n");
        put(f1, raw.substr(raw.size() / 2) + raw.substr(0, raw.size() / 2));  // the lines changed about
        CHECK(!a.read("agent-history/1", t).empty() && t.empty());
        put(d + "/capture", raw);  // another's
        CHECK(!a.read("capture", t).empty());
        put(f1, raw);
        CHECK(a.read("agent-history/1", t).empty() && !ss::Store(d, 1002, m).read("agent-history/1", t).empty());
        CHECK(a.drop("agent-history/1") && !a.has("agent-history/1") && !a.drop("agent-history/1"));
        CHECK(ss::isName("agent-history/1767000000000-12.jsonl") && !ss::isName("../key") && !ss::isName("a/../b") && !ss::isName("a/b/c") && !ss::isName("a@b") && !ss::isName("key\n") && !ss::isName(""));
        CHECK(ss::may("settings", "agent") == (ss::Read | ss::Write) && !ss::may("files", "agent") && !ss::may("settings", "agent-key") && !ss::may("settings", "capture"));
        CHECK(!(ss::may("agent", "agent") & ss::Write) && !ss::may("agent", "agentx"));
        for (const char *n : {"agent", "capture"}) ::unlink((d + "/" + n).c_str());
        CHECK(::rmdir(dir) == 0);
    }
    std::printf("keystore_test: ok (wrap %lld ms)\n", static_cast<long long>(ms));
}
