// stacks.cpp on a made-up home: the original app's file read, names and addresses, adding,
// removing (the last file takes the stack), undo, renames, and a second window's changes.
#include "stacks.hpp"

#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using files::StackStore;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void write(const std::string &path, const std::string &text) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path) << text;
}

static std::string read(const std::string &path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main() {
    char tmpl[] = "/tmp/stacks-test-XXXXXX";
    const std::string root = mkdtemp(tmpl);
    ::setenv("XDG_RUNTIME_DIR", (root + "/run").c_str(), 1);  // the apps' stacks: none but the test's
    const std::string file = root + "/data/myshell/stacks.json";
    const std::string docs = root + "/Documents";
    fs::create_directories(docs + "/Tax 2026");
    for (const char *n : {"a.pdf", "b.pdf", "c.txt"}) write(docs + "/" + n, "x");

    // The original app's file (QJsonDocument::Indented, keys sorted): read as it is; an empty
    // stack is no stack, a missing slug is made from the name
    write(file, R"({
    "stacks": [
        {
            "created": "2026-01-02T10:00:00",
            "id": "k1",
            "items": [
                { "added": "2026-01-02T10:00:00", "dir": false, "path": ")" + docs + R"(/a.pdf" },
                { "added": "2026-01-02T10:00:00", "dir": true, "path": "/nowhere/Gone" }
            ],
            "name": "Receipts",
            "slug": "receipts",
            "updated": "2026-01-02T10:00:00"
        },
        { "id": "k2", "items": [], "name": "Empty" },
        { "id": "k3", "items": [ { "path": ")" + docs + R"(/c.txt" } ], "name": "Notes & Bits" }
    ],
    "version": 1
})");
    {
        StackStore s(file);
        CHECK(s.stacks().size() == 2);
        const auto *r = s.forUri("stack://receipts");
        CHECK(r && r->id == "k1" && r->items.size() == 2 && r->items[1].dir);
        const auto *n = s.find("k3");
        CHECK(n && n->slug == "notes-bits");
        CHECK(!s.forUri("stack://"));
        CHECK(StackStore::isStackUri("stack://receipts") && !StackStore::isStackUri("/stack://x"));
    }

    fs::remove(file);
    StackStore a(file);
    CHECK(a.stacks().empty());

    // Names: several from one folder take the folder's, one file its own without the extension
    const std::string id = a.create({docs + "/a.pdf", docs + "/b.pdf", docs + "/a.pdf"});
    CHECK(!id.empty());
    const auto *st = a.find(id);
    CHECK(st && st->name == "Documents" && st->slug == "documents" && st->items.size() == 2);
    CHECK(a.suggestName({docs + "/c.txt"}) == "c");
    CHECK(a.suggestName({docs + "/x.pdf", docs + "/y.pdf"}) == "Documents 2");  // taken: numbered
    const std::string id2 = a.create({docs + "/Tax 2026"}, "documents");      // taken (any case): suggested
    CHECK(a.find(id2) && a.find(id2)->name == "Tax 2026" && a.find(id2)->items[0].dir && a.find(id2)->slug == "tax-2026");
    CHECK(a.create({}).empty());

    // Adding: only what's new, at the end
    CHECK(a.newCount(id, {docs + "/a.pdf", docs + "/c.txt"}) == 1);
    CHECK(a.add(id, {docs + "/a.pdf", docs + "/c.txt"}) == 1);
    CHECK(a.add(id, {docs + "/c.txt"}) == 0);
    CHECK(a.find(id)->items.back().path == docs + "/c.txt");

    // Names and addresses
    CHECK(!a.checkName(id, "  ").empty());
    CHECK(!a.checkName(id, "TAX 2026").empty());
    CHECK(!a.checkName(id, std::string(61, 'x')).empty());
    CHECK(a.checkName(id, "Documents").empty());  // its own
    CHECK(a.rename(id, "  Tax  2026 papers ").empty());
    CHECK(a.find(id)->name == "Tax  2026 papers" && a.find(id)->slug == "tax-2026-papers");
    CHECK(a.uriFor(id, "Tax 2026") == "stack://tax-2026-2");  // the other's taken
    CHECK(!a.rename("nope", "x").empty());

    // Removing: a snapshot for Undo; the last file takes the stack
    auto before = a.remove(id, {docs + "/a.pdf"});
    CHECK(before && before->items.size() == 3 && a.find(id)->items.size() == 2);
    CHECK(!a.remove(id, {"/not/in/it"}));
    a.restore(*before);
    CHECK(a.find(id)->items.size() == 3);
    auto whole = a.removeStack(id2);
    CHECK(whole && !a.find(id2) && a.stacks().size() == 1);
    a.restore(*whole);
    CHECK(a.find(id2) && a.find(id2)->slug == "tax-2026");

    // The file is the original's shape, and reads back
    const std::string text = read(file);
    CHECK(text.find("\"version\": 1") != std::string::npos && text.find("\"slug\": \"tax-2026-papers\"") != std::string::npos);
    StackStore b(file);
    CHECK(b.stacks().size() == 2 && b.find(id) && b.find(id)->items.size() == 3);

    // Another window's change is picked up; none, nothing to do
    CHECK(!b.reloadIfChanged());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));  // a new mtime
    a.add(id2, {docs + "/b.pdf"});
    CHECK(b.reloadIfChanged());
    CHECK(b.find(id2)->items.size() == 2);
    CHECK(!b.reloadIfChanged());

    // An app's stacks (stillwater-app's app-stacks/<package>.json): read-only, beside the own ones,
    // found by id and address; a file not named after its package, or a bad id, is left out
    const std::string apps = root + "/run/stillwater/app-stacks";
    const std::string mine = "{\"pid\": " + std::to_string(::getpid());
    write(apps + "/dev.gone.json", R"({"pid": 2147483000, "package": "dev.gone", "stacks": [{"id": "x", "title": "Killed"}]})");
    write(apps + "/dev.example.paint.json", mine + R"(, "version": 1, "package": "dev.example.paint", "app": "paint",
      "name": "Paint", "icon": "brush", "stacks": [
        {"id": "current", "title": "Poster", "accepts": ["image/*"],
         "items": [{"path": "projects/p1/assets/a.png", "name": "Background"}, {"path": "../escape", "name": "x"},
           {"file": "/home/x/clip.mp4", "name": "Clip", "key": "s1", "editable": true, "editing": true, "why": "too long"}]},
        {"id": "Bad/Id", "title": "no", "accepts": [], "items": []}]})");
    write(apps + "/dev.other.json", mine + R"(, "package": "dev.example.paint", "stacks": [{"id": "x", "title": "Spoof"}]})");
    StackStore c(file);
    CHECK(c.appStacks().size() == 1 && c.stacks().size() == 2);
    const auto *ap = c.forUri("stack://dev.example.paint/current");
    CHECK(ap && ap->fromApp() && ap->id == "app:dev.example.paint/current" && ap->name == "Poster");
    CHECK(ap && ap->app == "paint" && ap->appName == "Paint" && ap->appIcon == "brush");
    CHECK(ap && ap->items.size() == 2 && ap->items[0].name == "Background" && ap->items[0].key.empty() && !ap->items[0].editable);
    CHECK(ap && ap->items[1].path == "/home/x/clip.mp4" && ap->items[1].key == "s1" && ap->items[1].editable && ap->items[1].editing && ap->items[1].why == "too long");
    CHECK(ap && ap->takes("image/png") && !ap->takes("text/plain"));
    CHECK(c.find("app:dev.example.paint/current") == ap);
    CHECK(c.add("app:dev.example.paint/current", {docs + "/b.pdf"}) == 0);  // only the app adds to it
    CHECK(!c.reloadIfChanged());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    fs::remove(apps + "/dev.example.paint.json");
    CHECK(c.reloadIfChanged() && c.appStacks().empty());

    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("stacks_test: ok\n");
    return failures ? 1 : 0;
}
