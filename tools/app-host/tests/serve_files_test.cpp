// Player::serveFiles: what plays by descriptor, alone and inside an EDL of ours, and that a list of other files never does,
// whatever its name. Needs libmpv and ffmpeg; no window, no sound.
#include "video/player.hpp"

#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace fs = std::filesystem;

static std::map<uint64_t, std::string> files;
static int openIt(uint64_t n) { return files.count(n) ? ::open(files[n].c_str(), O_RDONLY | O_CLOEXEC) : -1; }

int main() {
    char tmpl[] = "/tmp/serve-files-XXXXXX";
    const fs::path dir = ::mkdtemp(tmpl);
    const std::string real = (dir / "real.mp4").string();
    const std::string make = "ffmpeg -nostdin -v error -f lavfi -i testsrc=s=160x90:r=25:d=2 -pix_fmt yuv420p " + real;
    int bad = std::system(make.c_str()) != 0;
    struct Case { std::string name, text; bool plays; };
    const std::string utf8 = "\xef\xbb\xbf";
    std::string utf16 = "\xff\xfe";
    for (char c : "# mpv EDL v0\n" + real + ",0,1\n") utf16 += c, utf16 += '\0';
    std::vector<Case> cases{
        {"a video", "", true},
        {"an EDL", "# mpv EDL v0\n" + real + ",0,1\n", false},
        {"an EDL after a mark", utf8 + "# mpv EDL v0\n" + real + ",0,1\n", false},
        {"an EDL in UTF-16", utf16, false},
        {"a cue sheet", "FILE \"" + real + "\" MP4\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n", false},
        {"a playlist", "#EXTM3U\n" + real + "\n", false},
        {"a .pls", "[playlist]\nFile1=" + real + "\nNumberOfEntries=1\n", false},
        {"a list that begins as a RIFF", "RIFFaaaaWAVE\n# mpv EDL v0\n" + real + ",0,1\n", false},
        {"a short file", "abc", false},
    };
    uint64_t n = 0;
    for (const Case &c : cases) {
        const std::string path = c.text.empty() ? real : (dir / (std::to_string(n) + ".mp4")).string();
        if (!c.text.empty()) std::ofstream(path, std::ios::binary) << c.text;
        files[++n] = path;
        const std::string url = "swfile://" + std::to_string(n);
        for (const std::string &u : {url, "edl://%" + std::to_string(url.size()) + "%" + url + ",0.5,1"}) {
            stillwater::video::Player p;
            if (!p.start({"vo=null", "ao=null", "ordered-chapters=no", "autoload-files=no", "load-unsafe-playlists=yes", "config=no"}) || !p.serveFiles(openIt)) {
                std::fprintf(stderr, "no player: %s\n", p.why().c_str());
                return 1;
            }
            p.load(u, 0, true);
            bool played = false, over = false;
            for (int i = 0; i < 100 && !over; ++i) {
                pollfd f{p.eventFd(), POLLIN, 0};
                ::poll(&f, 1, 100);
                const auto d = p.drain();
                played = d.restarted || p.state().videoW > 0;
                over = played || d.failed;
            }
            if (played != c.plays || !over) ++bad, std::fprintf(stderr, "FAIL %s (%s): %s\n", c.name.c_str(), u.c_str(), played ? "played" : over ? "refused" : "neither");
        }
    }
    fs::remove_all(dir);
    std::printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
