// Files' Vault: encrypted folders (myshell-vault, tools/vault) unlocked into the sidebar.
//
// Where vaults are:
//   - in Google Drive: the "vault" folder of a Drive account that is mounted right now
//     ($XDG_RUNTIME_DIR/myshell-drive/<email>, fuse.myshell-drive), found by itself; keyed by the
//     account's address (its mount point, state folder and PIN keep the names they had);
//   - in any other folder, on a network drive (what it's made for: the index stays on this
//     computer, uploads are followed) or a disk: ~/.config/myshell/vault/locations.json, added by
//     "Make a vault here" (Settings > Vault) or "Open vault" (a folder's right-click menu, or Settings > Vault).
// Each unlocked vault is a myshell-vault process with its tray icon; its
// ~/.local/share/myshell/vault/state/<key>/status.json gives the upload progress shown here.
#pragma once

#include "plugin.hpp"
#include "ui/kit/controls.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace files {

struct VaultPinEntry {
    std::string saltBase64;
    std::string hashBase64;
    std::string password;
    int fails = 0;
};

struct VaultLocation {
    std::string key;      // the account's address (Drive), or "<name>-<hex>"
    std::string source;   // the vault's folder (holds vault.enc)
    std::string label;    // the account's address, or the folder's name
    bool drive = false;
    bool present = true;  // its folder can be reached now
    bool remote = false;  // on a network drive
};

// What a vault's process says (status.json).
struct VaultStatus {
    bool running = false, mounted = false, indexPending = false, failing = false;
    int uploading = 0, adding = 0;
    int64_t total = 0, sent = 0;
    bool busy() const { return running && (uploading > 0 || adding > 0 || indexPending); }
    bool operator==(const VaultStatus &) const = default;
};

class VaultPlugin : public FilesPlugin {
public:
    VaultPlugin();
    ~VaultPlugin() override;

    std::string id() const override { return "vault"; }
    std::string displayName() const override { return "Vault"; }
    std::string version() const override { return "2.0.0"; }
    std::string sidebarSection() const override { return "Cloud"; }

    std::vector<PlaceItem> sidebarPlaces() override;
    bool canHandle(const std::string &path) const override;
    bool load(const std::string &path, bool showHidden) override;
    std::vector<Crumb> crumbs(const std::string &path) const override;
    std::vector<NamedRoot> namedRoots() const override;

    void panelExtras(kit::Ui &ui, const FileItem &item, float &y, float panelX, float pad, float innerW) override;
    std::vector<MenuItem> contextMenuItems(const std::vector<std::string> &paths, const std::string &currentDir) override;
    bool executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) override;
    void tick() override;

    std::vector<SettingsPage> settingsPages() const override { return {{"vault", "Vault", "lock"}}; }
    void renderSettingsPage(kit::Ui &ui, const std::string &pageId, kit::Box b, float scrollY) override;
    bool handleSettingsEvent(const kit::Event &e, const std::string &pageId) override;
    bool settingsKey(uint32_t sym, uint32_t mods, const std::string &utf8, const std::string &pageId) override;
    bool settingsTextInput(const std::string &text, const std::string &pageId) override;
    void settingsBlur() override { settingsFocus_ = 0; }

    bool hasOverlay() const override { return overlayOpen_; }
    void renderOverlay(kit::Ui &ui, float winW, float winH) override;
    bool handleOverlayEvent(const kit::Event &e, bool down) override;
    bool key(uint32_t sym, uint32_t mods, const std::string &utf8) override;
    bool textInput(const std::string &text) override;

private:
    enum class OverlayMode { Unlock, SetPin, Create };

    struct OpResult {
        bool ok = false;
        std::string key;
        std::string error;
        bool created = false;
        std::string password;  // what opened it
        bool switchToPassword = false;
        std::unordered_map<std::string, VaultPinEntry> updatedPins;
        bool pinsChanged = false;
    };

    // Where vaults are
    void refreshLocations();
    void refreshMounts();
    void refreshStatuses();
    const VaultLocation *locationFor(const std::string &key) const;
    const VaultLocation *locationAt(const std::string &path) const;  // the vault a mounted path is in
    std::vector<std::string> driveAccounts() const;                   // Drive accounts mounted now
    std::string driveMountFor(const std::string &email) const;
    std::string mountPointFor(const std::string &key) const;
    std::string stateDirFor(const std::string &key) const;
    std::string placeName(const VaultLocation &loc) const;
    std::string sidebarName(const VaultLocation &loc) const;
    bool isMounted(const std::string &key) const;
    VaultStatus statusOf(const std::string &key) const;
    std::string progressLine(const VaultLocation &loc, const VaultStatus &s) const;
    bool hasVaultAt(const std::string &folder);  // vault.enc there (bounded, cached a few seconds)

    // Folder vaults (locations.json)
    void loadFolderLocations();
    void saveFolderLocations() const;
    VaultLocation addFolderLocation(const std::string &source);
    VaultLocation makeFolderLocation(const std::string &source) const;  // its key and name, not saved
    void forgetFolderLocation(const std::string &key);
    std::string newVaultFolderIn(const std::string &folder) const;  // where "Make a vault here" puts it

    // PINs, settings
    void loadPinsFromStore();
    bool savePinsToStore();
    void loadSettings();
    void saveSettings() const;
    void pushSettings();
    void removePin(const std::string &key);

    // Unlocking, making, locking
    void openUnlock(const std::string &key);
    void openSetPin(const std::string &key);
    void openCreate(const VaultLocation &loc);
    void joinOpThread();
    void startUnlockAsync(const std::string &key, const std::string &secret, bool usePin);
    void startCreateAsync();
    bool lock(const std::string &key);
    void confirmChangePassword();

    // Dialog state
    bool overlayOpen_ = false;
    OverlayMode overlayMode_ = OverlayMode::Unlock;
    std::string overlayKey_;
    VaultLocation overlayLoc_;  // Create: where it goes
    bool overlayUsePin_ = true;
    std::string overlayPin_, overlayNewPin_, overlayPassword_, overlayPassword2_;
    int overlayField_ = 0;  // Create: 0 the password, 1 again
    std::string overlayError_;
    bool overlayWorking_ = false;

    std::unordered_map<std::string, VaultPinEntry> pins_;
    std::unordered_map<std::string, std::string> sessionPasswords_;  // unlocked with a password this session
    std::unordered_map<std::string, bool> mountedCache_;
    std::vector<VaultLocation> folderLocations_;  // as saved
    std::vector<VaultLocation> locations_;        // every vault there is now: Drive's, then folders'
    std::vector<std::string> driveAccounts_;
    std::map<std::string, VaultStatus> statuses_;
    std::map<std::string, std::pair<uint64_t, bool>> vaultAtCache_;
    uint64_t lastMountCheck_ = 0, lastLocationCheck_ = 0, lastStatusCheck_ = 0;

    std::mutex opMu_;
    std::thread opThread_;
    std::optional<OpResult> opResult_;

    // Settings state
    bool keepThumbnails_ = true;
    int idleLockMinutes_ = 15;
    bool changePwOpen_ = false;
    std::string changePwKey_;
    kit::LineEdit currentPwEdit_, newPwEdit_, repeatPwEdit_, pathEdit_;
    int settingsFocus_ = 0;  // 0 none, 1 current, 2 new, 3 repeat (password card), 4 the folder field
    std::string changePwError_, changePwSuccess_, pathError_;
    bool changePwWorking_ = false;
};

}  // namespace files
