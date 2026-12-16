#pragma once
// Archives (zip, 7z, rar, tar and its compressed kinds, iso, comic books) browsed as folders.
// Ported from the original Files app's Archives (files/archives.cpp), and sharing its places:
//
// Opening one runs myshell-archive (tools/archive, ported from the MyShell repo), which serves it as a
// FUSE folder at $XDG_RUNTIME_DIR/myshell-archive/<id>/<archive's name>, so the browser, the
// viewer, thumbnails, copy/paste and drag and drop need nothing else: an open archive is a
// folder. Zip, 7z and tar take changes; the rest open read-only. The id is the original's
// (SHA-1 of the path), so an archive the original Files has open is open here too.
//
// Passwords: the one that opened an archive is kept in the keyring (libsecret, the shell's
// schema org.myshell.Secret, key "files/archive-passwords": the same list the original
// keeps), by the archive's path; an archive needing one gets that first, then the others
// known, newest first (archives from one place often share one), so a password is typed once.
// They reach myshell-archive on its stdin, never a command line.
//
// An archive no window shows closes after a few minutes (closeIdle).
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace files {

class Archives {
public:
    explicit Archives(std::function<void()> wake);  // wake: any thread
    ~Archives();
    Archives(const Archives &) = delete;

    // ── Paths (no I/O but /proc and a small file) ──
    static bool isArchive(const std::string &path);         // by name
    static bool available();                                 // myshell-archive and 7-Zip are there
    static std::string mountBase();
    static std::string idFor(const std::string &archive);
    static std::string rootOf(const std::string &archive);   // where it opens (open or not)
    static std::string rootFor(const std::string &path);     // the archive folder path is in, or ""
    static std::string sourceFor(const std::string &path);   // the archive file behind it, or ""
    static bool isArchivePath(const std::string &path) { return !rootFor(path).empty(); }
    // "/home/me/photos.zip/2019" for a path in an archive's folder (through nested ones too)
    static std::string displayPath(const std::string &path);
    // "/home/me/photos.zip/2019" -> {archive "/home/me/photos.zip", inner "/2019"}; false if no
    // folder on the way is an archive file
    static bool split(const std::string &path, std::string *archive, std::string *inner);
    // The archive's name without its archive suffix ("photos.tar.gz" -> "photos")
    static std::string stem(const std::string &archive);
    // A folder's entries, as full paths (what Extract copies)
    static std::vector<std::string> entries(const std::string &dir);
    static std::vector<std::string> mountedRoots();
    static bool isOpen(const std::string &archive);
    static bool isReadOnly(const std::string &archive);

    // ── Opening (a thread; the outcome comes from poll()) ──
    struct Result {
        enum Kind { Opened, OpenFailed, CloseFailed, Compressed } kind = Opened;
        std::string archive, root;
        std::string code;      // OpenFailed: "password" (call open again with one), "missing", "open", "mount", "io"
        std::string message;   // ready to show
        bool typed = false;    // a password was given (and was wrong, for "password")
    };
    void open(const std::string &archive, const std::string &password = {});
    void close(const std::string &archive, bool force = false);
    // Every half minute: archives none of shownPaths is in close after kIdleCloseMs; busy (a
    // copy running) keeps them all.
    void closeIdle(const std::vector<std::string> &shownPaths, bool busy);
    bool hasPassword(const std::string &archive);
    // The passwords to try on it (its own first, then the others known, most recent first), for any
    // thread: the keyring may be read the first time (the archive page's reader calls it)
    std::function<std::vector<std::string>()> passwordsFor(const std::string &archive) const;
    // A password that opened it elsewhere (the archive page): kept as Browse keeps one
    void remember(const std::string &archive, const std::string &password);
    void forgetPassword(const std::string &archive);
    // Makes target (a .zip) of paths, all in one folder (7-Zip, a thread)
    void compress(const std::vector<std::string> &paths, const std::string &target);
    std::vector<Result> poll();

    struct Shared;  // with the threads (archives.cpp)

private:
    std::shared_ptr<Shared> sh_;
    std::map<std::string, int64_t> lastUsed_;   // root -> ms (UI thread)
};

}  // namespace files
