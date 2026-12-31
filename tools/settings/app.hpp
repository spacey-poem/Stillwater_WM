#pragma once
#include "speech/speaker.hpp"
#include "pages.hpp"
#include "notice_queue.hpp"
#include "appearance_prefs.hpp"
#include "blur_trace.hpp"
#include "display_prefs.hpp"
#include "net_broker.hpp"
#include "net_usage.hpp"
#include "screen_usage.hpp"
#include "power_prefs.hpp"
#include "settingsd_client.hpp"
#include "fan_curve.hpp"
#include "plugin_registry.hpp"
#include "plugin_ui.hpp"
#include "plugins/fetch.hpp"
#include "plugins/package.hpp"
#include "video/player_prefs.hpp"
#include "wl/display.hpp"
#include "wl/egl.hpp"
#include "wl/input.hpp"
#include "edge_rim.hpp"
#include "ime_store.hpp"
#include "plugins/lang_config.hpp"
#include "pointer_prefs.hpp"
#include "shortcut_keys.hpp"
#include "ui/a11y/access_window.hpp"
#include "ui/kit/key_nav.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/frame_damage.hpp"
#include "ui/kit/terminal.hpp"
#include "ui/kit/touch_hand.hpp"
#include "services/app_automation.hpp"
#include "services/internal_menu_client.hpp"
#include "services/apps.hpp"
#include "services/notify_store.hpp"
#include "services/tray_store.hpp"
#include "services/ui_service.hpp"
#include "util/agent_history.hpp"
#include "util/agent_model.hpp"
#include "util/fprint.hpp"
#include "util/lock_theme.hpp"
#include "util/workspace_assignments.hpp"
#include "fingerprint_pam.hpp"

#include <sys/types.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>
namespace settings {
namespace kit = stillwater::ui::kit;
using stillwater::svc::Command;
float chipRows(kit::Ui &ui, const std::string &prefix, const std::vector<std::pair<std::string, kit::ChipSpec>> &items,
               float x, float y, float w, bool draw);
// Input > Keyboard's shortcut setter (pages/keys.cpp).
struct KeySetter {
    bool open = false, remap = false, listening = false;
    int index = -1;              // the binding being changed; -1: a new one
    uint32_t sym = 0, mods = 0;  // the keys recorded
    uint32_t held = 0;           // modifiers held while listening
    uint64_t listenStart = 0;
    std::string action, group = "Media";
    uint32_t target = 0;         // a remap's key
};
class App {
public:
    struct CalendarFeed { int id=0; std::string name, url, color; bool enabled=true; };

