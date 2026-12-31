// FileWatch on a folder of its own: what is told and what isn't.
#include "parts/file_watch.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using stillwater::iface::FileWatch;

static int bad = 0;
static void is(bool got, bool want, const char *what) {
    std::printf("%s %s\n", got == want ? "ok  " : "FAIL", what);
    bad += got != want;
}

int main() {
    char tmpl[] = "/tmp/file-watch-XXXXXX";
    const fs::path top = ::mkdtemp(tmpl);
    const auto put = [&](const fs::path &p, const char *text = "x") { std::ofstream(p) << text; };
    fs::create_directories(top / "conf");
    fs::create_directories(top / "apps");
    put(top / "conf/look.conf");

    FileWatch w;
    const auto look = [&] {
        w.set({{(top / "conf/look.conf").string()}, {(top / "apps").string() + "/", true}, {(top / "later/deep/feed.json").string()}, {(top / "later/pkgs").string(), true}, {""}});
    };
    look();
    is(w.blind(), false, "there is inotify");
    is(w.read(), false, "nothing happened");

    put(top / "conf/look.conf", "y");
    is(w.read(), true, "a wanted file written");
    is(w.read(), false, "said once");
    put(top / "conf/other.conf");
    is(w.read(), false, "another file beside it");
    put(top / "conf/look.conf.new");
    (void)w.read();
    fs::rename(top / "conf/look.conf.new", top / "conf/look.conf");
    is(w.read(), true, "written beside and renamed over");
    fs::remove(top / "conf/look.conf");
    is(w.read(), true, "removed");
    put(top / "conf/look.conf");
    is(w.read(), true, "there again");
    { std::ifstream in(top / "conf/look.conf"); std::string s; in >> s; }
    look();
    is(w.read(), false, "reading it, and asking for the same again");

    put(top / "apps/a.desktop");
    is(w.read(), true, "anything in a folder");
    fs::create_directories(top / "elsewhere");
    is(w.read(), false, "a folder nobody wants");

    fs::create_directories(top / "later");
    is(w.read(), true, "the first folder of a way that wasn't there");
    look();
    put(top / "later/noise");
    is(w.read(), false, "noise in it");
    fs::create_directories(top / "later/deep");
    is(w.read(), true, "the next one");
    look();
    put(top / "later/deep/feed.json");
    is(w.read(), true, "the file at its end");
    fs::create_directories(top / "later/pkgs");
    is(w.read(), true, "a wanted folder made");
    look();
    put(top / "later/pkgs/one");
    is(w.read(), true, "something in it");

    fs::rename(top / "apps", top / "apps.old");
    fs::create_directories(top / "apps");
    is(w.read(), true, "a folder put aside");
    look();
    (void)w.read();
    put(top / "apps.old/b");
    is(w.read(), false, "the old one is let go");
    put(top / "apps/b");
    is(w.read(), true, "the one in its place is watched");
    fs::remove_all(top / "apps");
    is(w.read(), true, "a folder removed");
    look();
    (void)w.read();
    fs::create_directories(top / "apps");
    is(w.read(), true, "and made again");

    w.set({});
    (void)w.read();
    put(top / "conf/look.conf");
    is(w.read(), false, "nothing wanted any more");
    is(w.folders() == 0, true, "and nothing watched");
    fs::remove_all(top);
    std::printf("%s\n", bad ? "FAILED" : "all good");
    return bad != 0;
}
