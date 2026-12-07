// WSA-Next © 2026 Marek Wesołowski - wesmar
// The apps panel: a card beside the others, at the window's right (the window grows for it), lists the
// Android apps - the ones the user installed (green) apart from those that came with Android
// (blue). Launch, uninstall, clear data, the app's Google Play page, a desktop shortcut, the
// package name; Android apps dropped on the panel (or chosen from its drop area) install.
//
// The list needs no running Android: WSA's Start menu entries name every app with a launcher
// entry, and the icons are WSA's own (LocalState\<package>.png). Which apps the user installed is
// asked from an Android that runs - never started for the panel - and kept, so a look without
// Android shows the same split. Typing filters the list; Enter launches, Delete uninstalls, Esc
// clears the filter or closes the panel.
#pragma once
#include "gui/Theme.h"
#include "gui/Tooltip.h"
#include "gui/Widgets.h"
#include "support/Common.h"
#include <Windows.h>
#include <shellapi.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct IWICImagingFactory;

namespace WN::Ui {

// An Android app's icon, `px` square, premultiplied BGRA: WSA's own (`png`, extracted from Android),
// else icon `index` of `other` (its shortcut's icon file). Empty when neither loads.
std::vector<std::uint8_t> AndroidAppIcon(IWICImagingFactory* wic, const std::filesystem::path& png, const std::filesystem::path& other,
                                         int index, int px);

enum class AppAction { Launch, Uninstall, ClearData, Store, Shortcut, CopyName, Refresh };

class AppsPanel : private Access::Content {
public:
    struct Hooks {
        std::function<void(Level, const std::wstring&)> log;  // into the window's log and status line
        std::function<void()> pick;                           // the window's "Install Android app" dialog
        std::function<void(HDROP)> dropped;                   // files dropped on the panel install as on the window
        std::function<void(POINT screen)> menu;               // the window's context menu for the selected app
        std::function<void(bool open)> toggled;               // the panel opened or closed
    };

    AppsPanel(const Fonts& fonts, Hooks hooks);
    ~AppsPanel();
    AppsPanel(const AppsPanel&) = delete;
    AppsPanel& operator=(const AppsPanel&) = delete;

    HWND Create(HWND parent, int id);
    [[nodiscard]] HWND hwnd() const noexcept { return m_hwnd; }

    [[nodiscard]] bool IsOpen() const noexcept { return m_open; }
    void Open(bool open);          // shows it (and reads the apps) or hides it
    void Place(const RECT& area);  // where it stands in the parent while open
    void Reload();                      // reads the apps again (Android started, an app installed)
    void Relayout();                    // DPI, language or theme changed

    [[nodiscard]] bool Can(AppAction action) const;  // for the selected app
    void Run(AppAction action);

private:
    struct App {
        std::wstring package, label;
        std::filesystem::path shortcut;  // WSA's Start menu entry, empty = no launcher entry
        bool user = false;               // installed by the user: can be uninstalled
        std::vector<std::uint8_t> icon;  // premultiplied BGRA, iconPx square
        int iconPx = 0;                  // 0 = no icon
        std::wstring busy;               // an action in progress ("Uninstalling…")
    };
    struct Loaded;  // a load's result, from its worker
    struct Row {
        int section = -1;      // >= 0: a section's header (0 the user's, 1 Android's, 2 not known which)
        std::size_t app = 0;   // the app; for a header, how many apps the section shows
        float top = 0, height = 0;
    };
    enum class Hit { None, Row, Launch, Uninstall, More, Refresh, Close, Search, Drop };
    struct HitResult {
        Hit what = Hit::None;
        std::size_t row = 0;
    };

    static LRESULT CALLBACK Proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT, WPARAM, LPARAM);

    // The apps
    void Load();
    void OnLoaded(std::unique_ptr<Loaded> loaded);
    [[nodiscard]] bool Matches(const App& app) const;
    void BuildRows();
    [[nodiscard]] const App* Selected() const;
    void Select(std::ptrdiff_t index, bool ensureVisible);
    void Move(int steps);
    void FilterChanged();
    void Paste();
    void Manage(bool uninstall);
    void OnManaged(const std::wstring& package, bool uninstall, bool ok, const std::wstring& text);

    // Layout and painting
    [[nodiscard]] std::wstring NoteText() const;
    void LayoutParts();
    [[nodiscard]] RECT ListRect() const;
    [[nodiscard]] float RowTop(std::size_t index) const;
    [[nodiscard]] D2D1_RECT_F ActionRect(float rowTop, float rowHeight, int slot) const;  // slot 0 = rightmost
    [[nodiscard]] HitResult HitTest(POINT p) const;
    void Paint();
    void PaintRow(Canvas& c, std::size_t index);

    // Screen readers: the header, the search field, the list with its sections, the drop area.
    void AccessElements(std::vector<Access::Element>& out) override;
    int AccessFocus() override;
    void AccessAction(int id, Access::Action action, const std::wstring& value) override;
    [[nodiscard]] std::vector<int> AppIds() const;               // each app's id, from its package
    [[nodiscard]] std::ptrdiff_t RowOfApp(std::size_t app) const;  // -1: filtered out
    void ShowMenu(std::size_t row);                               // the app's menu at its "More" button

    const Fonts& m_fonts;
    Tooltip m_tips{m_fonts};  // package names and labels cut short
    Hooks m_hooks;
    HWND m_hwnd = nullptr, m_parent = nullptr;
    RECT m_area{};  // where it stands while open (parent client coordinates)
    bool m_open = false;

    std::vector<App> m_apps;  // sorted by label
    std::vector<Row> m_rows;  // what the list shows: sections and the apps matching the filter
    bool m_loading = false, m_loaded = false;
    bool m_reloadPending = false;  // asked again while a load ran
    bool m_managing = false;       // an uninstallation or a data clearing runs (one at a time)
    bool m_live = false;           // the split comes from Android now (else from the last time, or none)
    bool m_known = false;          // the split is known at all
    int m_iconPx = 0;
    std::uint64_t m_generation = 0;  // results of an older load are dropped
    std::jthread m_loader, m_manager;

    std::wstring m_filter;
    bool m_focused = false;
    std::ptrdiff_t m_selected = -1;  // index into m_rows (an app's row)
    HitResult m_hot;
    bool m_tracking = false;
    Scroller m_scroll;

    // Parts, client coordinates
    D2D1_RECT_F m_header{}, m_refresh{}, m_close{}, m_search{}, m_note{}, m_list{}, m_drop{};
    Access::Window m_access;
};

}  // namespace WN::Ui
