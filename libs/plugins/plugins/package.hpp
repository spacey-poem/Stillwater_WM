// Third-party plugin packages (docs/plugins.md): the manifest, where packages live, which are
// enabled with which permissions, and each plugin's settings file. Shared by every host (the
// interface layer, Settings, sw-plugin); nothing here runs plugin code.
//
//   <data home>/stillwater/plugins/<id>/        a package (also /usr/share/stillwater/plugins/<id>/)
//   <data home>/stillwater/plugin-data/<id>/    its storage, kept across updates
//   <config home>/stillwater/plugins.json       the enabled list and what each was granted
//   <config home>/stillwater/plugins/<id>.json  its settings
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::plugins {

// The same bits as SWR_PERM_* (crates/plugin-runtime/include/stillwater/swr.h).
enum Perm : uint32_t {
    PermWmRead = 1u << 0,
    PermWmManage = 1u << 1,
    PermWmRules = 1u << 2,
    PermNotify = 1u << 3,
    PermLaunch = 1u << 4,
    PermFiles = 1u << 5,  // folders the person grants (manifest "folders", docs/plugins.md "Access")
    PermNet = 1u << 6,    // the hosts the manifest lists (manifest "net"), approved on the consent card
    PermMedia = 1u << 7,  // playback and audio tags (sdk/wit/media.wit): the system's media player under its name
    PermMounts = 1u << 8,  // a files part's cloud accounts: browser sign-in, and our mount helper (sdk/wit/files-provider.wit)
    PermLast = PermMounts,
};
// "wm.read" -> PermWmRead; 0 for an unknown name.
uint32_t permFromName(std::string_view name);
std::vector<std::string> permNames(uint32_t perms);

// Which wm-events the host delivers (manifest "events").
enum Event : uint32_t {
    EventWindows = 1u << 0,    // window-opened, window-closed, window-changed
    EventFocus = 1u << 1,      // focus-changed
    EventWorkspace = 1u << 2,  // workspace-changed
};

// A settings value (WIT types.value).
struct Value {
    enum Kind { Boolean, Integer, Number, Text, Choice } kind = Boolean;
    bool b = false;
    int64_t i = 0;
    double n = 0;
    std::string s;  // Text, Choice
    bool operator==(const Value &) const = default;
};

struct SettingDecl {
    std::string key, title, unit;
    Value::Kind type = Value::Boolean;
    Value def;
    std::optional<double> min, max;
    std::vector<std::pair<std::string, std::string>> choices;  // value, label
};

struct BarWidgetDecl {
    std::string id, title, icon;  // icon: a kit glyph name or "assets/<file>.svg"
    float popoutW = 360, popoutH = 440;
    bool autoClose = false;
    bool hasPopout = true;
    std::string opens;  // an app's id (apps[]): the button starts or toggles it, no popout, no shell.wasm
    // "status" (default): drawn with the bar's status icons. "shortcut" (an opener only): not drawn
    // there; the bar's shortcut and the control centre's tile that the system binds to it open it.
    std::string slot = "status";
    // It may publish snapshots for offline bars (bar-widget-host.publish; docs/plugins.md "Bar widgets
    // in an offline bar"). Off: whatever it publishes is dropped.
    bool shareWithBars = false;
};

// Standalone apps (parts.app, run by stillwater-app in a process of its own; sdk/wit/app.wit).
// An app window's frame (docs/plugins.md "Apps", sdk/wit/frame.wit): drawn by stillwater-app.
struct FramePage {
    std::string id, title, icon;  // icon: a kit glyph name
};
// Up to four glass pieces round the opaque content: a top bar and a bottom bar (the bar
// material), a left and a right pane (the shelf material); or "sheet": all of it glass.
struct FrameDecl {
    bool sheet = false;             // the whole window glass (a top bar over shelf glass)
    bool top = false;               // a glass top bar: the title, the window buttons
    bool left = false;              // a glass pane on the left: the pages, then the app's own
    float leftWidth = 240;          // open; folded it is a 68 px rail
    bool leftFolded = false;        // starts as a rail (the person's choice is remembered after)
    bool leftFold = true;           // false: no fold button, never a rail (a tool strip; 48..360 px)
    bool leftOpaque = false;        // the window body's material instead of glass (a tool strip)
    std::vector<FramePage> pages;   // the left pane's pages, at most 12
    bool right = false;             // a glass pane on the right: the app's own
    float rightWidth = 280;
    bool rightOpaque = false;       // the window body's material instead of glass (an inspector)
    bool bottom = false;            // a glass bar along the bottom: the app's own
    float bottomHeight = 88;
    bool any() const { return sheet || top || left || right || bottom; }
};

struct AppWindowDecl {
    std::string id, title;
    std::string kind = "popout";  // "popout": floats beside the button that opened it; "window": an ordinary window
    float width = 480, height = 560, minWidth = 240, minHeight = 160;
    bool resizable = true;
    // Only the app's first window: "normal" (a floating window on its workspace) or "pip" (the
    // picture-in-picture layer: fixed to the screen on every workspace, over the windows, folding
    // away with the overview).
    std::string layer = "normal";
    // Only the app's first window: "opener" (beside the bar button that started it, each time) or
    // "last" (where it was when it last closed; beside its opener the first time).
    std::string place = "opener";
    FrameDecl frame;
};
struct AppDecl {
    std::string id, title, icon;
    std::vector<AppWindowDecl> windows;
    const AppWindowDecl *window(std::string_view id) const;
};

struct DesktopWidgetDecl {
    std::string id, title, icon;
    int cellsW = 3, cellsH = 2, minW = 2, minH = 2;
};

struct BarStyleDecl {
    std::string id, title, description, edge = "top", frame = "island";
    bool horizontalWorkspaces = true;
    bool mirrorable = false;  // left / right: the bar follows Settings' bar edge
    float thickness = 32;
    // A sealed bar (docs/plugins.md "Sealed bars"): the plugin draws only the bar's look; the host
    // lays out and draws the start button, the apps, the status icons, shortcuts, clock and
    // notifications over it. Every third party's style is sealed; a system package's when it says
    // so ("sealed" in the manifest). Only the bottom edge, 43-64 px. These are hints for the host's
    // layout, the only say the plugin has in it (< 0: the host's default).
    bool sealed = false;
    struct SealedHints {
        float iconSize = -1;          // an app icon's side, 16-48
        float spacing = -1;           // between cells, 0-16
        float radius = -1;            // a cell's hover and open fill, 0-32
        float padding = -1;           // the bar's ends, 0-32
        std::string indicator = "dot";  // a running app's mark: dot, line, none
        // The plugin places the host's content itself (sdk/wit/bar.wit "bar-layout"): any edge, its own
        // geometry, direction and scrolling; the host still draws what is in each slot.
        bool layout = false;
        // Frames it paints too (bar-layout.painting): "launcher", "popout", "card".
        bool frameLauncher = false, framePopout = false, frameCard = false;
        // An icon pack for the status icons and the notifications bell, never the shortcuts: the
        // host's glyph name ("battery_android_5", "wifi_2_bar", "notifications") -> pictures in the
        // package's assets/ (iconFile's rules), for a light and a dark theme (one picture: both).
        // The host still draws them, in its own cells.
        struct Pair { std::string light, dark; };
        std::map<std::string, Pair> statusIcons;
    } hints;
};

struct CommandDecl {
    std::string id, title, keys;  // keys: a suggestion ("Super+Alt+F"), may stay unbound
};

struct RuleDecl {
    std::optional<std::string> appId, title;  // absent: any
    std::optional<uint32_t> workspace;        // an index
    std::optional<std::string> output;
    std::optional<bool> floating, maximized;
    std::optional<std::pair<float, float>> size;
};

// contributes.palette: the plugin's own group in the command palette (answered by shell.wasm,
// sdk/wit/palette.wit). The interface layer refuses a group or word the system uses.
struct PaletteDecl {
    std::string group;  // its section title (default: the package's name)
    std::string abbr;   // the word that scopes the palette to it ("scpd"), [a-z0-9]{2,8}; "" none
};

// contributes.fileActions: an entry in Files' menu for a selection of matching files (a helper:
// the installer shows each with its own switch). It opens one of the package's apps with them:
//   stillwater-app <package> <app> --files PATH...
// and the app gets each as a handed-over file ("opened:<n>": readable, new files beside it).
struct FileActionDecl {
    std::string id, title;           // "Edit"
    std::string titleMany;           // for several files ("Edit {n} images"; {n} the count); "" title
    std::string icon = "open_in_new";
    std::string app;                 // one of the package's apps
    std::vector<std::string> types;  // "image/*", "image/png", ".png": at least one
    bool multiple = true;            // offered for several files at once
    uint32_t max = 64;               // at most this many at once (1..256)
};
// A file name matches one of `types` (as FileActionDecl::types; empty: everything).
bool fileTypeMatches(std::string_view name, const std::vector<std::string> &types);

struct PageDecl {
    std::string id, group, title, icon, from = "schema";  // from: "schema" or "settings.wasm"
};

// contributes.languages: a language pack (.swlang or part of a plugin) adding UI translations,
// fonts, XKB keyboard layouts, autocorrect dictionaries/rules, and/or a WASM/external IME.
struct LanguageUiDecl {
    std::string catalog;               // relative path to JSON plural-map catalog (e.g. "ui/fr_FR.json")
    std::vector<std::string> fonts;    // relative paths to .ttf/.otf font files in package
    bool any() const { return !catalog.empty() || !fonts.empty(); }
};

struct LanguageXkbDecl {
    std::string layout, variant, options;
    std::string keymap;  // optional relative path to a custom XKB keymap/symbols file
    bool any() const { return !layout.empty() || !variant.empty() || !options.empty() || !keymap.empty(); }
};

struct LanguageAutocorrectDecl {
    std::string freq;                    // relative path to frequency lexicon (.freq)
    std::string aff, dic;                // relative paths to Hunspell .aff and .dic
    std::string fixes;                   // relative path to fixes table (.txt)
    std::string keyboard;                // relative path to adjacency/sound-alike JSON
    std::vector<std::string> extraDicts; // relative paths to extra .dic word lists
    std::string wordChars;               // optional script preset ("latin", "cyrillic", ...) or UTF-8 chars
    bool any() const {
        return !freq.empty() || !dic.empty() || !fixes.empty() || !keyboard.empty() || !extraDicts.empty();
    }
};

struct LanguageInputDecl {
    std::string id;         // unique local id, e.g. "fr-azerty", "ja-anthy"
    std::string title;      // human-readable label
    std::string badge;      // short 1-4 char indicator (e.g. "FR", "あ")
    LanguageXkbDecl xkb;
    std::string imeKind = "none";  // "none", "wasm", "fcitx5", "ibus"
    std::string imePart;           // for imeKind == "wasm"; defaults to manifest.imePart
    LanguageAutocorrectDecl autocorrect;
};

struct LanguageDecl {
    std::string locale;          // e.g. "en_US", "fr_FR", "ja_JP", "ar"
    std::string nativeName;      // e.g. "English (US)", "Français", "日本語"
    std::string direction = "ltr";  // "ltr" or "rtl"
    std::optional<LanguageUiDecl> ui;
    std::vector<LanguageInputDecl> inputs;
};

// A folder the plugin may ask for (manifest "folders"): never a path, the person picks it.
struct FolderDecl {
    std::string id;       // a local id
    std::string title;    // what it is for ("Your music library"), shown in the picker and Settings
    bool write = false;   // "access": "read" (default) or "read-write"
    std::string suggest;  // an XDG user directory the picker starts in ("MUSIC", "PICTURES", ...); "" home
};

// A granted folder (plugins.json "folders").
struct FolderGrant {
    std::string path;  // absolute, canonical
    bool write = false;
};

// A host the plugin may reach (manifest "net"): "api.example.com", "*.cdn.example.com" (its
// subdomains, not itself), "http://nas.local:8080" (plain HTTP: local hosts only), "lan:music.example.com"
// (a public name that may resolve to a local-network address: split DNS, Tailscale). Without a port
// only the scheme's own (443, 80) is allowed.
//
// Where a host may land (checked before connecting, Net in stillwater-app):
//   public address                      any rule
//   local network (10/8, 172.16/12, 192.168/16, 100.64/10, fc00::/7)
//                                       a local rule (by name or address) or a lan: rule
//   this machine (127/8, ::1, 0/8, ::) or link local (169.254/16, fe80::/10)
//                                       a local rule only
// A plain-HTTP lan: rule must land on the local network (never sends in clear over the internet).
struct NetRule {
    std::string text;      // as written in the manifest (the grant's key)
    bool https = true;     // false: plain HTTP
    bool wildcard = false; // "*.": subdomains of host
    bool lan = false;      // "lan:": may resolve to a local-network address
    std::string host;      // lower case; an IPv6 literal without its brackets
    uint16_t port = 0;     // 0: the scheme's default
    bool local = false;    // a local host by its name or address (localhost, *.local, *.lan,
                           // *.home.arpa, *.internal, a private or loopback address)
};
// Parses one "net" entry; false (and why) if it is not one.
bool parseNetRule(std::string_view text, NetRule &out, std::string &why);
// What the consent card shows for it ("music.example.com (may be on your network)").
std::string netRuleLabel(const NetRule &r);
// The rule that allows a request (scheme "https" or "http", host lower case, port), or nullptr. With
// both "x" and "lan:x" listed, the lan: one.
const NetRule *netAllowed(const std::vector<NetRule> &rules, std::string_view scheme, std::string_view host, uint16_t port);
// A host name that is local by its name or an address in a private, loopback or link-local range.
bool hostIsLocal(std::string_view host);
enum class AddressKind { Public, Network, Machine };  // Machine: loopback, unspecified, link local
AddressKind addressKind(std::string_view ip);         // a numeric IPv4 or IPv6 address (else Public)
// addressKind(ip) != Public.
bool addressIsLocal(std::string_view ip);
// Whether rule `r` may connect to an address of kind `k` (the table above); else why not, into why.
bool netAddressAllowed(const NetRule &r, AddressKind k, std::string &why);

struct Manifest {
    std::string id, name, version, sdk, author, description;
    std::string shellPart, settingsPart, appPart, imePart, filesPart;  // file names in the package; "" none
    uint32_t permissions = 0;             // Perm bits asked for
    uint32_t events = 0;                  // Event bits
    std::vector<BarWidgetDecl> barWidgets;
    std::vector<DesktopWidgetDecl> desktopWidgets;
    std::vector<BarStyleDecl> barStyles;
    std::vector<CommandDecl> commands;
    std::vector<RuleDecl> windowRules;
    std::vector<PageDecl> settingsPages;
    std::vector<AppDecl> apps;
    std::optional<PaletteDecl> palette;
    std::vector<SettingDecl> settings;
    std::vector<FolderDecl> folders;     // with the files permission
    std::vector<FileActionDecl> fileActions;  // entries in Files' menu (need an app part)
    std::vector<NetRule> net;            // with the net permission
    std::vector<LanguageDecl> languages; // contributes.languages
    bool enabledByDefault = false;       // honoured for system packages only (EnabledList::adoptDefaults)
    uint32_t callMs = 0;                 // an app's longest call (limits.callMs, at most 10000); 0: 1 s
    uint32_t memoryMiB = 0;              // 0: the runtime's default (64); shell parts get at most 256, an app at most 4096
    std::vector<std::string> warnings;   // fields ignored (unknown permission, bad entry): shown in Settings

    const SettingDecl *setting(std::string_view key) const;
    const BarWidgetDecl *barWidget(std::string_view id) const;
    const DesktopWidgetDecl *desktopWidget(std::string_view id) const;
    const CommandDecl *command(std::string_view id) const;
    const AppDecl *app(std::string_view id) const;
    const FolderDecl *folder(std::string_view id) const;
    const FileActionDecl *fileAction(std::string_view id) const;
    const LanguageDecl *language(std::string_view locale) const;
    std::pair<const LanguageDecl *, const LanguageInputDecl *> inputSource(std::string_view inputId) const;
};

// A package id: reverse-DNS, lower case ([a-z0-9-] labels joined by dots, at least two), at most
// 128 bytes. A contribution id: [a-z0-9_-], at most 64.
bool validPackageId(std::string_view id);
bool validLocalId(std::string_view id);
// A package's icon picture: the manifest's "assets/<path>" (or a plugin's "asset:<path>") as the
// absolute path of a regular file under the package's own assets/ folder (symlinks resolved, so
// none leads out), at most 1 MiB; "" for anything else. kit::glyph draws such a path.
std::string iconFile(const std::string &packageDir, const std::string &icon);

// False with a reason for a manifest that can't be used (bad JSON, bad id, no parts). Smaller
// problems are kept as warnings and the entry is skipped.
bool parseManifest(std::string_view text, Manifest &out, std::string &err);

struct Package {
    std::string dir;     // the package folder (canonical); an image's unpacked view (plugins/image.hpp)
    std::string image;   // the package image it comes from (~/Applications/X.swapp, ~/Plugins/X.swplugin); "" for a folder
    bool system = false; // from /usr/share/stillwater/plugins: part of the system, trusted (not removable from Settings)
    // Preinstalled (Android's preinstalled apps): shipped root-owned in /usr/share/stillwater/preinstalled,
    // run as a third party's (sealed, blinded), never removed; on by default when its manifest says so.
    // An image signed by the shipped copy's publisher and newer than it is an update over it: `image` is
    // then that image and `shipped` the shipped folder ("Uninstall updates" goes back to it).
    bool preinstalled = false;
    std::string shipped, shippedVersion;
    Manifest manifest;
    std::string publisher;  // who signed it (plugins/signature.hpp's key), checked; "" unsigned (the system's: not looked at)
    std::string error;   // why it can't load ("" fine); manifest.id is the folder name then
};

// Every package, the person's first: their folders (<data>/stillwater/plugins/<id>), then their
// package images (~/Applications/*.swapp, ~/Plugins/*.swplugin: plugins/image.hpp), then the
// system's folders. The first of an id hides the others; of two images with one id, the newer
// version. A folder whose name isn't its manifest's id is reported (error) and not loaded; so is an
// image that can't be read (its manifest.id is then the file's name), one whose signature is wrong, and
// one that isn't signed by the publisher its id belongs to (EnabledList::publisher). An image can't
// take the place of a system package, nor of a preinstalled one unless it is an update (Package::preinstalled).
std::vector<Package> discover();
// The folders discover() reads, the user's first (for watching): the user's, the system's, the preinstalled.
std::vector<std::string> packageRoots();
std::vector<std::string> systemRoots();        // trusted packages (STILLWATER_SYSTEM_PLUGINS in dev builds first)
// The offline tier (docs/plugins.md "Offline bars"): a third party's package that is only a shell part
// with a laid-out bar style and asks no permission but wm-read. It is shown what the bar shows (app
// ids, titles, the real theme) because it has no way to send any of it out.
bool offlineBar(const Package &pkg);
std::vector<std::string> preinstalledRoots();  // preinstalled ones (STILLWATER_PREINSTALLED_PLUGINS in dev builds first)
// The shipped preinstalled folder of `id` ("" none) and its publisher ("" unsigned).
std::string preinstalledDir(const std::string &id, std::string *publisher = nullptr, std::string *version = nullptr);

std::string dataDir(const std::string &id);      // <data home>/stillwater/plugin-data/<id>
std::string settingsPath(const std::string &id); // <config home>/stillwater/plugins/<id>.json
std::string enabledPath();                       // <config home>/stillwater/plugins.json
std::string statusPath();                        // <state home>/stillwater/plugin-status.json
std::string placesPath();                        // <state home>/stillwater/app-places.conf (where app windows closed)

// What the interface layer says of each plugin it was asked to run (plugin-status.json, written by
// it, read by Settings): running or why not, its last log lines, its commands' keys.
struct PluginStatus {
    std::string state;  // "running", "stopped" (trapped / init failed: `error`), "loading"
    std::string error;
    uint64_t loadMs = 0;
    std::vector<std::string> log;                     // newest last
    std::vector<std::pair<std::string, std::string>> keys;  // command id -> "Super+Alt+H" or "unbound: why"
};
std::map<std::string, PluginStatus> readStatus();
bool writeStatus(const std::map<std::string, PluginStatus> &all);
// How much the plugin keeps in its storage (plugin-data/<id>), bytes.
uint64_t dataSize(const std::string &id);

// plugins.json: {"enabled": {"<id>": {"permissions": ["wm.read", ...], "folders": {"<folder id>":
// {"path": "/home/me/Music", "access": "read"}}}}}. A plugin runs with what its manifest asks AND what
// was granted when it was enabled: an update that asks for more gets nothing new until it is enabled
// again. Its folders are the ones the person picked; disabling it forgets them. Its hosts ("net":
// ["api.example.com", ...]) are the manifest's "net" entries approved when it was enabled: an update
// that lists a new host doesn't reach it until it is enabled again.
// A permission bit (one Perm*) in words: its title ("Play audio"), what it allows, a glyph name.
const char *permTitle(uint32_t bit);
const char *permDetail(uint32_t bit);
const char *permIcon(uint32_t bit);

class EnabledList {
public:
    void load();  // a missing or broken file: none enabled
    bool save() const;
    bool enabled(const std::string &id) const { return granted_.count(id) != 0; }
    uint32_t granted(const std::string &id) const;
    void enable(const std::string &id, uint32_t perms) { granted_[id] = perms; }
    // With the manifest's hosts approved too (each NetRule::text); none unless perms has PermNet.
    void enable(const std::string &id, uint32_t perms, const std::vector<NetRule> &hosts);
    void disable(const std::string &id) { granted_.erase(id), folders_.erase(id), hosts_.erase(id), actions_.erase(id); }
    // The manifest's hosts that plugin `id` may reach: listed in `m` AND approved (and PermNet granted).
    std::vector<NetRule> hosts(const Manifest &m) const;
    // A folder the person granted to plugin `id` (only while it is enabled).
    const FolderGrant *folder(const std::string &id, const std::string &folder) const;
    void setFolder(const std::string &id, const std::string &folder, const FolderGrant &g);
    void removeFolder(const std::string &id, const std::string &folder);
    const std::map<std::string, FolderGrant> *folders(const std::string &id) const;
    // Its Files menu entries the person left on (plugins.json "fileActions": approved ids). An update
    // that adds one doesn't show it until the plugin is enabled again, as with hosts.
    bool fileActionOn(const std::string &id, const std::string &action) const;
    void setFileActions(const std::string &id, std::vector<std::string> actions);
    // The publisher's key (plugins/signature.hpp) package `id` belongs to here, from its first signed
    // install on (plugins.json "publishers"): images of that id signed by others, or not at all, are
    // neither installed nor run. Turning it off keeps it; forgetPublisher when the person removes it.
    std::string publisher(const std::string &id) const;
    void setPublisher(const std::string &id, const std::string &key) { publishers_[id] = key; }
    bool forgetPublisher(const std::string &id) { return publishers_.erase(id) != 0; }
    const std::map<std::string, uint32_t> &all() const { return granted_; }
    // System packages that ask to be on by default (manifest enabledByDefault: the system's own,
    // such as the scratchpad) are enabled once, with what they ask, the first time they are seen;
    // a later disable sticks (they are remembered in "seen"). True if anything changed (save it).
    bool adoptDefaults(const std::vector<Package> &pkgs);

private:
    std::map<std::string, uint32_t> granted_;
    std::map<std::string, std::map<std::string, FolderGrant>> folders_;  // plugin id -> folder id -> grant
    std::map<std::string, std::vector<std::string>> hosts_;              // plugin id -> approved NetRule::text
    std::map<std::string, std::vector<std::string>> actions_;            // plugin id -> approved file action ids
    std::map<std::string, std::string> publishers_;                      // plugin id -> key
    std::vector<std::string> seen_;  // system packages adoptDefaults has looked at
};

// A plugin's settings: only its declared keys; values checked against the declaration.
class SettingsStore {
public:
    SettingsStore(const Manifest &m, std::string path);
    // (Re)reads the file (someone else, Settings, may have written it): the keys whose value is
    // different now. A bad value in the file is ignored (its default stands).
    std::vector<std::string> load();
    // The stored value, else the default; nullopt for an undeclared key.
    std::optional<Value> get(std::string_view key) const;
    // Stores and saves. "" on success, else why not (undeclared, wrong type, out of range, not a
    // choice, the file not written). *changed: the value is different now.
    std::string set(std::string_view key, const Value &v, bool *changed = nullptr);
    const std::string &path() const { return path_; }

private:
    const Manifest *m_;
    std::string path_;
    std::map<std::string, Value> values_;
    std::string check(std::string_view key, const Value &v, Value &out) const;
    bool save() const;
};

// Writes `data` to `path` through a temporary file and a rename; creates the folder (0700).
bool writeFileAtomic(const std::string &path, std::string_view data);
bool readFile(const std::string &path, std::string &out, size_t maxBytes = 1 << 20);

}  // namespace stillwater::plugins
