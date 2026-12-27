#pragma once
// File stacks: named, ordered sets of files handed to an agent by name, stack://<slug> (the
// slug follows the name). Ported from the original Files app's files/stackstore.h, Qt-free.
//
// A stack exists while it holds files: it's made by adding its first files (create()) and goes
// when its last one is removed. Items are plain paths (Drive, vaults and archives are mounts like
// any other folder); an item whose file can't be found is shown as missing, never dropped: a
// Drive offline or an archive closed would otherwise empty the stack.
//
// Kept in $XDG_DATA_HOME/myshell/stacks.json, the file the original app and the agents read:
//
//   { "version": 1, "stacks": [ { "id", "name", "slug", "created", "updated",
//       "items": [ { "path", "added", "dir" } ] } ] }
//
// Each window is its own process: a change another one saved is picked up by reloadIfChanged()
// (the file's mtime and size), which the window calls on its 2 s tick.
//
// In the window a stack is a location of its own, its address (stack://<slug>): the folder view
// shows its files with the stack's toolbar above them (App::drawStackBar), and the status bar's
// stacks button is the menu of all stacks.
//
// Apps' stacks (sdk/wit/stacks.wit): an app run by stillwater-app publishes stacks of its own
// files to $XDG_RUNTIME_DIR/stillwater/app-stacks/<package>.json (tools/app-host/stacks.cpp).
// They come in here read-only beside the person's own (fromApp()): id "app:<package>/<stack>",
// address stack://<package>/<stack>, each item a path in the app's storage (FsModel opens it
// through appstorage) or a file elsewhere the app was given. Files only offers files to them
// (App::offerToAppStack); the app answers. An editable item can be edited in another app, a copy
// of it (App::editStackItem). They go with the app: its file names its process.
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace files {

class StackStore {
public:
    struct Item {
        std::string path, added;  // added: ISO 8601, local time. An app's: path in its storage
        bool dir = false;
        std::string name;         // an app's: what to show ("" the file's own name)
        std::string key;          // an app's: its name for it, for editing it elsewhere
        bool editable = false, editing = false;  // editing: it's out, this app keeps it read-only
        std::string why;          // editing: the app's reason for turning the changed one down
    };
    struct Stack {
        std::string id, name, slug, created, updated;
        std::vector<Item> items;
        std::string uri() const { return "stack://" + slug; }
        // An app's (read-only): its package, app (stillwater-app <package> <app>), the app's
        // name and icon, and what it takes when offered (MIME types or patterns; none: nothing)
        std::string pkg, app, appName, appIcon;
        std::vector<std::string> accepts;
        bool fromApp() const { return !pkg.empty(); }
        bool takes(const std::string &mime) const;
    };
    static constexpr size_t kMaxName = 60;  // characters

    explicit StackStore(std::string file = defaultFile(), std::string appDir = defaultAppDir());
    static std::string defaultFile();
    static std::string defaultAppDir();  // the apps' stacks ("" without XDG_RUNTIME_DIR)

    // stack://<slug>; "stack://" alone is no stack
    static bool isStackUri(const std::string &path) { return path.rfind("stack://", 0) == 0; }
    static std::string slugOf(const std::string &uri) { return isStackUri(uri) ? uri.substr(8) : std::string(); }

    // The file changed since it was last read or written here: read again. true when it was.
    bool reloadIfChanged();

    const std::vector<Stack> &stacks() const { return stacks_; }        // the person's own
    const std::vector<Stack> &appStacks() const { return appStacks_; }  // the apps' (read-only)
    const Stack *find(const std::string &id) const;
    const Stack *forUri(const std::string &uri) const;  // by its address

    // A stack of paths named name (a free name from them when empty or taken); its id, "" when
    // there was nothing to add
    std::string create(const std::vector<std::string> &paths, const std::string &name = {});
    // Adds the paths it doesn't have yet, at the end; how many were added
    int add(const std::string &id, const std::vector<std::string> &paths);
    // Removes paths; the last one gone removes the stack. The stack as it was (for restore(),
    // an Undo), nothing when nothing changed.
    std::optional<Stack> remove(const std::string &id, const std::vector<std::string> &paths);
    std::optional<Stack> removeStack(const std::string &id);
    void restore(const Stack &snapshot);
    // "" if fine, else why not
    std::string checkName(const std::string &id, const std::string &name) const;
    std::string rename(const std::string &id, const std::string &name);
    // The address a stack (id) would have under name
    std::string uriFor(const std::string &id, const std::string &name) const { return "stack://" + uniqueSlug(name, id); }
    std::string suggestName(const std::vector<std::string> &paths) const;
    // How many of paths the stack doesn't have yet (all of them when there's no such stack)
    int newCount(const std::string &id, const std::vector<std::string> &paths) const;

    // Writing failed the last time (a full disk, a read-only home): why, "" when it didn't
    const std::string &lastError() const { return lastError_; }

private:
    void load();
    void save();
    void touched(Stack &s);
    void stamp();  // the file's mtime and size, as now
    void loadApps();
    int64_t appStamp() const;  // the apps' folder and files, as one number
    std::string uniqueSlug(const std::string &name, const std::string &exceptId) const;
    Stack *findMutable(const std::string &id);

    std::string file_;
    std::vector<Stack> stacks_;
    int64_t mtimeNs_ = -1, size_ = -1;
    std::string appDir_;
    std::vector<Stack> appStacks_;
    int64_t appStamp_ = -1;
    std::map<std::string, int64_t> appPids_;  // per file, the process it's of
    std::string lastError_;
};

}  // namespace files
