// Stillwater package images (libs/plugins/plugins/image.hpp, docs/plugins.md "Package images"):
// "Name.swapp" (an application), "Name.swplugin" (a plugin), and "Name.swlang" (a language pack),
// kept for this person in ~/Applications, ~/Plugins and ~/Languages.
//
//   open an image elsewhere      the system's installer (stillwater-app --install: what it asks for,
//                                then installed, on, with its storage), or an update at once (a newer
//                                version of one installed), or Replace? (an older one)
//   open an installed one        its app starts when it is on, else its page in Settings
//   the menu                     Install / Open / Uninstall… (to the trash: Undo brings it back)
#include "app.hpp"
#include "spawn.hpp"

#include "plugins/image.hpp"
#include "plugins/lang_config.hpp"
#include "plugins/package.hpp"
#include "util/appimage.hpp"
#include "util/i18n.hpp"

#include <filesystem>
#include <sys/stat.h>

namespace files {

namespace img = stillwater::plugins::image;
namespace plugins = stillwater::plugins;

namespace {

bool readImage(const std::string &path, plugins::Manifest &m, std::string &err) {
    img::Index idx;
    std::string text;
    return img::readIndex(path, idx, err) && img::readMember(path, idx, "manifest.json", text, 256 * 1024, err) &&
           plugins::parseManifest(text, m, err);
}

bool inItsFolder(const std::string &path) {
    std::error_code ec;
    const std::string folder = img::folderFor(img::kindOf(path));
    return !folder.empty() && std::filesystem::weakly_canonical(path, ec).parent_path() == std::filesystem::weakly_canonical(folder, ec);
}

}  // namespace

bool App::isSwPackage(const std::string &path) { return img::kindOf(path) != img::Kind::None; }
bool App::isInstalledSwPackage(const std::string &path) { return isSwPackage(path) && inItsFolder(path); }

void App::openSwPackage(const std::string &path, bool opened) {
    plugins::Manifest m;
    std::string err;
    const std::string file = std::filesystem::path(path).filename().string();
    if (!readImage(path, m, err)) {
        showErrorDialog("“" + file + "” can’t be opened", err);
        return;
    }
    const std::string label = "“" + (m.name.empty() ? m.id : m.name) + "”";
    plugins::syncGlobalUiLanguage();
    if (inItsFolder(path)) {
        if (opened) startSwPackage(m.id);
        else toastInfo(label + " " + stillwater::i18n::tr("installer.installed", "is installed"));
        return;
    }
    // Installed already (an image of the same id in either folder)?
    std::string installedVersion;
    bool installed = false;
    for (const auto &p : plugins::discover())
        if (p.manifest.id == m.id && !p.image.empty()) installed = true, installedVersion = p.manifest.version;
    const std::string folderName = std::filesystem::path(img::folderFor(img::kindOf(path))).filename().string();
    if (!installed) {
        // The system's installer (stillwater-app --install): what it asks for first, then it is
        // installed and on, with its own encrypted storage. Without it, the old question here.
        if (spawnDetached({"stillwater-app", "--install", path, "--move"})) return;
        askConfirm("Install " + label + (m.version.empty() ? "" : " " + m.version) + "?",
                   "“" + file + "” moves to " + folderName + ", for you only. It runs once you turn it on in Settings, which shows what it asks for.",
                   "Install", [this, path] { installSwPackage(path); });
        return;
    }
    const int cmp = stillwater::appimage::compareVersions(m.version, installedVersion);
    img::Index idx;
    std::string key, why;
    const bool whole = img::readIndex(path, idx, err) && img::signer(path, idx, key, err);
    const img::Claim claim = whole ? img::claim(m, key, why) : img::Claim::Refused;
    if (claim == img::Claim::Refused) {
        // Someone else's, or changed since it was signed: the installer says why (and offers nothing).
        if (!spawnDetached({"stillwater-app", "--install", path}))
            showErrorDialog(label + " can’t be replaced", (whole ? why : err) + ".");
        return;
    }
    if (cmp != 0 && claim == img::Claim::Unconfirmed) {
        // Nothing says it comes from the same author, and it would get all that the installed one was
        // allowed, and its data: the person looks at it first, as at a new one.
        if (spawnDetached({"stillwater-app", "--install", path, "--move"})) return;
        askConfirm("Replace " + label + " " + installedVersion + " with " + m.version + "?", why + ". It gets what " + label + " may do, and its data.", "Replace",
                   [this, path] { installSwPackage(path); });
        return;
    }
    if (cmp > 0) {
        installSwPackage(path);  // an update by the same publisher: at once, as an AppImage's
    } else if (cmp == 0) {
        if (opened) startSwPackage(m.id);
        toastInfo(label + " " + m.version + " is installed already");
    } else {
        askConfirm("Replace " + label + " " + installedVersion + " with " + m.version + "?", "The installed version is newer.", "Replace",
                   [this, path] { installSwPackage(path); });
    }
}

void App::installSwPackage(const std::string &path) {
    plugins::Manifest m;
    std::string err, replaced;
    readImage(path, m, err);
    const std::string at = img::install(path, true, err, &replaced);
    if (at.empty()) {
        toastError("Couldn’t install “" + std::filesystem::path(path).filename().string() + "”: " + err);
        return;
    }
    const std::string label = "“" + (m.name.empty() ? m.id : m.name) + "”";
    plugins::EnabledList on;
    on.load();
    if (on.enabled(m.id)) {
        toastInfo((replaced.empty() ? stillwater::i18n::tr("files.pkg.installedVerb", "Installed")
                                    : stillwater::i18n::tr("files.pkg.updatedVerb", "Updated")) +
                      " " + label + " " + m.version,
                  "swpkg:" + m.id, stillwater::i18n::tr("common.open", "Open"));
    } else {
        toastInfo(stillwater::i18n::tr("files.pkg.installedVerb", "Installed") + " " + label + " " + m.version + ". " +
                      stillwater::i18n::tr("files.pkg.turnOnHint", "Turn it on in Settings to use it."),
                  "swpkg:" + m.id, stillwater::i18n::tr("files.pkg.turnOn", "Turn on"));
    }
    fsModel_.refresh();
    dirty_ = true;
}

void App::uninstallSwPackage(const std::string &path) {
    plugins::Manifest m;
    std::string err;
    readImage(path, m, err);
    const std::string name = m.name.empty() ? std::filesystem::path(path).stem().string() : m.name;
    askConfirm("Uninstall “" + name + "”?", "It moves to the trash and leaves your apps. Its data and settings stay.", "Uninstall",
               [this, path] { trashPaths({path}); });
}

// An installed package: its first app when it is on (stillwater-app <package> <app>), else its page
// in Settings (the switch, and what it asks for).
void App::startSwPackage(const std::string &id) {
    plugins::EnabledList on;
    on.load();
    for (const auto &p : plugins::discover()) {
        if (p.manifest.id != id) continue;
        if (on.enabled(id) && p.error.empty() && !p.manifest.appPart.empty() && !p.manifest.apps.empty()) {
            if (!spawnDetached({"stillwater-app", id, p.manifest.apps.front().id})) toastError("Couldn’t start “" + p.manifest.name + "”");
            return;
        }
        break;
    }
    if (!spawnDetached({"stillwater-settings", "--page", "plugins/" + id})) toastError("Couldn’t open Settings");
}

// ---- plugins' entries in the menu (contributes.fileActions) ----

const std::vector<App::FileAction> &App::fileActions() {
    struct stat st;
    const int64_t stamp = ::stat(plugins::enabledPath().c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
    const uint64_t now = monoMs();
    if (stamp == fileActionsStamp_ && now - fileActionsAt_ < 3000) return fileActions_;
    fileActionsStamp_ = stamp;
    fileActionsAt_ = now;
    fileActions_.clear();
    plugins::EnabledList list;
    list.load();
    for (const auto &p : plugins::discover()) {
        if (!p.error.empty() || !list.enabled(p.manifest.id) || p.manifest.appPart.empty()) continue;
        for (const auto &a : p.manifest.fileActions) {
            if (!list.fileActionOn(p.manifest.id, a.id)) continue;
            fileActions_.push_back({p.manifest.id, a.app, a.id, a.title, a.titleMany, a.icon, a.types, a.multiple, a.max});
        }
    }
    return fileActions_;
}

void App::addFileActionEntries(std::vector<MenuEntry> &menu, const std::vector<std::string> &paths) {
    if (paths.empty() || inArchive() || inTrashView()) return;
    const auto &acts = fileActions();
    if (acts.empty()) return;
    std::vector<bool> regular(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        struct stat st;
        regular[i] = ::stat(paths[i].c_str(), &st) == 0 && S_ISREG(st.st_mode);
    }
    for (size_t k = 0; k < acts.size(); ++k) {
        const FileAction &a = acts[k];
        if (paths.size() > 1 && !a.multiple) continue;
        if (paths.size() > a.max) continue;
        bool all = true;
        for (size_t i = 0; i < paths.size() && all; ++i)
            all = regular[i] && plugins::fileTypeMatches(std::filesystem::path(paths[i]).filename().string(), a.types);
        if (!all) continue;
        std::string label = a.title;
        if (paths.size() > 1 && !a.titleMany.empty()) {
            label = a.titleMany;
            if (const auto at = label.find("{n}"); at != std::string::npos) label.replace(at, 3, std::to_string(paths.size()));
        }
        menu.push_back({"menu/fileaction/" + std::to_string(k), label, a.icon, ""});
    }
}

std::vector<std::string> App::menuActionPaths() {
    const auto &items = fsModel_.items();
    if (menuTargetItem_ >= 0 && size_t(menuTargetItem_) < items.size()) return menuPathsFor(items[size_t(menuTargetItem_)].path);
    if (menuTargetItem_ == -2) return getSelectedPaths();
    return {};
}

void App::runFileAction(size_t index) {
    if (index >= fileActions_.size()) return;
    const FileAction a = fileActions_[index];
    const std::vector<std::string> paths = menuActionPaths();
    if (paths.empty()) return;
    std::vector<std::string> argv = {"stillwater-app", a.pkg, a.app, "--files"};
    argv.insert(argv.end(), paths.begin(), paths.end());
    if (!spawnDetached(argv)) toastInfo("“" + a.title + "” couldn’t start");
}

}  // namespace files
