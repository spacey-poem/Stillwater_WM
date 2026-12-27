// What "Record requests" shows of an address (net::shownUrl): never a key, a token or a password.
#include "net/client.hpp"

#include <cstdio>

int main() {
    const struct {
        const char *url, *shown;
    } cases[] = {
        {"https://a.test/", "https://a.test/"},
        {"https://a.test", "https://a.test"},
        {"https://a.test?q=1", "https://a.test?q=1"},
        {"https://a.test/3/movie/603?language=en-US&page=2", "https://a.test/3/movie/603?language=en-US&page=2"},
        {"https://a.test/x?api_key=abc&q=cat", "https://a.test/x?api_key=***&q=cat"},
        {"https://a.test/x?AccessToken=a;b=2", "https://a.test/x?AccessToken=***;b=2"},
        {"https://a.test/x?v=0123456789abcdef01234567", "https://a.test/x?v=***"},
        {"https://a.test/x?0123456789abcdef01234567", "https://a.test/x?***"},
        {"https://me:pw@a.test:8443/x#part", "https://***@a.test:8443/x"},
        {"https://a.test/x@y/z", "https://a.test/x@y/z"},
        {"https://calendar.test/ical/me%40a.test/private-0a1b2c/basic.ics", "https://calendar.test/ical/me%40a.test/***/basic.ics"},
        {"https://a.test/hook/0123456789abcdef0123456789abcdef/go", "https://a.test/hook/***/go"},
        {"https://a.test/a-long-title-of-words-without-any-number/", "https://a.test/a-long-title-of-words-without-any-number/"},
        {"", ""},
    };
    int bad = 0;
    for (const auto &c : cases)
        if (const std::string got = stillwater::net::shownUrl(c.url); got != c.shown) ++bad, std::printf("FAIL %s -> %s (want %s)\n", c.url, got.c_str(), c.shown);
    std::puts(bad ? "failed" : "ok");
    return bad != 0;
}