    App(const std::string &page, bool debug, bool readOnly);
    ~App();
    int run();
    // The single-instance socket (single_instance.hpp): later launches' requests arrive on it.
    void setInstanceFd(int fd) { instanceFd_ = fd; }
private:
    int instanceFd_ = -1;
    void instanceRequest();
    static constexpr float kSidebarFull = 272.f, kSidebarRail = 68.f, kTitlebarH = 52.f;
    void paint();
    void sidebar();
    void content();
    void titlebar();
    void notices();
    void terminalOverlay();
    void termStart();
    void openTerminal(const std::string &command = {});
    std::string pasteLine();
    bool termButton(const kit::Event &e, uint32_t b, bool down);
    bool termKey(uint32_t sym, uint32_t mods, const std::string &utf8);
    bool termWheel(double pixels, int value120, uint32_t source);
    std::function<void()> termWakeFn() const;
    static void copyText(const std::string &text);
    void wifi(float x, float &y, float w);
    bool wifiEvent(const kit::Event &e);
    bool netFieldPress(const kit::Event &e);
    void netFieldCommit();
    void openNetConfig(const std::string &connPath, const stillwater::svc::NetIpConfig &cfg,
                       const std::string &devicePath, bool isWifi);
    void drawNetConfigPanel(float x, float &y, float w);
    void dataUsage(float x, float &y, float w);
    // pages/system_network.cpp: Connections > Stillwater network (the network broker's log and switches).
    void systemNetworkPage(float x, float &y, float w);
    bool systemNetworkEvent(const kit::Event &e);
    void netWhoRow(const std::string &who, const std::string &icon, const std::string &what, float x, float &y, float w);
    std::string netWho(const std::string &who) const;
    NetBroker netBroker_;
    NetBrokerView netView_;
    std::string netRange_ = "1", netOpen_;  // the days shown; whose hosts are shown
    uint64_t netConn_ = 0;                  // the connection whose details are
    bool netMore_ = false, netClear_ = false;
    float netCardH_[4] = {};
    void netWays(const std::string &who, float x, float &y, float w);
    void netEdit(const std::string &what, const std::string &text);  // opens the field for "route/<who>" or "replace/<endpoint>" ("": closes)
    void netEditSave();
    kit::LineEdit snEdit_;      // focus 19
    kit::Box snEditBox_;
    std::string snEditing_, snSent_;  // what the field is for; the request that waits for its answer
    sk_sp<SkImage> appIcon(const std::string &iconPath, int &budget);
    void appearance(float x, float &y, float w);
    void syncAppearanceHsv();
    void followCompositorDark();
    kit::SliderRange appearSliderRange(const std::string &sliderKey) const;
    void updateAppearSliderDraft(const std::string &sliderKey, float value);
    void commitAppearSlider(const std::string &sliderKey, float value);
    void saveAppearanceNow(bool applyDark = false, bool applyCursor = false);
    void cursorPage(float x, float &y, float w);
    bool cursorEvent(const kit::Event &e);
    kit::SliderRange cursorSliderRange(const std::string &sliderKey) const;
    void updateCursorSliderDraft(const std::string &sliderKey, float value);
    void commitCursorSlider(const std::string &sliderKey, float value);
    void refreshCursorThemes();
    sk_sp<SkImage> cursorPreview(const CursorThemeInfo &t);
    void openWallpaperChooser(bool dark);
    void handlePickedWallpaper();
    sk_sp<SkImage> getWallpaperThumb(const std::string &path, int targetW, int targetH);
    void drainWallpaperThumbs();
    void startWallpaperThumbWorker();
    void stopWallpaperThumbWorker();
    sk_sp<SkImage> presetThumb(const std::string &path);
    void windows(float x, float &y, float w);
    void windowButtonsCard(float x, float &y, float w);
    bool windowButtonsEvent(const kit::Event &e);  // false: not one of its controls
    void setWindowButtons(const stillwater::winbuttons::Layout &l);
    std::optional<stillwater::winbuttons::Layout> winBtnDraft_;  // where the one in the hand would go
    kit::SliderRange winSliderRange(const std::string &sliderKey) const;
    void updateWinSliderDraft(const std::string &sliderKey, float value);
    void commitWinSlider(const std::string &sliderKey, float value);
    void pushWindowsToCompositor();
    // The glass lens to the compositor, when it changed (while dragging: at
    // most every 60 ms, a process each; `force`: now, the final value).
    void pushLens(bool force);
    void restoreBloomPreviewIfNeeded();
    void display(float x, float &y, float w);
    kit::SliderRange displaySliderRange(const std::string &sliderKey) const;
    void updateDisplaySliderDraft(const std::string &sliderKey, float value);
    void commitDisplaySlider(const std::string &sliderKey, float value);
    void pushDisplayToCompositor();
    void saveDisplayNow();
    void bluetooth(float x, float &y, float w);
    void bluetoothOverlay();
    void location(float x, float &y, float w);
    void requestMapTiles(const std::string &batchKey, const std::vector<std::pair<std::string, std::string>> &tiles);
    void drainMapTiles();
    std::string mapProviderId_;
    std::string mapBatchKey_;
    std::map<std::string, sk_sp<SkImage>> mapTiles_;
    std::set<std::string> mapTilesFailed_;
    std::mutex mapTileMu_;
    std::thread mapTileThread_;
    std::atomic<bool> mapTileQuit_{false};
    std::atomic<bool> mapTileReady_{false};
    struct FetchedTile { std::string key; std::vector<uint8_t> bytes; bool ok = false; };
    std::vector<FetchedTile> mapTileFetched_;
    void experiments(float x, float &y, float w);
    // Experiments > Blur call trace: the last trace, and when to ask for it
    // again (0: not waiting).
    void blurTraceCard(float x, float &y, float w);
    BlurTrace blurTrace_;
    uint64_t blurTraceAt_ = 0;
    void copyBlurTrace() const;
    bool blurTraceCalls_ = false;  // the call list shown instead of the groups
    // Input > IME (pages/ime.cpp): autocorrect, suggested words with the
    // agy review, the dictionary (search and add boxes), vocabulary.
    void ime(float x, float &y, float w);
    bool imeEvent(const kit::Event &e);
    // System > Language & Region (pages/language.cpp)
    void languagePage(float x, float &y, float w);
    bool languageEvent(const kit::Event &e);
    // System > Date & Time (pages/time.cpp)
    void timePage(float x, float &y, float w);
    bool timeEvent(const kit::Event &e);
    void timeRefresh();
    void timeRunAsync(const std::string &method, const std::string &strArg, bool boolArg, bool isTz);
    // Input > Mouse & touchpad (pages/pointer.cpp): the core's input prefs.
    void pointer(float x, float &y, float w);
    bool pointerEvent(const kit::Event &e);
    double pointerPref(const std::string &key) const;
    kit::SliderRange pointerSliderRange(const std::string &key) const;
    void setPointerPref(const std::string &key, double value);
    void dragPointerSlider(const std::string &key, const kit::Event &e);
    void refreshPointerPrefs();
    // Input > Keyboard (pages/keys.cpp): shortcuts.conf, the setter popout.
    void keys(float x, float &y, float w);
    void keysOverlay();
    bool keysEvent(const kit::Event &e);
    void refreshShortcuts();
    void openKeySetter(int index, bool remap);
    void closeKeySetter();
    void startKeyListening();
    void stopKeyListening();
    void keyCaptureInput();
    int shortcutClash(uint32_t mods, uint32_t sym, int except) const;
    bool writeShortcuts(std::vector<stillwater::shortcuts::Binding> list);
    void battery(float x, float &y, float w);
    // Battery's Scaphandre part (pages/battery.cpp): tracking, the drain now,
    // the history chart, apps. From myshell-settingsd's energy service.
    void batteryEnergy(float x, float &y, float w);
    void energyHistoryChart(kit::Box b, int binMinutes);
    bool batteryEvent(const kit::Event &e);
    void requestBatteryHistory();
    void batteryEstimate(float x, float &y, float w);
    // The Estimate's manual sliders: dragging edits a copy, the release sends it.
    void dragEnergySlider(const std::string &key, const kit::Event &e, bool commit);
    // Automation > Setting timers (pages/timers.cpp): running timers, a new
    // timer or schedule, the schedules. Backed by myshell-settingsd.
    void timers(float x, float &y, float w);
    void openTimerEditor(const std::string &key);
    bool timerEvent(const kit::Event &e);
    void sound(float x, float &y, float w);
    bool soundEvent(const kit::Event &e);
    // Sound follows windows: the shell's (myshell-wm.sock GET_SPATIAL), asked again while the page shows.
    void soundWindows(float x, float &y, float w);
    void soundEngines(float x, float &y, float w);
    void refreshSpatial() { spatialAsk("GET_SPATIAL"); }
    void spatialAsk(const std::string &line);
    bool soundSlider(const kit::Event &e, bool commit);
    void player(float x, float &y, float w);
    void startup(float x, float &y, float w);
    void lockPage(float x, float &y, float w);  // Settings > Lock screen (pages/lock.cpp)
    bool lockEvent(const kit::Event &e);
    void fingerprintSection(float x, float &y, float w);  // Settings > Lock screen > Fingerprint (pages/lock.cpp)
    bool fingerprintEvent(const kit::Event &e);
    void fingerprintTake();                               // fpWorker_'s events (its fd in run()'s poll)
    void fingerprintHelp(float x, float &y, float w);     // where it works, trouble with the reader
    bool pkexecStart(const std::vector<std::string> &argv, std::string &error);  // one at a time: fpPamPid_
    void fingerprintPamRun(bool on);                      // pkexec the tool that turns pam_fprintd on/off
    void fingerprintPamDone();                            // its pidfd in run()'s poll
    void lockReturnToGdm();                               // the older compositor account's session only
    // pages/signin.cpp: Privacy & security > Login screen.
    struct SigninState {
        bool asked = false, known = false, boots = false, apart = false;  // known: the setup tool answered
        std::string tool, manager, missing, running = "no";               // running: no | try | boot
    } signin_;
    bool signinStale_ = false;    // a command runs in the terminal
    void signinQuery();
    void signinTerminal();
    void signinPage(float x, float &y, float w);
    bool signinEvent(const kit::Event &e);
    void lockQuery();
    void lockLooks(float x, float &y, float w);
    void lockUse(const std::string &id);
    // pages/style.cpp: which style the controls are drawn in (ui/style.hpp).
    struct StyleShown {
        stillwater::ui::style::Found found;
        stillwater::ui::Theme theme;  // ours in that style, for its samples
    };
    struct StyleTry { bool icon = true, week = false, on = true, chip = true; };
    std::vector<StyleShown> styles_;
    std::map<std::string, StyleTry> styleTry_;
    std::string styleNow_;
    bool stylesRead_ = false;
    std::optional<stillwater::ui::Theme> stylesOf_;  // what `styles_`' themes were made from
    bool styleRefresh();
    void styleAsk(const std::string &id);
    void styleSamples(const std::string &id, const stillwater::ui::Theme &theme, float x, float cy, float right);
    void styleCard(float x, float &y, float w);
    bool styleEvent(const kit::Event &e);
    void options(float x, float &y, float w);
    void calendars(float x, float &y, float w);
    // pages/capture.cpp: Screen capture (GET_CAPTURE, SET_CAPTURE_APPS, STOP_SHARING).
    struct CaptureState {
        bool reached = false;
        std::string portal, error;
        std::vector<std::string> apps, shares, capturing, controlling;
        bool operator==(const CaptureState &) const = default;
    };
    static CaptureState parseCaptureState(const std::string &got);
    void capturePage(float x, float &y, float w);
    void refreshCapture();
    bool captureEvent(const kit::Event &e);
    // pages/permissions.cpp: App permissions (xdg-desktop-portal's permission store).
    struct PermissionsState {
        struct Entry {
            std::string table, id, app, name;
            std::vector<std::string> values;
            bool operator==(const Entry &) const = default;
        };
        enum class Answer { Yes, No, Other };
        static Answer answer(const Entry &e);
        std::vector<Entry> entries;
        std::string error;
        bool operator==(const PermissionsState &) const = default;
    };
    void permissionsPage(float x, float &y, float w);
    void refreshPermissions();
    bool permissionsEvent(const kit::Event &e);
    // pages/screen_time.cpp: Apps & accounts > Screen time.
    void screenTime(float x, float &y, float w);
    bool screenTimeEvent(const kit::Event &e);
    void refreshScreenTime();
    // pages/disk_cleanup.cpp: System > Disk cleanup + shared CLI agent selector.
    void diskCleanup(float x, float &y, float w);
    bool diskCleanupEvent(const kit::Event &e);
    void cliAgentCard(float x, float &y, float w);
    bool cliAgentEvent(const kit::Event &e);
    const stillwater::svc::CleanupSnapshot &cleanupView();
    void assignWorkspaces(float x, float &y, float w);
    bool assignWorkspacesEvent(const kit::Event &e);
    void refreshWorkspaceAssignments();
    void refreshRunningWindows();  // GET_WINDOWS -> wsRunningWindows_ (and the app catalog's poll)
    // pages/app_menus.cpp: Automation > App menus.
    // pages/agent.cpp: Automation > Agent, the agent's model.
    void agentPage(float x, float &y, float w);
    bool agentEvent(const kit::Event &e);
    void agentShown();
    void agentHistory(float x, float &y, float w);
    void agentPastRefresh();  // looked at every 2 s while the page shows: a task may be going on
    void agentSave();
    void agentDone();
    void agentRun(const std::string &what, std::string key = {});  // "has", "save", "forget", "check"
    struct AgentState {
        struct Job {
            std::string what, said;
            int rc = 0;
            bool hasKey = false;
            std::atomic<bool> done{false};
        };
        stillwater::agent_model::Config cfg;
        std::string claude, note, what;
        bool hasKey = false, busy = false, ok = false, edited = false, draft = false;
        std::shared_ptr<Job> job;
        // The history: every task without its steps; the open one with them.
        std::vector<stillwater::agent_history::Task> past;
        stillwater::agent_history::Task open;
        std::set<size_t> read;  // of the open one's steps: those whose text is shown
        std::string stamp;
        bool all = false, clear = false;
        float cardH = 0;
    } agent_;
    kit::LineEdit agentName_, agentUrl_, agentModel_, agentKey_;  // focus 26, 20, 21, 22
    kit::Box agentNameBox_, agentUrlBox_, agentModelBox_, agentKeyBox_;
    void accessibilityPage(float x, float &y, float w);  // pages/accessibility.cpp
    bool accessibilityEvent(const kit::Event &e);
    // pages/speech.cpp: Input > Speech, reading out and dictation.
    void speechPage(float x, float &y, float w);
    bool speechEvent(const kit::Event &e);
    bool speechSlider(const kit::Event &e, bool commit);
    void speechShown();
    void speechVoices();
    void speechDone();
    bool speechSave(const stillwater::speech::Config &c);
    struct SpeechState {
        struct Job {
            std::vector<std::string> voices;
            std::atomic<bool> done{false};
        };
        stillwater::speech::Config cfg;
        bool installed = false, open = false, asked = false;
        std::vector<std::string> voices;  // of our language
        std::shared_ptr<Job> job;
    } speech_;
    std::unique_ptr<stillwater::speech::Speaker> speaker_;  // "Try it"
    kit::LineEdit speechEngine_, speechModel_, speechLanguage_;  // focus 23, 24, 25
    kit::Box speechEngineBox_, speechModelBox_, speechLanguageBox_;
    void appMenusPage(float x, float &y, float w);
    bool appMenusEvent(const kit::Event &e);
    stillwater::svc::AppAutomationConfig appAutomation_;
    stillwater::svc::InternalMenuClient wmMenu_;
    stillwater::svc::InternalMenuState buildInternalMenuState() const;
    void runInternalMenuAction(const std::string &id);  // [AppAutomation] in TelemetryService.conf
    void saveWorkspaceAssignmentsNow();
    void pluginsPage(float x, float &y, float w);
    bool pluginsEvent(const kit::Event &e);
    // Plugin packages (pages/packages.cpp, docs/plugins.md phase 5): the installed list, one plugin's
    // details, its schema pages ("pkg-<id>-<page>").
    struct PkgPage { std::string pkg; stillwater::plugins::PageDecl decl; };
    void pkgRefresh(bool force);  // re-reads packages, the enabled list, the status; (un)registers pages
    const stillwater::plugins::Package *pkgFind(const std::string &id) const;
    stillwater::plugins::SettingsStore *pkgStore(const std::string &id);
    void pkgSetEnabled(const std::string &id, bool on, uint32_t perms);
    std::optional<stillwater::plugins::Value> pkgValue(const std::string &id, const stillwater::plugins::SettingDecl &d);
    void pkgStoreValue(const std::string &id, const std::string &key, const stillwater::plugins::Value &v);
    std::string pkgStateText(const stillwater::plugins::Package &p) const;
    void pkgList(float x, float &y, float w);
    void pkgDetailPage(float x, float &y, float w);
    void pkgSchemaPage(float x, float &y, float w);
    void pkgSettings(const stillwater::plugins::Package &p, float x, float &y, float w);
    void pkgCredits(const stillwater::plugins::Manifest &m, float x, float &y, float w);
    bool pkgCreditEvent(const std::string &tail);
    void pkgDownloads(const stillwater::plugins::Manifest &m, float x, float &y, float w);
    bool pkgDownloadEvent(const std::string &what, const std::string &tail);  // what: get, cancel, remove, source, license
    void pkgFetched();  // fetch_ got further, or ended (pickerFd_)
    bool pkgEvent(const kit::Event &e);
    bool pkgSlider(const kit::Event &e, bool commit);
    bool pkgTextPress(const kit::Event &e);
    void pkgTextCommit();
    std::vector<stillwater::plugins::Package> pkgs_;
    stillwater::plugins::EnabledList pkgEnabled_;
    std::map<std::string, stillwater::plugins::PluginStatus> pkgStatus_;
    std::map<std::string, PkgPage> pkgPages_;  // by page id
    std::map<std::string, std::unique_ptr<stillwater::plugins::SettingsStore>> pkgSettings_;  // by package id
    std::map<std::string, double> pkgDrag_;  // "<id>/<key>": a slider's value while dragged
    std::string pkgStamp_;
    std::unique_ptr<stillwater::plugins::Fetch> fetch_;  // the download that runs: one at a time
    std::map<std::string, std::string> fetchFailed_;     // "<package>/<download>": why the last try did
    std::string pkgDetail_;   // the plugin whose details the Plugins page shows ("" the list)
    std::string pkgConsent_;  // the plugin whose permissions are being asked
    std::string pkgConfirm_;  // "clear/<id>" | "remove/<id>": the second click does it
    kit::LineEdit pkgEdit_;   // focus 11: a plugin's text setting
    std::string pkgEditKey_;  // "<id>/<key>"
    kit::Box pkgEditBox_;
    void trayPage(float x, float &y, float w);  // Desktop > Tray icons
    void notificationsPage(float x, float &y, float w);  // System > Notifications
    void glassSurfaces(float x, float &y, float w);  // Windows > Blur & glass > Surface transparency
    bool trayEvent(const kit::Event &e);
    bool notificationsEvent(const kit::Event &e);
    stillwater::svc::TrayStore trayStore_;
    stillwater::svc::NotifyStore notifyStore_{stillwater::svc::NotifyStore::defaultDataDir(),
                                            stillwater::svc::NotifyStore::defaultIniPath()};
    void desktop(float x, float &y, float w);
    void loadDesktopConfig();
    void saveDesktopConfig();
    void desktopSlider(const std::string &tail, const kit::Event &e);
    bool desktopClick(const kit::Event &e);
    void desktopPageShown(bool shown);
    void refreshDesktopWm();
    void desktopIcons(float x, float &y, float w);
    void desktopWindows(float x, float &y, float w);  // Desktop > Window arrangement
    void desktopDock(float x, float &y, float w);
    void barShortcuts(float x, float &y, float w);  // Desktop > Bar shortcuts (pages/packages.cpp)
    void setBarPin(const std::string &id, bool pinned);
    void statusIcons(float x, float &y, float w);
    void desktopOsd(float x, float &y, float w);
    void desktopStepCard(int kind, float x, float &y, float w);
    void desktopSendOsdPlace();
    int desktopOsdMaxOffset() const;
    int desktopOsdOffset() const;
    void addCalendarFeed();
    void toggleCalendarFeed(int id);
    void removeCalendarFeed(int id);
    void drawPlayerBanner(float x, float &y, float w, bool dirty, const std::string &suffix);
    stillwater::video::PrefMap playerShown() const;
    bool playerDirty() const;
    void section(const std::string &id, const std::string &title, float x, float &y, float w);
    void card(kit::Box);
    void row(const std::string &id, const std::string &title, const std::string &subtitle, const std::string &icon, float x, float &y, float w, const std::string &trailing = "");
    void floating(kit::Box, stillwater::ui::Rgba fill, float alpha = 1, float fillAlpha = .72f);
    void highlighted(const std::string &, float x, float y, float maxW, kit::Font, stillwater::ui::Rgba base);
    void preedit(kit::Box, const kit::LineEdit &, bool masked);
    void navigate(const std::string &, bool record = true);
    void history(int delta);
    void jump(const std::string &section);
    void onMotion(double x, double y, bool fromPointer);
    void onButton(uint32_t, bool, uint32_t serial);
    void event(const kit::Event &);
    void key(uint32_t sym, uint32_t mods, const std::string &utf8);
    void scroll(double pixels, int value120, uint32_t source, bool stop);
    void updateStatus();
    void send(Command);
    void notify(Notice);
    void dismiss(uint64_t id = 0);
    void dismissNoticeTag(const std::string &tag);
    void expireNotices();
    void armNoticeTimer();
    float noticeTrayHeight() const;
    void focus(int);
    // The line being edited for a focus value: 1 search, 2 password,
    // 3 app id, 4 dictionary search, 5 dictionary add, 6 a shortcut's command.
    kit::LineEdit &editFor(int f);
    void syncText();
    void cursor();
    uint32_t edges() const;
    class PluginHostImpl;
    bool glass() const { return wl_.blur && theme_.glassWindows; }
    wl::Display wl_;
    wl::Egl egl_;
    wl::Input input_;
    kit::TouchHand touchHand_;
    bool touchDragging_ = false;
    void applyTouch(const kit::TouchHand::Out &actions);
    kit::TouchHand::Grab touchGrabAt(double x, double y) const;
    stillwater::svc::UiService service_;
    stillwater::svc::Status status_;
    NetUsage netUsage_;
    NetSnapshot net_;
    std::string dataRange_ = "1";
    ScreenUsage screenUsage_;
    std::string stRange_ = "day";
    int stOffset_ = 0;
    std::string stSelected_;
    bool stExpanded_ = false;
    kit::LineEdit stSearch_;
    kit::Box stSearchBox_;
    uint64_t nextScreenUsage_ = 0;
    std::unique_ptr<stillwater::svc::DiskCleanup> localCleanup_;
    stillwater::svc::CleanupSnapshot localCleanupSnap_;
    kit::LineEdit cleanupCmdEdit_;
    kit::Box cleanupCmdBox_;
    std::string cleanupRunningId_;
    int64_t cleanupFreeBefore_ = 0;
    std::map<std::string, sk_sp<SkImage>> appIcons_;
    stillwater::video::PlayerConfig playerSaved_;
    std::string playerDraftPreset_ = "balanced";
    stillwater::video::PrefMap playerDraftValues_;
    std::string playerNotice_;
    SettingsdClient settingsd_;
    std::optional<int> seenDark_;  // the compositor's flag as last followed (followCompositorDark)
    // The timer editor (one setting at a time; empty key: closed).
    std::string timerKey_;
    int timerValue_ = 0, timerForMin_ = 60, timerDays_ = 127, timerStartMin_ = 18 * 60;
    struct SpatialApp {
        std::string id, name, note;
        bool out = false, playing = false;
        bool operator==(const SpatialApp &) const = default;
    };
    struct SpatialState {
        bool there = false, speakers = false, headphones = false, installed = false;  // there: a shell that knows of it answered
        bool onHeadphones = false, follows = false;                                  // what is in use, and whether it is on there
        std::string fault;                                                           // why not on headphones
        std::string engine, engineNow, engineNote;                                   // the package chosen, the one in use, why it isn't the same
        std::vector<SpatialApp> apps;
        bool operator==(const SpatialState &) const = default;
    } spatial_;
    std::string soundDragId_;
    int soundDragValue_ = 0;
    bool timerRepeat_ = false;
    std::string timerSchedId_;  // editing this schedule (repeat mode)
    // Calendars page state
    CaptureState capture_;
    PermissionsState permissions_;
    kit::LineEdit captureEdit_;
    kit::Box captureBox_;
    std::string captureNote_;
    std::vector<CalendarFeed> calendarFeeds_;
    kit::LineEdit calendarName_, calendarUrl_;
    kit::LineEdit lockPin_, lockPw_;  // focus 9, 10
    kit::Box lockPinBox_, lockPwBox_;
    int lockPinSet_ = -1, autologin_ = -1;
    std::vector<stillwater::locktheme::Theme> lockThemes_;
    std::string lockTheme_;
    int64_t lockThemesAt_ = -1;
    bool lockQueried_ = false, lockNoteOk_ = false, gdmConfirm_ = false;
    bool lockGreeter_ = false;  // this session is MyShell's own account (the greeter), not a person's own login
    std::string lockNote_;
    // Fingerprint (fprintd, util/fprint.hpp): the reader, this user's prints, an enrollment.
    fprint::Worker fpWorker_;
    bool fpQueried_ = false, fpSwipe_ = false, fpPicking_ = false, fpScanning_ = false, fpMsgOk_ = false;
    int fpReader_ = -1;           // -1 asking, 0 none, 1 a reader
    int fpStages_ = 0, fpStage_ = 0;
    std::string fpName_, fpNone_, fpEnrolling_, fpConfirm_, fpMsg_, fpScanMsg_;
    std::vector<std::string> fpFingers_;
    FpPam fpPam_;                 // sudo/polkit's PAM stack (fingerprint_pam.hpp), read on entering the page
    pid_t fpPamPid_ = -1;         // pkexec running
    int fpPamFd_ = -1, fpPamOut_ = -1;  // its pidfd (-1: polled by waitpid), its output
    bool fpPamWant_ = false, fpPamMsgOk_ = false, fpHelp_ = false;
    std::string fpPamMsg_;
    bool calendarAddError_ = false;
    uint64_t calendarLoadedMs_ = 0;
    // Battery page state (energy)
    std::string batteryRange_ = "24h";       // 6h | 24h | 3d
    std::string batteryAppsView_ = "session"; // session | now
    uint64_t nextEnergyHistory_ = 0;          // ask for the history again (every minute while open)
    std::string energyDragKey_;               // a manual slider being dragged ("" none)
    double energyManualDraft_[4] = {1, 0, 0, 0};  // regulator, screen per %, panel, baseline
    // Desktop page state
    bool desktopShowIcons_ = true;
    bool desktopShowWidgets_ = true;
    float desktopWidgetOpacity_ = 1.f;
    bool appMenuCorner_ = true;  // [TopBar] appMenuCorner
    std::string desktopDragKey_;
    bool desktopLoaded_ = false;
    // Workspaces, Dock, OSD (the compositor's over myshell-wm.sock; the rest TelemetryService.conf)
    int dockWidth_ = 42;
    int sideIcon_ = 0;    // the side bar's app icons (px); 0: as below
    int islandIcon_ = 0;  // the islands' app icons (px); 0: an interface layer that doesn't know them
    std::string shellLayout_ = "sidebar";
    std::string sideStyle_ = "islands";  // the sidebar layout's look: islands | bar (SET_SIDEBAR_STYLE)
    std::string barEdge_ = "right";      // the sidebar bar's edge: right | left
    // Installed bar styles (GET_BAR_STYLES: the plugin's .so styles, not the built-ins) and the one
    // in force (EVENT:BAR_STYLE: a built-in's id while none is).
    struct BarStyleChoice {
        std::string id, title, description;
        std::string package, packageName;  // the plugin it comes from
        bool sealed = false;               // can't see the person's apps or theme (docs/plugins.md "Sealed bars")
        int thickness = 0, min = 16, max = 160;
        bool floats = false;               // it can: SET_BAR_STYLE_FLOAT
        bool flights = false;              // it draws windows' minimize and restore: SET_BAR_STYLE_SHRINK
    };
    std::vector<BarStyleChoice> barStylesInstalled_;
    int barStyleHeight_ = 0;  // the plugin style in force's height (EVENT:BAR_STYLE_HEIGHT; 0: none)
    bool barStyleShrink_ = false;  // windows shrink straight to their icon instead (EVENT:BAR_STYLE_SHRINK)
    bool barStyleFloat_ = false;  // and whether it floats (EVENT:BAR_STYLE_FLOAT)
    bool pluginBarInUse() const { return barStyle_.rfind("ext-", 0) == 0; }
    // Desktop > Bar (pages/desktop.cpp): every bar in a list, and under it a space for the one in use: the built-in's rows,
    // or a plugin's own page (plugUi_), or Settings' rows for it.
    void desktopBuiltinBar(float x, float &y, float w);
    void desktopPluginBar(const BarStyleChoice &s, float x, float &y, float w);
    // A package's own page (parts.settings) at x, y: false when it can't be shown (plugUiError_ says why).
    bool plugUi(const stillwater::plugins::Package &p, const std::string &page, float x, float &y, float w);
    std::unique_ptr<PluginUi> plugUi_;  // one at a time: gone once a frame doesn't show it
    bool plugUiFrame_ = false;          // it asked for a frame during the paint
    std::string plugUiKey_;             // what it is: the package, its version and file, the page
    std::string plugUiError_;           // why it can't be shown
    std::string barStyle_;
    int osdKey_ = 60, osdLeft_ = -1, screenW_ = 1920;
    bool osdAlignToKeys_ = false;  // [Osd] alignToKeys: above a Chromebook's keys, else centred
    bool osdPreviewWanted_ = false, osdPreviewOn_ = false;
    std::vector<std::pair<int, int>> osdSteps_[3];  // {upTo, step}
    int64_t desktopConfStamp_ = -1;
    std::vector<std::string> barPins_;  // [TopBar] quickPins, re-read with the rest of the file
    PowerIdleConfig powerIdle_, powerIdleSaved_;
    bool transferHold_ = true;
    KbdBacklightState kbdBacklight_;
    std::vector<stillwater::util::KbdBacklightDevice> kbdBacklights_;
    int kbdSavedPercent_ = 0;
    int kbdInotifyFd_ = -1;
    std::unique_ptr<SettingsHost> pluginHost_;
    PluginRegistry plugins_;
    SettingsPlugin *activePlugin_ = nullptr;
    std::string pluginDragId_;
    AppearanceConfig appearCfg_, appearSaved_;
    bool colorEditDark_ = false;
    std::string colorRole_ = "primary";
    std::string colorSurface_;
    float colorH_ = 0.f, colorS_ = 0.f, colorV_ = 0.f;
    std::string colorLoadedKey_;
    std::string appearDragKey_;
    std::string winDragKey_;
    int lensSent_[4] = {-1, -1, -1, -1};
    int64_t lensSentMs_ = 0;
    std::string displayDragKey_;
    DisplayConfig displayCfg_, displaySaved_;
    std::vector<MonitorInfo> monitors_;
    std::string selectedMonitor_;
    std::string virtualPreset_ = "1920x1080";
    int virtualRefreshMhz_ = 60000;
    // Brightness (pages/display.cpp): every monitor's, fetched on the page and
    // every so often while it shows (a probe's answer, the keys, the monitor's own menu).
    std::vector<MonitorBrightnessInfo> brightness_;
    int adaptiveBrightness_ = -1;  // the panel's adaptive brightness: -1 unknown
    uint64_t nextBrightness_ = 0;
    void refreshBrightness(bool askMonitors);
    // The screen turning with the machine (pages/rotation.cpp).
    RotationInfo rotation_;
    void refreshRotation();
    void rotationCard(float x, float &y, float w);
    bool rotationEvent(const std::string &id);
    void displayBrightness(float x, float &y, float w);
    // The monitors' arrangement (pages/display.cpp): the one being dragged,
    // where in it the pointer took it, and where it is now (layout px).
    std::string arrangeDrag_;
    float arrangeGrabX_ = 0, arrangeGrabY_ = 0;
    int arrangeX_ = 0, arrangeY_ = 0;
    bool arrangeMoved_ = false;
    void displayArrangement(float x, float &y, float w);
    static float displayWindowsHeight(const MonitorInfo &m, float w);
    void displayWindowsRow(const MonitorInfo &m, float x, float &y, float w);  // how many windows it tiles
    void commitArrangement();
    MonitorInfo *activeMonitor();
    const MonitorInfo *activeMonitor() const;
    bool bloomTabDark_ = false, bloomSavedDark_ = false, bloomPreviewActive_ = false;
    kit::LineEdit appIdEdit_;
    struct RunningWindowItem {
        uint64_t id = 0;
        std::string appId, title, detail;
        uint32_t pid = 0;
        uint32_t workspace = 0;
        uint32_t fixed = 0;
    };
    std::vector<stillwater::util::WorkspaceAssignment> wsAssignments_;
    bool wsAssignLoaded_ = false, wsAssignWmOnline_ = false;
    uint32_t wsAssignDraftWorkspace_ = 1;
    bool wsAssignDraftFirstOnly_ = false;
    std::string wsAssignDraftLabel_;
    kit::LineEdit wsAssignAppEdit_, wsAssignTitleEdit_;
    kit::Box wsAssignAppBox_, wsAssignTitleBox_;
    int wsAssignPickerTab_ = 0;
    uint32_t wsReserved_ = 0;  // util::reservedBit per reserved numbered workspace
    void saveWorkspaceReservedNow();
    void reservedWorkspacesCard(float x, float &y, float w);
    std::vector<RunningWindowItem> wsRunningWindows_;
    std::unique_ptr<stillwater::svc::Apps> wsApps_;
    ImeStore ime_;
    stillwater::plugins::LanguageConfig langCfg_;
    std::vector<stillwater::plugins::ResolvedInputSource> langSources_;
    std::vector<stillwater::plugins::ResolvedUiLanguage> uiLangs_;
    void langRefresh();
    std::string imeLang_;  // whose words the IME page shows ("en"); "" until chosen: the active input's
    std::vector<std::pair<std::string, stillwater::plugins::ResolvedInputSource>> imeLanguages();  // name, the input that stands for it
    void imeLanguageSync();
    void imeSharing(float x, float &y, float w);
    kit::LineEdit imeSearch_, imeAdd_;
    kit::Box imeSearchBox_, imeAddBox_;
    kit::LineEdit tzSearch_;
    kit::Box tzSearchBox_;
    bool timeInit_ = false;
    std::string tzCurrent_;
    bool ntpEnabled_ = false, ntpCan_ = false, ntpSynced_ = false;
    std::vector<std::string> tzAll_;
    bool tzBusy_ = false;
    std::string tzError_;
    std::mutex timeMu_;
    bool timeOpDone_ = false;
    std::string timeOpError_;
    kit::Box calendarNameBox_, calendarUrlBox_;
    std::string imeNote_;  // the last add's outcome under the add box
    bool imeNoteOk_ = false;
    size_t imeChromeIdx_ = 0;
    std::string imeChromeNote_;
    bool imeChromeOk_ = false;
    InputPrefs pointerPrefs_;
    GameKeys gameKeys_;  // Keyboard > Typing's games card (GET_GAME_KEYS)
    bool pointerReached_ = true;
    std::string pointerDragKey_;
    std::vector<stillwater::shortcuts::Binding> shortcuts_;
    KeySetter keySetter_;
    KeyCapture keyCapture_;
    kit::LineEdit keyCmd_;
    kit::Box keyCmdBox_;
    kit::Box appIdBox_;
    std::string wpCachedPath_[2];
    sk_sp<SkImage> wpImg_[2];
    int pickerFd_ = -1;
    std::thread pickerThread_;
    std::mutex pickerMutex_;
    struct PickerResult {
        bool dark = false;
        std::string path;
    };
    std::optional<PickerResult> pendingPickerResult_;
    std::vector<WallpaperPreset> wpPresets_;
    std::vector<CursorThemeInfo> cursorThemes_;
    std::map<std::string, sk_sp<SkImage>> cursorPreviews_;
    bool cursorThemesLoaded_ = false;
    std::string cursorDragKey_;
    std::map<std::string, sk_sp<SkImage>> wpThumbCache_;

