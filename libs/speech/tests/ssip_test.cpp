#include "speech/config.hpp"
#include "speech/ssip.hpp"

#include <cstdio>

using namespace stillwater::speech;
static int bad = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++bad, std::printf("FAIL %d: %s\n", __LINE__, #x)))

int main() {
    ssip::Answer a;
    std::string in = "249-voice1\ten\r\n249-voice2\tde\r\n249 OK";
    CHECK(!ssip::take(in, a));
    in += "\r\n701-12\r\n701-1\r\n701 BEGIN\r\nnonsense\r\n230 OK\n";
    CHECK(ssip::take(in, a) && a.code == 249 && a.good() && a.lines.size() == 3 && a.lines[1] == "voice2\tde");
    CHECK(ssip::take(in, a) && a.event() && a.lines[0] == "12");
    CHECK(ssip::take(in, a) && a.code == 230 && in.empty());
    CHECK(!ssip::take(in, a));
    // Nothing in a text ends it early or gives a command.
    CHECK(ssip::body("hello") == "hello\r\n.\r\n");
    CHECK(ssip::body("a\n.\nQUIT\r\n") == "a\r\n..\r\nQUIT \r\n.\r\n");
    CHECK(ssip::body(".hidden") == "..hidden\r\n.\r\n");
    CHECK(ssip::body("\x1b[1m\xff\xc3\xa9") == " [1m \xc3\xa9\r\n.\r\n");
    CHECK(ssip::body("one two three", 9) == "one two \r\n.\r\n");
    CHECK(ssip::body("\xc3\xa9\xc3\xa9", 3) == "\xc3\xa9\r\n.\r\n");
    CHECK(ssip::word("a\r\nQUIT\"b") == "aQUITb");

    char dir[] = "/tmp/speech-test-XXXXXX";
    CHECK(::mkdtemp(dir));
    const std::string f = std::string(dir) + "/speech.conf";
    CHECK(load(f) == Config{});
    Config c;
    c.rate = 40, c.voice = "Zoe\nreader=1", c.model = "/m/base.bin", c.language = "de";
    CHECK(save(c, f));
    const Config r = load(f);
    CHECK(r.rate == 40 && r.voice == "Zoereader=1" && !r.reader && r.model == c.model && r.language == "de");
    std::ofstream(f) << "rate=9000\npitch=x\n";
    CHECK(load(f).rate == 100 && load(f).pitch == 0);
    ::unlink(f.c_str()), ::rmdir(dir);
    std::puts(bad ? "FAILED" : "ok");
    return bad ? 1 : 0;
}
