// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: compact, Per-Monitor-V2 aware, Mica backdrop, every action also in the menus.
//
//   Release card     what the source offers, the install folder, progress and the main buttons
//   This PC          Windows version, Virtual Machine Platform, developer mode, the WSA package
//   Components       every part of the release with its size and whether it is up to date
//   Log              expandable, timestamped
//   Apps panel       a card beside the others at the right, the window grows for it: the Android apps (gui/AppsPanel.h)
#pragma once
#include "core/Install.h"
#include "core/Manifest.h"
#include "core/Release.h"
#include "core/System.h"
#include "gui/Accessibility.h"
#include "gui/AppsPanel.h"
#include "gui/Menus.h"
#include "gui/Theme.h"
#include "gui/Tooltip.h"
#include "gui/Widgets.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <ShObjIdl.h>
#include <shellapi.h>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace WN::Ui {

class MainWindow : private Access::Content {
public:
    explicit MainWindow(HINSTANCE instance);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // true: the window is up; false: another WSA-Next window was brought forward instead;
    // error: why the window could not be created.
    Result<bool> Create(int showCommand);
    int Run();  // message loop

private:
    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT, WPARAM, LPARAM);

    // Construction / layout / painting (MainWindow.cpp, MainWindowLayout.cpp)
    void OnCreate();
    void Layout();
    void Paint();
    void PaintReleaseCard(Canvas& c);
    void PaintSystemCard(Canvas& c);
    void PaintComponentsCard(Canvas& c);
    // What the cards show, for painting and for screen readers.
    enum class RowMark { Ok, Todo, Bad, Alert, Wait };  // Alert: the user has to act outside Windows (red "!")
    struct SystemRow {
        UINT label;
        std::wstring value;
        RowMark mark;
        std::wstring note;  // what the installation will change, right of the label
    };
    [[nodiscard]] std::vector<SystemRow> SystemRows() const;
    [[nodiscard]] std::wstring InstalledText() const;
    [[nodiscard]] std::wstring MetaText() const;
    [[nodiscard]] std::wstring SummaryText() const;
    [[nodiscard]] UINT ComponentState(const Core::PlanItem& item) const;
    [[nodiscard]] float ContentHeight(bool withLog) const;  // DIP
    [[nodiscard]] float ButtonWidth() const;
    void SetLogVisible(bool visible, bool resizeWindow);
    void RestorePlacement(int showCommand);
    void KeepOnScreen();
    [[nodiscard]] float AppsWidth(float client) const;  // the apps panel's width in a client area this wide
    void FitApps(bool open);                           // the window grows for the apps panel, or shrinks back
    void SavePlacement();

    // Menus (MainWindowMenus.cpp)
    void BuildMenus();
    void BuildAccelerators();
    void ApplyMenuState(HMENU menu) const;
    void ShowContextMenu(HWND target, POINT screen);

    // State (MainWindowState.cpp)
    void Refresh(bool keepResult = false);  // reads Windows and the manifest on a worker thread
    void OnRefreshed(Core::SystemInfo system, std::optional<Core::Manifest> manifest, std::wstring error);
    void UpdatePlan();
    void UpdateControls();
    [[nodiscard]] bool Can(UINT command) const;
    void SetStatus(Level level, std::wstring text, bool announce = true);  // announce: read out to screen readers
    void StatusFromPlan();
    void Log(Level level, std::wstring text);
    void SetTaskbar(TBPFLAG state, int permille = 0);
    void StartAnimation();
    [[nodiscard]] std::wstring SourceKey() const;
    [[nodiscard]] std::wstring SourceUrl() const;
    [[nodiscard]] std::wstring SourceSummary() const;
    [[nodiscard]] std::wstring ComponentName(const Core::Component& c) const;

    // Commands (MainWindowCommands.cpp)
    void OnCommand(UINT id, UINT code, HWND control);
    void StartInstall();
    void OnInstallDone(bool ok, bool canceled, bool restart, const std::wstring& error);
    void Uninstall();
    void OnUninstallDone(bool ok, bool everything, bool restart, std::size_t leftovers, const std::wstring& error);
    void StopWsa();
    void OnStopDone(Guest::VmStop result);
    void BeginWork();  // busy state, progress animation, taskbar
    void BluetoothStart();
    void BluetoothStop();
    void BluetoothAutostart();
    void ToggleElevation();
    void ToggleElevationSu();
    void SetHelloRemember(std::uint32_t minutes, UINT choice);
    void BluetoothLog();
    void UpdateBluetoothRunning();  // on the host's change notification (and on activation)
    void LogBlockedDevices();       // Windows blocks WSA's microphone or camera: once in the log
    void RegisterWithGoogle();      // Google Play registration through the background host
    void UpdateApp();               // WSA-Next Setup of the newer version (core/Update.h)
    void ToggleMagisk();            // Magisk mode (core/Magisk.h)
    void OnMagiskDone(bool ok, bool canceled, const std::wstring& error, const std::wstring& version);
    void ToggleShareFolders();      // WSA's "Share user folders" (install/Package.h)
    void ToggleDeveloperMode();     // WSA's "Developer mode" (adb)
    void SetVmMemory(std::uint64_t bytes);  // WSA's VM memory, 0: its default
    void ToggleGraphics(bool vulkanForApps);  // OpenGL ES 3.1 / Vulkan for Android apps (experimental)
    void PickApk();                 // File > Install Android app
    void ImportKeymap();            // Android > Keys and mouse in games > Import a key map
    void EditAppsFolder();          // Android > Start menu folder for Android apps (#53)
    void AddWindowsFolder();        // Android > Windows folders in Android > Add a folder
    void FillWindowsFolders();      // that submenu, filled as it opens: one item per folder
    void OpenApk(const std::wstring& file);  // "WSA-Next.exe open-apk <file>" as a process of its own
    void DroppedFiles(HDROP drop);  // files dropped on the window
    void BackupData();              // File > Back up Android data
    void RestoreData();             // File > Restore Android data
    void DiscardPreviousData();     // File > Delete the data replaced by the last restore
    void OnBackupDone(bool ok, bool canceled, bool restore, const std::filesystem::path& folder, const std::wstring& error);
    void OnSetupDone(bool ok, bool canceled, const std::wstring& error);
    [[nodiscard]] bool ShowsGooglePlay() const;  // the "This PC" card has the Google Play row
    void SetSource(const std::wstring& key);
    void EditCustomSource();
    void ChangeFolder();
    void Launch();
    void WatchLaunch();       // WSA ran without a window: wait for Android to show one
    void EndLaunchWatch();
    void OnLaunchSilent();    // no window came: offer to restart Android
    void ShowCommandLineHelp();
    void ShowAbout();
    void SetLanguage(UINT command);
    void ApplyLanguage();
    void SetTheme(ThemeMode mode);  // View > Theme
    void ApplyTheme();              // after the palette changed
    void ToggleApps();              // the apps panel in or out
    [[nodiscard]] AppsPanel::Hooks AppsHooks();
    [[nodiscard]] std::wstring LanguageName(const std::wstring& code) const;

    // Screen readers (MainWindowAccess.cpp)
    void AccessElements(std::vector<Access::Element>& out) override;
    void AccessAction(int id, Access::Action action, const std::wstring& value) override;
    void DescribeButtons();  // what the buttons say besides their text: a state, a note
    void ButtonStateChanged(UINT id) const;  // a toggle or expander changed (Bluetooth, Apps, Log)
    void Announce(Level level, const std::wstring& text) const;
    void AnnounceProgress(const Core::Progress& p);
    [[nodiscard]] double ProgressPercent() const;  // -1: no value

    HINSTANCE m_instance;
    HWND m_hwnd = nullptr;
    HWND m_focusBefore = nullptr;  // the child that had the keyboard when the window was left
    Fonts m_fonts;
    Tooltip m_tips{m_fonts};  // the whole text of what the cards show cut short
    MenuBar m_menu{m_fonts};
    HMENU m_sourceMenu = nullptr, m_logMenu = nullptr, m_appMenu = nullptr, m_foldersMenu = nullptr;
    std::vector<std::wstring> m_folderItems;  // the folders of m_foldersMenu, by CmdWindowsFolderFirst + index
    std::vector<Text::Language> m_languages;
    AccelHandle m_accel;
    IconHandle m_icon, m_smallIcon;
    LogView m_log{m_fonts};
    AppsPanel m_apps{m_fonts, AppsHooks()};
    int m_appsWidth = 0;          // as laid out, 0 while the panel is closed
    int m_appsGrowth = 0;         // what the window grew by when the panel opened (0: it could not)
    RECT m_beforeApps{}, m_withApps{};  // the window before and after that: untouched, it goes back exactly
    std::unordered_map<UINT, ButtonLook> m_looks;
    ComPtr<ITaskbarList3> m_taskbar;
    UINT m_taskbarCreated = 0;
    Access::Window m_access;
    std::wstring m_spokenPhase;  // what screen readers were last told about the running job
    int m_spokenTenth = -1, m_spokenPercent = -1;

    // Layout (client pixels)
    D2D1_RECT_F m_releaseCard{}, m_systemCard{}, m_componentsCard{}, m_logCard{};
    D2D1_RECT_F m_titleRect{}, m_metaRect{}, m_rowSource{}, m_rowFolder{}, m_rowDownload{}, m_progressRect{}, m_statusRect{};
    float m_registerWidth = 0;  // the Google Play row's button, so its value text stops before it
    float m_labelWidth = 0;
    bool m_trackingMouse = false;

    // What is known
    std::optional<Core::SystemInfo> m_system;
    std::optional<Core::Manifest> m_manifest;
    std::wstring m_manifestError;
    std::filesystem::path m_folder;
    Core::InstalledState m_state;
    Core::Plan m_plan;
    bool m_refreshing = false;
    bool m_virtualizationTold = false;  // the BIOS/UEFI message was shown in this window

    // View state
    bool m_logVisible = false, m_closing = false;
    std::size_t m_unread = 0;
    Level m_statusLevel = Level::Info;
    std::wstring m_status;

    // Installation
    bool m_busy = false;
    Core::Progress m_progress;
    float m_shown = 0;  // animated bar position 0..1
    bool m_failed = false, m_finished = false;
    // Bluetooth for Android (src/bluetooth): adapter, background bridge, start with Windows
    std::uint64_t m_btAdapter = 0;
    bool m_btKnown = false, m_btRunning = false, m_btConnected = false, m_btAutostart = false;
    Core::Release::State m_release = Core::Release::State::Unknown;  // the host's check of the installed release
    bool m_googleRegistered = false;  // Google Play: an ID was registered from this PC (host/Registration.cpp)
    bool m_googleWaiting = false;     // asked to register while Android had not handed over the ID yet
    bool m_deviceBlocked[2]{};        // microphone, camera: said in the log as blocked by Windows
    std::wstring m_appUpdate;         // a newer WSA-Next the source offers, "" = none
    bool m_magiskRestart = false;     // Magisk mode changed: restart Android once Android confirms it
    bool m_relaunchAfterStop = false; // a setting Android reads at its start changed: open it again after the stop
    bool m_launchAfterStop = false;   // Android did not answer a Launch: Launch again after the stop
    HWINEVENTHOOK m_launchWatch = nullptr;  // EVENT_OBJECT_SHOW while a Launch is watched
    KernelHandle m_hostChanged;  // kHostChangedEvent
    HANDLE m_hostWait = nullptr;  // its thread-pool wait

    bool m_removing = false;        // the running job is an uninstallation
    bool m_forgetSettings = false;  // "Remove everything" deleted the settings: do not write them again
    ULONGLONG m_animStart = 0;
    std::jthread m_worker;
};

}  // namespace WN::Ui