    struct ThumbJob {
        std::string path;
        int targetW = 320;
        int targetH = 180;
    };
    struct ThumbResult {
        std::string key;
        sk_sp<SkImage> img;
    };
    std::mutex thumbMutex_;
    std::condition_variable thumbCv_;
    std::deque<ThumbJob> thumbQueue_;
    std::set<std::string> thumbPendingKeys_;
    std::vector<ThumbResult> thumbReady_;
    std::atomic<bool> thumbStop_{false};
    std::thread thumbThread_;
    stillwater::ui::Theme theme_;
    kit::Ui ui_;
    // The accessibility bus (access.cpp): what the window shows, and presses from there.
    std::unique_ptr<stillwater::ui::AccessWindow> access_;
    void accessStart();
    // Tab, F6 and the arrows through every control (kit/key_nav.hpp; access.cpp).
    std::unique_ptr<kit::KeyNav> nav_;
    void navStart();
    kit::FocusMap::Rules navRules() const;
    void bringIntoView(const kit::AccessNode &n, bool side);
    bool pairingTypes() const { const auto &r = status_.bluetooth.pairingRequest; return r.active && (r.kind == "pin" || r.kind == "passkey"); }
    std::string pairAsked_;  // the pairing request whose field was given the keyboard
    bool accessOwn(const stillwater::ui::AccessServer::Request &r, const kit::AccessNode &n);
    kit::FrameDamage frameDamage_;
    const Page *page_ = nullptr;
    std::vector<std::string> history_;
    size_t historyIndex_ = 0;
    std::map<std::string, bool> expanded_;
    std::map<std::string, float> sectionY_;
    std::string pendingSection_, passwordSsid_, preedit_, pairPath_, forgetPath_, forgetName_;
    std::string netCfgPath_, netCfgDevicePath_, netCfgError_, netForgetConfirm_, netFieldKey_;
    bool netCfgIsWifi_ = false;
    stillwater::svc::NetIpConfig netCfgDraft_;
    kit::LineEdit netFieldEdit_;
    std::map<std::string, kit::Box> netFieldBoxes_;
    uint64_t seenNetErrorSeq_ = 0;
    kit::LineEdit query_, password_;
    kit::Box passwordBox_;
    int focus_ = 0, searchIndex_ = 0;
    float scrollTarget_ = 0, scrollValue_ = 0, maxScroll_ = 0, contentH_ = 0;
    float sideScroll_ = 0, sideMax_ = 0, bottom_ = 12;
    float velocity_ = 0;
    float trayScroll_ = 0.f, trayMaxScroll_ = 0.f, trayY_ = 0.f;
    bool trayEntered_ = false;
    std::deque<std::pair<uint64_t, double>> samples_;
    NoticeQueue notices_;
    bool dirty_ = true, debug_ = false, readOnly_ = false, revealSearch_ = false;
    bool sidebarOpen_ = true, sidebarHover_ = false, sidebarSuppressHover_ = false;
    float sideOpacity() const { return theme_.sheetOpacity >= 0 ? theme_.sheetOpacity : 0.6f; }  // the sidebar's, over its glass
    float sidebarW_ = kSidebarFull, contentLeft_ = kSidebarFull;
    // Edge-strip rims (edge_rim.hpp) on the floating cards;
    // SETTINGS_RIM_BENCH=N adds N drifting cards over content that keeps
    // scrolling, and logs frame costs.
    EdgeRim rim_;
    int benchCards_ = 0, floatingN_ = 0;
    bool benchScroll_ = false;  // SETTINGS_BENCH_SCROLL=1, or any bench cards
    std::vector<double> benchCpu_, benchWall_, benchGap_;
    double benchLast_ = 0;
    void benchReport(double cpu, double wall);
    uint64_t lastPaint_ = 0, lastScroll_ = 0, lastClick_ = 0, nextTheme_ = 0, nextWifi_ = 0, nextBtPing_ = 0;
    int64_t themeStamp_ = 0;
    int caretFd_ = -1, noticeFd_ = -1;
    int termWakeFd_ = -1;
    std::shared_ptr<kit::Terminal> term_;
    bool termOpen_ = false;
    bool termTall_ = false;
    bool termFocus_ = false;
    kit::Box termGrid_{};
    kit::Box termDock_{};
    double px_ = 0, py_ = 0;
};
}
