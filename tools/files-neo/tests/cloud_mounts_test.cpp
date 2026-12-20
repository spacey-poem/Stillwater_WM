// cloud_mounts.cpp and oauth_listener.cpp against a hostile plugin's arguments and a hostile client.
#include "plugins/cloud_mounts.hpp"
#include "plugins/oauth_listener.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace files::cloud;
namespace fs = std::filesystem;
static int failed = 0;
#define CHECK(x) ((x) ? void() : (++failed, (void)std::printf("FAILED %s:%d %s\n", __FILE__, __LINE__, #x)))

static void put(const fs::path &p, const std::string &s) { std::ofstream(p) << s; }

static int dial(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(port), a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 ? fd : (::close(fd), -1);
}
static std::string ask(uint16_t port, const std::string &req) {
    const int fd = dial(port);
    if (fd < 0) return "refused";
    (void)!::write(fd, req.data(), req.size());
    std::string r;
    char b[512];
    for (ssize_t n; (n = ::read(fd, b, sizeof b)) > 0;) r.append(b, size_t(n));
    ::close(fd);
    return r;
}
static OAuthListener::State wait(OAuthListener &l, std::string &text, int ms) {
    for (int i = 0;; i += 10) {
        const auto s = l.poll(text);
        if (s != OAuthListener::State::Waiting || i >= ms) return s;
        ::usleep(10000);
    }
}

int main() {
    CHECK(validAccountId("gdrive-someone-example.com") && validAccountId("gdrive-a_b.c"));
    for (const char *bad : {"", "gdrive-", "accounts", "client_secret", "../x", "gdrive-../x", "gdrive-a/b", "gdrive-a b", "gdrive-a\n", "gdrive-\xc3\xa9"})
        CHECK(!validAccountId(bad));
    CHECK(!validAccountId(std::string("gdrive-a\0b", 10)) && !validAccountId("gdrive-" + std::string(300, 'a')));

    const std::string base = "/run/user/1/myshell-drive";
    CHECK(validMountpoint(base, base + "/someone@example.com"));
    for (const std::string &bad : {base, base + "/", base + "/..", base + "/.", base + "/../x", base + "/a/b", base + "x/a", base + "/a b",
                                   base + "/a\tb", std::string("/home/x"), std::string()})
        CHECK(!validMountpoint(base, bad));
    CHECK(!validMountpoint("", "/x"));

    std::string why;
    CHECK(validToken(R"({"token_uri":"https://oauth2.googleapis.com/token","refresh_token":"r"})", why) && validToken("{}", why));
    for (const char *bad : {"", "[]", "nonsense", R"({"token_uri":"https://evil.example/token"})", R"({"token_uri":"https://oauth2.googleapis.com/token@evil.example"})",
                            R"({"token_uri":""})", R"({"token_uri":5})", R"({"token_uri":"http://oauth2.googleapis.com/token"})"})
        CHECK(!validToken(bad, why));

    char tmpl[] = "/tmp/cloud-mounts-XXXXXX";
    const fs::path t = ::mkdtemp(tmpl);
    {  // claims: one owner per account and per mount point, kept on disk
        const std::string root = (t / "data").string();
        Claims a(root, "dev.a"), b(root, "dev.b");
        CHECK(a.add({"gdrive-1", "/m/1"}, why) && a.add({"gdrive-1", "/m/1"}, why) && a.all().size() == 1);
        CHECK(!b.add({"gdrive-1", "/m/2"}, why) && !b.add({"gdrive-2", "/m/1"}, why) && b.all().empty());
        CHECK(b.add({"gdrive-2", "/m/2"}, why) && b.owns("/m/2") && !a.owns("/m/2") && !b.account("gdrive-1"));
        CHECK(Claims(root, "dev.a").owns("/m/1"));
        a.remove("gdrive-1");
        CHECK(a.all().empty() && b.add({"gdrive-1", "/m/1"}, why));
    }
    {  // reading: under the mount only
        const fs::path m = t / "mount";
        fs::create_directories(m / "sub");
        put(t / "secret", "secret"), put(m / "sub/doc", "0123456789");
        fs::create_symlink("../secret", m / "up"), fs::create_symlink(t / "secret", m / "abs"), fs::create_symlink("sub/doc", m / "in");
        ::mkfifo((m / "pipe").c_str(), 0600);
        std::string out;
        CHECK(readBeneath(m, (m / "sub/doc").string(), 100, out) && out == "0123456789");
        CHECK(readBeneath(m, (m / "sub/doc").string(), 4, out) && out == "0123");
        CHECK(readBeneath(m, (m / "in").string(), 100, out));
        for (const std::string &bad : {(t / "secret").string(), m.string() + "/../secret", (m / "up").string(), (m / "abs").string(), (m / "pipe").string(),
                                       (m / "sub").string(), m.string(), m.string() + "/", m.string() + "x/y"})
            CHECK(!readBeneath(m, bad, 100, out) && out.empty());
    }
    {  // a private file, over a link: the link is replaced, not followed
        const fs::path p = t / "token";
        fs::create_symlink(t / "secret", p);
        CHECK(writePrivate(p, "new"));
        struct stat st{};
        CHECK(::lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
        std::string s;
        std::getline(std::ifstream(t / "secret"), s);
        CHECK(s == "secret");
    }
    {  // the sign-in's listener
        using S = OAuthListener::State;
        OAuthListener l;
        std::string text;
        CHECK(l.poll(text) == S::Idle);
        std::atomic<int> woken{0};
        uint16_t port = l.start([&] { ++woken; }, why, {.clientMs = 200, .totalMs = 5000});
        CHECK(port && l.poll(text) == S::Waiting);
        CHECK(ask(port, "GET /favicon.ico HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0 && l.poll(text) == S::Waiting);
        CHECK(ask(port, "POST /callback?code=1 HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0 && l.poll(text) == S::Waiting);
        const int silent = dial(port);  // says nothing: dropped, the real answer still comes through
        CHECK(ask(port, "GET /callback?code=4%2Fx&state=s HTTP/1.1\r\nHost: x\r\n\r\n").rfind("HTTP/1.1 200", 0) == 0);
        CHECK(wait(l, text, 1000) == S::Done && text == "code=4%2Fx&state=s" && l.poll(text) == S::Idle);
        l.stop();
        CHECK(woken == 1);
        ::close(silent);

        port = l.start({}, why, {.clientMs = 60000, .totalMs = 60000});  // stop() while a silent client holds it
        const int hold = dial(port);
        ::usleep(50000);
        const auto t0 = std::chrono::steady_clock::now();
        l.stop();
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500) && dial(port) < 0);
        ::close(hold);

        CHECK(l.start({}, why, {.clientMs = 50, .totalMs = 100}) && wait(l, text, 2000) == S::Failed && !text.empty());
    }
    fs::remove_all(t);
    if (!failed) std::puts("cloud_mounts_test: ok");
    return failed != 0;
}
