#include "services/clipboard_history.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

using namespace stillwater::svc;

namespace {

int failures = 0;

void expectEq(const std::string &got, const std::string &want, const char *what) {
    if (got == want) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s\n--- got ---\n%s\n--- want ---\n%s\n", what, got.c_str(), want.c_str());
}

void expect(bool ok, const char *what) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s\n", what);
}

std::string png(int w, int h) {
    std::string d = "\x89PNG\r\n\x1a\n";
    d += std::string("\0\0\0\x0dIHDR", 8);
    for (int v : {w, h})
        for (int s = 24; s >= 0; s -= 8) d += char((v >> s) & 0xff);
    d += std::string(64, 'x');
    return d;
}

}  // namespace

int main() {
    // The fingerprint is ClipboardHistoryModel's: SHA-1 of "text\0hello".
    expectEq(clip::fingerprint("text", "hello"), "91f75e2df0eed5e1032e71b8b7d7c338f7c0b023", "fingerprint");

    // ---- HTML -> Markdown
    expectEq(clip::htmlToMarkdown("<meta charset='utf-8'><b>Bold</b> and <i>it</i>"), "**Bold** and *it*", "inline");
    expectEq(clip::htmlToMarkdown("<p>One</p><p>Two &amp; three</p>"), "One\n\nTwo & three", "paragraphs");
    expectEq(clip::htmlToMarkdown("<h2>Title</h2><p>Body</p>"), "## Title\n\nBody", "heading");
    expectEq(clip::htmlToMarkdown("<a href=\"https://x.org/a\">the site</a>"), "[the site](https://x.org/a)", "link");
    expectEq(clip::htmlToMarkdown("<a href=\"https://x.org\">https://x.org</a>"), "https://x.org", "bare link");
    expectEq(clip::htmlToMarkdown("<ul><li>a</li><li>b<ul><li>c</li></ul></li></ul>"), "- a\n- b\n  - c", "lists");
    expectEq(clip::htmlToMarkdown("<ol start=3><li>x</li><li>y</li></ol>"), "3. x\n4. y", "ordered");
    expectEq(clip::htmlToMarkdown("<pre><code>int  x;\n  y();</code></pre>"), "```\nint  x;\n  y();\n```", "pre");
    expectEq(clip::htmlToMarkdown("use <code>ls -l</code> now"), "use `ls -l` now", "code");
    expectEq(clip::htmlToMarkdown("<blockquote>quoted</blockquote>after"), "> quoted\n\nafter", "quote");
    expectEq(clip::htmlToMarkdown("<table><tr><th>A</th><th>B</th></tr><tr><td>1</td><td>2</td></tr></table>"),
             "| A | B |\n| --- | --- |\n| 1 | 2 |", "table");
    expectEq(clip::htmlToMarkdown("<style>p{}</style><script>x()</script>Hi<!-- c -->!"), "Hi!", "skipped");
    expectEq(clip::htmlToMarkdown("<img alt=\"cat\" src=\"https://x/c.png\">"), "![cat](https://x/c.png)", "img");
    expectEq(clip::htmlToMarkdown("<img alt=\"cat\" src=\"data:image/png;base64,AAAA\">"), "cat", "data img");
    expectEq(clip::htmlToMarkdown("a<br>b"), "a\nb", "br");
    expectEq(clip::htmlToMarkdown("<b>Hello </b>world"), "**Hello** world", "bold trailing space");
    expectEq(clip::htmlToMarkdown("&#169; &#x2014; &bogus;"), "© — &bogus;", "entities");

    // ---- kinds
    expect(clip::isLink("https://example.org/a?b=c"), "link");
    expect(!clip::isLink("see https://example.org"), "not a link");
    expect(clip::isEmail("someone@example.org"), "email");
    expect(clip::isEmail("mailto:someone@example.org?subject=x"), "mailto");
    expect(!clip::isEmail("a@b"), "not an email");
    expect(clip::safeMime("text/plain;charset=utf-8") && !clip::safeMime("text/plain'; rm -rf ~"), "safe mime");

    // ---- plans
    {
        auto p = clip::plan({"text/html", "text/plain;charset=utf-8", "text/plain"});
        expect(!p.skip && p.reads.size() == 2 && p.reads[0].mime == "text/html" && p.reads[1].mime == "text/plain;charset=utf-8", "plan html");
        p = clip::plan({"image/png", "text/html"});
        expect(p.reads.size() == 1 && p.reads[0].image && p.reads[0].mime == "image/png", "plan image");
        p = clip::plan({"text/plain", "x-kde-passwordManagerHint"});
        expect(p.skip, "plan secret");
        p = clip::plan({"application/x-private"});
        expect(p.skip, "plan nothing");
        p = clip::plan({"text/uri-list", "application/x-stillwater-source"});
        expect(p.reads.size() == 2 && p.reads[0].mime == "application/x-stillwater-source", "plan files + marker");
    }

    // ---- build
    {
        auto e = clip::build({{"text/html", "<p>Hi <b>there</b></p>", "", false}, {"text/plain", "Hi there", "", false}}, "firefox");
        expectEq(e.kind, "text", "build html kind");
        expectEq(e.text, "Hi **there**", "build html text");
        expect(e.rich() && e.appId == "firefox", "build html keeps html and source");

        // Spans only: the plain text (and its indentation) wins.
        e = clip::build({{"text/html", "<div><span>if (x)</span></div><div><span>&nbsp;&nbsp;y();</span></div>", "", false},
                         {"text/plain", "if (x)\n    y();", "", false}},
                        "code");
        expectEq(e.text, "if (x)\n    y();", "build code keeps plain");
        expect(!e.rich(), "structureless html dropped");

        e = clip::build({{"application/x-stillwater-source", "stillwater.screenshot", "", false}, {"image/png", png(640, 480), "", false}}, "");
        expectEq(e.kind, "image", "build image");
        expectEq(e.text, "640 × 480", "build image size");
        expectEq(e.appId, "stillwater.screenshot", "build marker");

        e = clip::build({{"text/uri-list", "file:///a/b.txt\r\nfile:///c%20d\r\n", "", false}}, "files");
        expect(e.kind == "files" && e.urls.size() == 2, "build files");

        e = clip::build({{"text/plain", "   \n", "", false}}, "x");
        expect(e.kind.empty(), "build blank");
    }

    // ---- the store
    {
        const std::string tmp = "/tmp/sw_clip_test_" + std::to_string(getpid());
        setenv("XDG_DATA_HOME", tmp.c_str(), 1);
        std::filesystem::remove_all(tmp);

        clip::History h;
        auto big = clip::build({{"text/plain", std::string(20000, 'a') + "\xff", "", false}}, "app");
        expect(clip::insert(h, big), "insert big");
        expect(!h.entries[0].textFile.empty() && h.entries[0].text.size() <= clip::kPreviewBytes, "big text spilled");
        expect(clip::fullText(h.entries[0]).size() > 20000, "full text back");

        auto img = clip::build({{"image/png", png(10, 20), "", false}}, "shot");
        expect(clip::insert(h, img), "insert image");
        expect(std::filesystem::exists(h.entries[0].imageFile), "image written");

        auto again = clip::build({{"text/plain", std::string(20000, 'a') + "\xff", "", false}}, "other");
        clip::insert(h, again);
        expect(h.entries.size() == 2 && h.entries[0].appId == "other" && h.active == h.entries[0].hash, "dedup brings forward");

        expect(clip::save(h), "save");
        clip::History back = clip::load();
        expect(back.entries.size() == 2 && back.active == h.active, "load");
        expect(clip::fullText(back.entries[0]).size() > 20000, "load full text");

        const std::string imgFile = back.entries[1].imageFile;
        clip::erase(back, 1);
        expect(!std::filesystem::exists(imgFile), "erase removes file");

        for (int i = 0; i < 5; ++i) clip::insert(back, clip::build({{"text/plain", "n" + std::to_string(i), "", false}}, ""), 3);
        expect(back.entries.size() == 3, "trim");

        // A history over the limit (an older file) is cut to kMaxEntries on the next write.
        clip::History many;
        for (size_t i = 0; i < clip::kMaxEntries + 20; ++i)
            clip::insert(many, clip::build({{"text/plain", "e" + std::to_string(i), "", false}}, ""), SIZE_MAX);
        expect(many.entries.size() == clip::kMaxEntries + 20, "unbounded insert");
        clip::save(many);
        expect(clip::load().entries.size() == clip::kMaxEntries, "save drops the oldest");
        expect(clip::load().entries.front().text == "e" + std::to_string(clip::kMaxEntries + 19), "newest kept");

        std::filesystem::remove_all(tmp);
    }

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
