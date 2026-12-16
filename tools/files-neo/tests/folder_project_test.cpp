// folder_project.cpp on made-up folders: the build files' commands, and a real git repository
// (status, branch, upstream ahead/behind, a rename, untracked, the last commit), and one whose
// own config would have git start a program (not asked, said why).
#include "folder_project.hpp"
#include "spawn.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
namespace pj = files::project;

static int failures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

static void put(const std::string &path, const std::string &text) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path) << text;
}

static bool hasCommand(const pj::Info &i, const std::string &label) {
    for (const auto &c : i.commands) if (c.label == label) return true;
    return false;
}

static bool hasKind(const pj::Info &i, const std::string &k) {
    for (const auto &x : i.kinds) if (x == k) return true;
    return false;
}

static int sh(const std::string &dir, const std::string &cmd) {
    return files::runWait({"/bin/sh", "-c", "cd '" + dir + "' && " + cmd + " >/dev/null 2>&1"});
}

int main() {
    char tmpl[] = "/tmp/folder-project-test-XXXXXX";
    const std::string root = mkdtemp(tmpl);
    ::setenv("HOME", root.c_str(), 1);  // git's own settings: none of the person's
    ::setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    ::setenv("GIT_AUTHOR_NAME", "Test", 1);
    ::setenv("GIT_AUTHOR_EMAIL", "t@example.invalid", 1);
    ::setenv("GIT_COMMITTER_NAME", "Test", 1);
    ::setenv("GIT_COMMITTER_EMAIL", "t@example.invalid", 1);
    const pj::Runner run = [](const std::vector<std::string> &argv, std::string *out) { return files::runWait(argv, out); };

    // Build files, no repository
    {
        const std::string d = root + "/app";
        put(d + "/CMakeLists.txt", "project(x)\n");
        put(d + "/Cargo.toml", "[package]\n");
        put(d + "/package.json", R"({"name":"x","scripts":{"dev":"vite","build":"vite build","lint:fix":"eslint --fix ."},"deps":{"a":"1"}})");
        put(d + "/yarn.lock", "");
        put(d + "/Makefile", "CC := gcc\nall: x\n\ttrue\ntest: all\n\ttrue\n%.o: %.c\n\ttrue\n.PHONY: all\n");
        put(d + "/build.sh", "#!/bin/sh\n");
        fs::permissions(d + "/build.sh", fs::perms::owner_exec, fs::perm_options::add);
        put(d + "/install.sh", "#!/bin/sh\n");  // not executable: not offered
        const pj::Info i = pj::read(d, run);
        CHECK(i.isProject());
        CHECK(!i.git.repo);
        CHECK(hasKind(i, "CMake") && hasKind(i, "Cargo") && hasKind(i, "npm"));
        CHECK(!hasKind(i, "Make"));  // a CMake project's Makefile isn't a kind of its own
        CHECK(!i.commands.empty() && i.commands[0].label == "./build.sh");
        CHECK(!hasCommand(i, "./install.sh"));
        CHECK(hasCommand(i, "cmake -S . -B build && cmake --build build"));
        CHECK(hasCommand(i, "cargo build"));
        CHECK(hasCommand(i, "yarn install"));
        CHECK(hasCommand(i, "yarn run dev") && hasCommand(i, "yarn run build") && hasCommand(i, "yarn run lint:fix"));
        CHECK(i.commands.size() <= 10);
    }
    // Nothing to build: not a project
    {
        put(root + "/notes/a.md", "x");
        CHECK(!pj::read(root + "/notes", run).isProject());
    }
    // A repository
    const std::string r = root + "/repo";
    const std::string up = root + "/upstream.git";
    {
        fs::create_directories(r);
        CHECK(sh(r, "git init -q -b main") == 0);
        put(r + "/a.txt", "one\n");
        put(r + "/old.txt", "moving\n");
        put(r + "/src/b.c", "int b;\n");
        CHECK(sh(r, "git add -A && git commit -q -m 'First commit'") == 0);
        CHECK(sh(root, "git clone -q --bare repo upstream.git") == 0);
        CHECK(sh(r, "git remote add origin ../upstream.git && git fetch -q origin && git branch -q -u origin/main") == 0);
        put(r + "/a.txt", "two\n");                       // modified, unstaged
        CHECK(sh(r, "git mv old.txt new.txt") == 0);       // renamed, staged
        put(r + "/fresh.txt", "new\n");                    // untracked
        put(r + "/src/b.c", "int b2;\n");
        CHECK(sh(r, "git commit -q -m 'Ahead by one' src/b.c") == 0);
    }
    {
        const pj::Info i = pj::read(r + "/src", run);  // a folder inside it
        CHECK(i.git.repo && i.git.trusted && !i.git.error);
        CHECK(i.git.top == r);
        CHECK(hasKind(i, "Git repository"));
        CHECK(i.git.branch == "main");
        CHECK(i.git.upstream == "origin/main");
        CHECK(i.git.ahead == 1 && i.git.behind == 0);
        CHECK(i.git.changed == 3 && i.git.untracked == 1);
        bool m = false, rn = false, un = false;
        for (const auto &c : i.git.changes) {
            if (c.code == "M" && c.path == "a.txt" && !c.staged) m = true;
            if (c.code == "R" && c.path == "new.txt" && c.staged) rn = true;
            if (c.code == "??" && c.path == "fresh.txt") un = true;
        }
        CHECK(m && rn && un);
        CHECK(i.git.lastSubject == "Ahead by one");
        CHECK(i.git.lastAuthor == "Test");
        CHECK(!i.git.lastWhen.empty() && i.git.lastTime > 0);
        CHECK(hasCommand(i, "git status") && hasCommand(i, "git pull"));
        if (failures) for (const auto &c : i.git.changes) std::fprintf(stderr, "  change %s %s\n", c.code.c_str(), c.path.c_str());
    }
    // Its own config names a program: git isn't asked (and the program never runs)
    {
        const std::string marker = root + "/ran";
        std::ofstream(r + "/.git/config", std::ios::app) << "[core]\n\tfsmonitor = touch " << marker << "\n";
        pj::Info i = pj::read(r, run);
        CHECK(i.git.repo && !i.git.trusted && !i.git.why.empty());
        CHECK(i.git.changed == 0);
        CHECK(i.git.branch == "main");  // read from HEAD, not from git
        CHECK(!fs::exists(marker));
        sh(r, "git config --unset core.fsmonitor");
        std::ofstream(r + "/.git/config", std::ios::app) << "[filter \"x\"]\n\tclean = touch " << marker << "\n";
        i = pj::read(r, run);
        CHECK(!i.git.trusted);
        CHECK(!fs::exists(marker));
        CHECK(pj::untrustedConfig(r + "/.git").find("filter") != std::string::npos);
    }
    fs::remove_all(root);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::printf("folder_project_test: ok\n");
    return failures ? 1 : 0;
}
