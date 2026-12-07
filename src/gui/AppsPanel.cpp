// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "gui/AppsPanel.h"
#include "apk/Transfer.h"
#include "gui/Dialogs.h"
#include "install/Package.h"
#include "support/Browser.h"
#include "support/Config.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <ShlObj.h>
#include <wincodec.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <tuple>
#include <unordered_set>

#pragma comment(lib, "windowscodecs.lib")

namespace WN::Ui {
namespace fs = std::filesystem;
namespace {

constexpr wchar_t kClass[] = L"WSANext.AppsPanel";
constexpr UINT WM_APPS_LOADED = WM_APP + 40;   // lParam: AppsPanel::Loaded*
constexpr UINT WM_APPS_MANAGED = WM_APP + 41;  // lParam: Managed*
constexpr ULONGLONG kSlideMs = 180;
constexpr std::size_t kMaxFilter = 40;
// The user's packages as an Android that ran listed them last ("\n" between): the split between the
// user's apps and Android's own when Android does not run.
constexpr wchar_t kUserAppsSetting[] = L"UserApps";

// Layout, DIP
constexpr float kPad = 16, kHeaderH = 56, kSearchH = 34, kSectionH = 34, kRowH = 52;
constexpr float kIcon = 32, kAction = 30, kDropH = 64, kCorner = 8;  // kCorner: the main window's cards

// Screen readers' element ids. An app: kAccApp + 4 * a slot from its package (the same app keeps
// its id when the list is read again), its buttons +1 open, +2 uninstall, +3 more.
enum : int { kAccHeading = 1, kAccRefresh, kAccClose, kAccSearch, kAccNote, kAccList, kAccEmpty, kAccDrop, kAccSection = 10 };
constexpr int kAccApp = 0x10000;

struct Managed {
    std::wstring package;
    bool uninstall = false, ok = false;
    std::wstring text;  // the package manager's message, or the error
};

template <class T>
void Post(HWND hwnd, UINT message, std::unique_ptr<T> payload) {
    if (PostMessageW(hwnd, message, 0, reinterpret_cast<LPARAM>(payload.get()))) (void)payload.release();
}

bool LabelLess(const std::wstring& a, const std::wstring& b) {
    return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.c_str(), -1, b.c_str(), -1, nullptr,
                           nullptr, 0) == CSTR_LESS_THAN;
}

bool ContainsText(const std::wstring& text, const std::wstring& part) {
    return FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | LINGUISTIC_IGNORECASE, text.c_str(), -1, part.c_str(), -1, nullptr,
                           nullptr, nullptr, 0) >= 0;
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &path))) return {};
    fs::path folder = path;
    CoTaskMemFree(path);
    return folder;
}

// Premultiplied BGRA, `px` square, from WIC's source (scaled after the conversion: no dark fringes).
std::vector<std::uint8_t> Pixels(IWICImagingFactory* wic, IWICBitmapSource* source, int px) {
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateFormatConverter(converter.GetAddressOf())) ||
        FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(wic->CreateBitmapScaler(scaler.GetAddressOf())) ||
        FAILED(scaler->Initialize(converter.Get(), static_cast<UINT>(px), static_cast<UINT>(px), WICBitmapInterpolationModeHighQualityCubic)))
        return {};
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(px) * static_cast<std::size_t>(px) * 4);
    if (FAILED(scaler->CopyPixels(nullptr, static_cast<UINT>(px) * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return {};
    return pixels;
}

}  // namespace

std::vector<std::uint8_t> AndroidAppIcon(IWICImagingFactory* wic, const fs::path& png, const fs::path& other, int index, int px) {
    std::error_code ec;
    if (fs::is_regular_file(png, ec)) {
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        if (SUCCEEDED(wic->CreateDecoderFromFilename(png.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf())) &&
            SUCCEEDED(decoder->GetFrame(0, frame.GetAddressOf())))
            if (auto pixels = Pixels(wic, frame.Get(), px); !pixels.empty()) return pixels;
    }
    if (other.empty()) return {};
    HICON icon = nullptr;
    if (SHDefExtractIconW(other.c_str(), index, 0, &icon, nullptr, MAKELONG(px, px)) != S_OK || !icon) return {};
    ComPtr<IWICBitmap> bitmap;
    std::vector<std::uint8_t> pixels;
    if (SUCCEEDED(wic->CreateBitmapFromHICON(icon, bitmap.GetAddressOf()))) pixels = Pixels(wic, bitmap.Get(), px);
    DestroyIcon(icon);
    return pixels;
}

struct AppsPanel::Loaded {
    std::uint64_t generation = 0;
    std::vector<App> apps;
    bool live = false, known = false;
};

AppsPanel::AppsPanel(const Fonts& fonts, Hooks hooks) : m_fonts(fonts), m_hooks(std::move(hooks)) {}

AppsPanel::~AppsPanel() {
    // The workers end at the stop (an Android request is cancelled); what they still post goes to a
    // window that is gone and is freed by Post.
    m_loader.request_stop();
    m_manager.request_stop();
}

HWND AppsPanel::Create(HWND parent, int id) {
    WNDCLASSEXW wc{sizeof wc};
    if (!GetClassInfoExW(GetModuleHandleW(nullptr), kClass, &wc)) {
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }
    m_parent = parent;
    m_hwnd = CreateWindowExW(0, kClass, Text::Get(IDS_APPS_TITLE).c_str(), WS_CHILD | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 0, 10, 10, parent,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), this);
    if (!m_hwnd) return nullptr;
    m_access.Attach(m_hwnd, *this);
    // Android apps dropped on the panel install as on the window (which runs elevated: the drop's
    // messages are let through as there).
    DragAcceptFiles(m_hwnd, TRUE);
    for (const UINT message : {static_cast<UINT>(WM_DROPFILES), static_cast<UINT>(WM_COPYDATA), 0x0049u /* WM_COPYGLOBALDATA */})
        ChangeWindowMessageFilterEx(m_hwnd, message, MSGFLT_ALLOW, nullptr);
    m_iconPx = m_fonts.S(static_cast<int>(kIcon));
    return m_hwnd;
}

LRESULT CALLBACK AppsPanel::Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    AppsPanel* self = nullptr;
    if (message == WM_NCCREATE) {
        self = static_cast<AppsPanel*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        self->m_hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<AppsPanel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self) self->m_hwnd = nullptr;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return self ? self->Handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Beside the cards
// ---------------------------------------------------------------------------
void AppsPanel::Place(const RECT& area) {
    m_area = area;
    if (m_hwnd && m_open)
        SetWindowPos(m_hwnd, HWND_TOP, area.left, area.top, area.right - area.left, area.bottom - area.top, SWP_NOACTIVATE);
}

void AppsPanel::Open(bool open) {
    if (!m_hwnd || open == m_open) return;
    m_open = open;
    if (open) {
        ShowWindow(m_hwnd, SW_SHOWNA);
        SetFocus(m_hwnd);  // typing filters at once
        Reload();
    } else {
        ShowWindow(m_hwnd, SW_HIDE);
    }
    if (m_hooks.toggled) m_hooks.toggled(open);  // the window makes room and places the panel (Place)
}

// ---------------------------------------------------------------------------
// The apps
// ---------------------------------------------------------------------------
void AppsPanel::Reload() {
    if (!m_hwnd) return;
    if (m_loading) {
        m_reloadPending = true;  // the running load may have started before the change
        return;
    }
    Load();
}

void AppsPanel::Load() {
    m_loading = true;
    m_reloadPending = false;
    const std::uint64_t generation = ++m_generation;
    const int px = m_iconPx;
    HWND hwnd = m_hwnd;
    if (m_loader.joinable()) m_loader.join();  // its result arrived already: it is ending
    m_loader = std::jthread([hwnd, generation, px](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        struct ComExit {
            HRESULT hr;
            ~ComExit() {
                if (SUCCEEDED(hr)) CoUninitialize();
            }
        } comExit{com};
        auto loaded = std::make_unique<Loaded>();
        loaded->generation = generation;
        auto launcher = Apk::LauncherApps();
        // Which apps are the user's: from an Android that runs now (not started for the panel),
        // else as it listed them the last time.
        std::vector<Apk::AppEntry> mine;
        if (auto live = Apk::ListApps(stop, false)) {
            loaded->live = loaded->known = true;
            Apk::ReconcileLauncherApps(launcher, stop);
            std::wstring keep;  // "<package>\t<label>" lines
            for (const auto& a : *live) keep += a.package + L'\t' + a.label + L'\n';
            Settings::Write(kUserAppsSetting, keep);
            mine = std::move(*live);
        } else if (Settings::Exists(kUserAppsSetting)) {
            loaded->known = true;
            const std::wstring kept = Settings::Read(kUserAppsSetting);
            for (std::size_t at = 0; at < kept.size();) {
                const std::size_t end = std::min(kept.find(L'\n', at), kept.size());
                const std::wstring line = kept.substr(at, end - at);
                const std::size_t tab = line.find(L'\t');
                if (!line.empty()) mine.push_back({line.substr(0, tab), 0, tab == std::wstring::npos ? std::wstring() : line.substr(tab + 1)});
                at = end + 1;
            }
        }
        if (stop.stop_requested()) return;
        auto isMine = [&](const std::wstring& package) {
            return std::ranges::any_of(mine, [&](const Apk::AppEntry& a) { return a.package == package; });
        };
        for (const auto& l : launcher) loaded->apps.push_back({l.package, l.label, l.shortcut, isMine(l.package)});
        // The user's apps without a launcher entry (a keyboard, a service) can still be removed.
        for (const auto& a : mine)
            if (std::ranges::none_of(loaded->apps, [&](const App& app) { return app.package == a.package; }))
                loaded->apps.push_back({a.package, a.label.empty() ? a.package : a.label, {}, true});
        std::ranges::sort(loaded->apps, [](const App& a, const App& b) { return LabelLess(a.label, b.label); });

        ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf())))) {
            const fs::path icons = KnownFolder(FOLDERID_LocalAppData) / L"Packages" / Config::kPackageFamily / L"LocalState";
            for (App& app : loaded->apps) {
                if (stop.stop_requested()) break;
                fs::path other;
                int index = 0;
                for (const auto& l : launcher)
                    if (l.package == app.package) {
                        other = l.icon;
                        index = l.iconIndex;
                    }
                app.icon = AndroidAppIcon(wic.Get(), icons / (app.package + L".png"), other, index, px);
                app.iconPx = app.icon.empty() ? 0 : px;
            }
        }
        wic.Reset();
        Post(hwnd, WM_APPS_LOADED, std::move(loaded));
    });
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void AppsPanel::OnLoaded(std::unique_ptr<Loaded> loaded) {
    m_loading = false;
    if (loaded->generation == m_generation) {
        const App* before = Selected();
        const std::wstring keep = before ? before->package : std::wstring();
        for (App& app : loaded->apps)  // an uninstallation in progress keeps showing
            for (const App& old : m_apps)
                if (old.package == app.package) app.busy = old.busy;
        m_apps = std::move(loaded->apps);
        m_live = loaded->live;
        m_known = loaded->known;
        m_loaded = true;
        LayoutParts();
        BuildRows();
        m_selected = -1;
        for (std::size_t i = 0; i < m_rows.size(); ++i)
            if (m_rows[i].section < 0 && (keep.empty() ? m_selected < 0 : m_apps[m_rows[i].app].package == keep))
                m_selected = static_cast<std::ptrdiff_t>(i);
        if (m_selected < 0) Move(1);
        InvalidateRect(m_hwnd, nullptr, FALSE);
    }
    if (m_reloadPending) Load();
}

bool AppsPanel::Matches(const App& app) const {
    return m_filter.empty() || ContainsText(app.label, m_filter) || ContainsText(app.package, m_filter);
}

void AppsPanel::BuildRows() {
    const auto& f = m_fonts;
    m_rows.clear();
    float y = 0;
    auto section = [&](int kind, auto&& belongs) {
        std::vector<std::size_t> items;
        for (std::size_t i = 0; i < m_apps.size(); ++i)
            if (belongs(m_apps[i]) && Matches(m_apps[i])) items.push_back(i);
        if (items.empty()) return;
        m_rows.push_back({kind, items.size(), y, f.F(kSectionH)});
        y += f.F(kSectionH);
        for (std::size_t i : items) {
            m_rows.push_back({-1, i, y, f.F(kRowH)});
            y += f.F(kRowH);
        }
    };
    if (m_known) {
        section(0, [](const App& a) { return a.user; });
        section(1, [](const App& a) { return !a.user; });
    } else {
        section(2, [](const App&) { return true; });
    }
    m_scroll.content = y + f.F(8);
    m_scroll.view = m_list.bottom - m_list.top;
    m_scroll.Clamp();
    if (m_selected >= static_cast<std::ptrdiff_t>(m_rows.size())) m_selected = -1;
    m_access.ChildrenChanged(kAccList);
}

const AppsPanel::App* AppsPanel::Selected() const {
    if (m_selected < 0 || m_selected >= static_cast<std::ptrdiff_t>(m_rows.size())) return nullptr;
    const Row& row = m_rows[static_cast<std::size_t>(m_selected)];
    return row.section < 0 ? &m_apps[row.app] : nullptr;
}

void AppsPanel::Select(std::ptrdiff_t index, bool ensureVisible) {
    if (index < 0 || index >= static_cast<std::ptrdiff_t>(m_rows.size()) || m_rows[static_cast<std::size_t>(index)].section >= 0) return;
    const bool changed = index != m_selected;
    m_selected = index;
    if (ensureVisible) {
        const Row& row = m_rows[static_cast<std::size_t>(index)];
        // The section's header comes along when its first app is selected.
        const bool first = index > 0 && m_rows[static_cast<std::size_t>(index - 1)].section >= 0;
        m_scroll.EnsureVisible(first ? row.top - m_fonts.F(kSectionH) : row.top, row.top + row.height);
    }
    InvalidateRect(m_hwnd, nullptr, FALSE);
    if (changed && Access::ClientsListening()) {
        m_access.Selected(AppIds()[m_rows[static_cast<std::size_t>(index)].app]);
        m_access.FocusChanged();
    }
}

// The selection `steps` apps down (negative: up), stopping at the ends.
void AppsPanel::Move(int steps) {
    std::ptrdiff_t at = m_selected;
    const std::ptrdiff_t count = static_cast<std::ptrdiff_t>(m_rows.size());
    const int direction = steps < 0 ? -1 : 1;
    if (at < 0) at = direction > 0 ? -1 : count;
    for (int left = std::abs(steps); left > 0;) {
        std::ptrdiff_t next = at + direction;
        while (next >= 0 && next < count && m_rows[static_cast<std::size_t>(next)].section >= 0) next += direction;
        if (next < 0 || next >= count) break;
        at = next;
        --left;
    }
    if (at >= 0 && at < count) Select(at, true);
}

void AppsPanel::FilterChanged() {
    BuildRows();
    m_scroll.offset = 0;
    m_selected = -1;
    Move(1);
    InvalidateRect(m_hwnd, nullptr, FALSE);
    if (m_selected < 0) {  // nothing matches: the focus is on the search field
        m_access.FocusChanged();
        if (m_loaded && !m_filter.empty()) m_access.Announce(Text::Format(IDS_APPS_NO_MATCH, m_filter), Access::Speech::Polite);
    }
}

void AppsPanel::Paste() {
    if (!OpenClipboard(m_hwnd)) return;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
            std::wstring line(text);
            GlobalUnlock(data);
            line = line.substr(0, line.find_first_of(L"\r\n"));
            for (wchar_t ch : line)
                if (ch >= 0x20 && m_filter.size() < kMaxFilter) m_filter += ch;
        }
    }
    CloseClipboard();
    FilterChanged();
}

void AppsPanel::Relayout() {
    if (!m_hwnd) return;
    const int px = m_fonts.S(static_cast<int>(kIcon));
    const bool icons = px != m_iconPx;
    m_iconPx = px;
    LayoutParts();
    BuildRows();
    SetWindowTextW(m_hwnd, Text::Get(IDS_APPS_TITLE).c_str());
    if (icons && m_loaded) Reload();  // the icons are scaled for the new DPI
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------
bool AppsPanel::Can(AppAction action) const {
    if (action == AppAction::Refresh) return !m_loading;
    const App* app = Selected();
    if (!app) return false;
    switch (action) {
    case AppAction::Launch: return !app->shortcut.empty() && app->busy.empty();
    case AppAction::Uninstall: return app->user && app->busy.empty() && !m_managing;
    case AppAction::ClearData: return app->busy.empty() && !m_managing;
    case AppAction::Shortcut: return !app->shortcut.empty();
    case AppAction::Store:
    case AppAction::CopyName: return true;
    default: return false;
    }
}

void AppsPanel::Run(AppAction action) {
    if (!Can(action)) return;
    if (action == AppAction::Refresh) {
        Reload();
        return;
    }
    const App& app = *Selected();
    const std::wstring package = app.package, label = app.label;
    auto log = [this](Level level, const std::wstring& text) {
        if (m_hooks.log) m_hooks.log(level, text);
    };
    switch (action) {
    case AppAction::Launch:
        log(Level::Info, Text::Format(IDS_LOG_APP_LAUNCH, label));
        if (auto r = Install::LaunchApp(package); !r) log(Level::Error, r.error());
        break;
    case AppAction::Uninstall: Manage(true); break;
    case AppAction::ClearData: Manage(false); break;
    case AppAction::Store:
        // Package names are letters, digits, '.' and '_': nothing to escape.
        OpenInBrowser(std::format(L"https://play.google.com/store/apps/details?id={}", package).c_str());
        break;
    case AppAction::Shortcut: {
        // A copy of WSA's own Start menu entry; "uninstall --all" removes it with the others.
        const fs::path desktop = KnownFolder(FOLDERID_Desktop);
        std::error_code ec;
        if (!desktop.empty()) fs::copy_file(app.shortcut, desktop / app.shortcut.filename(), fs::copy_options::overwrite_existing, ec);
        if (desktop.empty() || ec) log(Level::Error, ErrorText((desktop / app.shortcut.filename()).wstring(), static_cast<unsigned long>(ec.value())));
        else log(Level::Success, Text::Format(IDS_LOG_APP_SHORTCUT, label));
        break;
    }
    case AppAction::CopyName:
        if (CopyToClipboard(m_hwnd, package)) log(Level::Info, Text::Format(IDS_LOG_APP_COPIED, package));
        break;
    default: break;
    }
}

// Uninstalling an app or clearing its data, after a question, on a worker: Android is started for it
// when it does not run, as for "WSA-Next.exe uninstall-apk".
void AppsPanel::Manage(bool uninstall) {
    const App* app = Selected();
    if (!app || m_managing) return;
    const std::wstring package = app->package, label = app->label;  // the list may be read again meanwhile
    HWND owner = GetAncestor(m_hwnd, GA_ROOT);
    const bool yes = uninstall ? Confirm(owner, Text::Format(IDS_APPS_UNINSTALL_HEADING, label), Text::Format(IDS_APPS_UNINSTALL_TEXT, package),
                                         Text::Get(IDS_APPS_UNINSTALL_OK), true)
                               : Confirm(owner, Text::Format(IDS_APPS_CLEAR_HEADING, label), Text::Format(IDS_APPS_CLEAR_TEXT, package),
                                         Text::Get(IDS_APPS_CLEAR_OK), true);
    if (!yes || m_managing || !m_hwnd) return;
    for (App& a : m_apps)
        if (a.package == package) a.busy = Text::Get(uninstall ? IDS_APPS_UNINSTALLING : IDS_APPS_CLEARING);
    m_managing = true;
    InvalidateRect(m_hwnd, nullptr, FALSE);
    if (m_manager.joinable()) m_manager.join();  // the previous one reported already
    m_manager = std::jthread([hwnd = m_hwnd, package, uninstall](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = uninstall ? Apk::UninstallApp(package, stop) : Apk::ClearAppData(package, stop);
        auto done = std::make_unique<Managed>();
        done->package = package;
        done->uninstall = uninstall;
        done->ok = result.has_value();
        done->text = result ? *result : result.error();
        if (SUCCEEDED(com)) CoUninitialize();
        Post(hwnd, WM_APPS_MANAGED, std::move(done));
    });
}

void AppsPanel::OnManaged(const std::wstring& package, bool uninstall, bool ok, const std::wstring& text) {
    m_managing = false;
    std::wstring label = package;
    for (App& a : m_apps)
        if (a.package == package) {
            a.busy.clear();
            label = a.label;
        }
    if (m_hooks.log) {
        if (ok) m_hooks.log(Level::Success, Text::Format(uninstall ? IDS_LOG_APP_UNINSTALLED : IDS_LOG_APP_CLEARED, label));
        else m_hooks.log(Level::Error, Text::Format(uninstall ? IDS_LOG_APP_UNINSTALL_FAILED : IDS_LOG_APP_CLEAR_FAILED, label, text));
    }
    if (ok && uninstall) Reload();
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Layout and painting
// ---------------------------------------------------------------------------
std::wstring AppsPanel::NoteText() const {
    if (!m_loaded || m_live) return {};
    return Text::Get(m_known ? IDS_APPS_OFFLINE : IDS_APPS_UNKNOWN);
}

void AppsPanel::LayoutParts() {
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    const auto& f = m_fonts;
    const float W = static_cast<float>(rc.right), H = static_cast<float>(rc.bottom), p = f.F(kPad);
    m_header = {0, 0, W, f.F(kHeaderH)};
    const float b = f.F(32), by = (m_header.bottom - b) / 2 + f.F(2);
    m_close = {W - p + f.F(6) - b, by, W - p + f.F(6), by + b};
    m_refresh = {m_close.left - f.F(2) - b, by, m_close.left - f.F(2), by + b};
    m_search = {p, m_header.bottom, W - p, m_header.bottom + f.F(kSearchH)};
    float y = m_search.bottom;
    if (const std::wstring note = NoteText(); !note.empty()) {
        const float h = TextHeight(f, Font::Caption, note, W - 2 * p);
        m_note = {p, y + f.F(10), W - p, y + f.F(10) + h};
        y = m_note.bottom;
    } else {
        m_note = {p, y, W - p, y};
    }
    m_drop = {p, H - p - f.F(kDropH), W - p, H - p};
    m_list = {0, y + f.F(10), W, std::max(y + f.F(10), m_drop.top - f.F(10))};
    m_scroll.view = m_list.bottom - m_list.top;
    m_scroll.Clamp();
}

RECT AppsPanel::ListRect() const {
    return {static_cast<LONG>(m_list.left), static_cast<LONG>(m_list.top), static_cast<LONG>(m_list.right), static_cast<LONG>(m_list.bottom)};
}

float AppsPanel::RowTop(std::size_t index) const { return m_list.top + m_rows[index].top - m_scroll.offset; }

D2D1_RECT_F AppsPanel::ActionRect(float rowTop, float rowHeight, int slot) const {
    const auto& f = m_fonts;
    const float s = f.F(kAction), right = m_list.right - f.F(18) - static_cast<float>(slot) * (s + f.F(2)), mid = rowTop + rowHeight / 2;
    return {right - s, mid - s / 2, right, mid + s / 2};
}

AppsPanel::HitResult AppsPanel::HitTest(POINT p) const {
    const float x = static_cast<float>(p.x), y = static_cast<float>(p.y);
    auto in = [&](const D2D1_RECT_F& r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; };
    if (in(m_refresh)) return {Hit::Refresh};
    if (in(m_close)) return {Hit::Close};
    if (in(m_search)) return {Hit::Search};
    if (in(m_drop)) return {Hit::Drop};
    if (!in(m_list)) return {};
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
        const Row& row = m_rows[i];
        const float top = RowTop(i);
        if (y < top || y >= top + row.height) continue;
        if (row.section >= 0) return {};
        const App& app = m_apps[row.app];
        if (app.busy.empty()) {
            if (in(ActionRect(top, row.height, 0))) return {Hit::More, i};
            if (app.user && in(ActionRect(top, row.height, 1))) return {Hit::Uninstall, i};
            if (!app.shortcut.empty() && in(ActionRect(top, row.height, 2))) return {Hit::Launch, i};
        }
        return {Hit::Row, i};
    }
    return {};
}

void AppsPanel::PaintRow(Canvas& c, std::size_t index) {
    const auto& f = m_fonts;
    const Row& row = m_rows[index];
    const float y = RowTop(index), W = m_list.right;
    if (row.section >= 0) {
        const D2D1_COLOR_F color = row.section == 0 ? Color::AccentText : row.section == 1 ? Color::Bluetooth : Color::Text2;
        const std::wstring name = Text::Get(row.section == 0 ? IDS_APPS_USER : row.section == 1 ? IDS_APPS_BUILTIN : IDS_APPS_ALL);
        const D2D1_RECT_F r{f.F(kPad), y + f.F(12), W - f.F(kPad), y + row.height};
        c.Text(name, r, Font::Label, color);
        c.Text(std::format(L"{}", row.app), {r.left + c.Width(name, Font::Label) + f.F(8), r.top, r.right, r.bottom}, Font::Caption, Color::Text3);
        return;
    }
    const App& app = m_apps[row.app];
    const bool selected = static_cast<std::ptrdiff_t>(index) == m_selected;
    const bool hot = m_hot.what != Hit::None && m_hot.row == index && m_hot.what != Hit::Refresh && m_hot.what != Hit::Close &&
                     m_hot.what != Hit::Search && m_hot.what != Hit::Drop;
    const D2D1_RECT_F box{f.F(6), y + f.F(2), W - f.F(12), y + row.height - f.F(2)};
    if (selected) c.Fill(box, m_focused ? Color::Selected : Color::Hover, f.F(4));
    else if (hot) c.Fill(box, Color::Hover, f.F(4));
    const float mid = y + row.height / 2;
    // The selection's mark in the app's own accent: green the user's, blue Android's.
    if (selected) c.Fill({box.left, mid - f.F(8), box.left + f.F(3), mid + f.F(8)}, !m_known ? Color::Text2 : app.user ? Color::AccentText : Color::Bluetooth, f.F(1.5f));

    const float iconLeft = std::round(f.F(18)), iconTop = std::round(mid - static_cast<float>(m_iconPx) / 2);
    const D2D1_RECT_F iconRect{iconLeft, iconTop, iconLeft + static_cast<float>(m_iconPx), iconTop + static_cast<float>(m_iconPx)};
    ComPtr<ID2D1Bitmap> bitmap;
    if (app.iconPx > 0 &&
        SUCCEEDED(c.target().CreateBitmap(D2D1::SizeU(static_cast<UINT32>(app.iconPx), static_cast<UINT32>(app.iconPx)), app.icon.data(),
                                          static_cast<UINT32>(app.iconPx) * 4,
                                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                          bitmap.GetAddressOf()))) {
        c.target().DrawBitmap(bitmap.Get(), iconRect, app.busy.empty() ? 1.0f : 0.45f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
        c.Fill(iconRect, Color::Control, f.F(6));
        c.Text(std::wstring(1, Icon::AllApps), iconRect, Font::Icon, Color::Text3, Align::Center);
    }

    const bool actions = (hot || selected) && app.busy.empty();
    const float textLeft = f.F(62), textRight = actions ? ActionRect(y, row.height, 2).left - f.F(4) : box.right - f.F(8);
    c.Text(app.label, {textLeft, y + f.F(7), textRight, y + f.F(27)}, Font::Body, app.busy.empty() ? Color::Text : Color::TextDisabled);
    c.Text(app.busy.empty() ? app.package : app.busy, {textLeft, y + f.F(27), textRight, y + f.F(45)}, Font::Caption,
           app.busy.empty() ? Color::Text3 : Color::AccentText);
    if (!actions) return;
    struct Slot {
        int slot;
        Hit hit;
        wchar_t glyph;
        bool shown;
    };
    const Slot slots[] = {{2, Hit::Launch, Icon::Play, !app.shortcut.empty()},
                          {1, Hit::Uninstall, Icon::Delete, app.user},
                          {0, Hit::More, Icon::More, true}};
    for (const Slot& s : slots) {
        if (!s.shown) continue;
        const D2D1_RECT_F r = ActionRect(y, row.height, s.slot);
        const bool under = m_hot.what == s.hit && m_hot.row == index;
        if (under) c.Fill(r, Color::ControlHot, f.F(4));
        const D2D1_COLOR_F color = !under                    ? Color::Text2
                                   : s.hit == Hit::Uninstall ? Color::Critical
                                   : s.hit == Hit::Launch    ? Color::AccentText
                                                             : Color::Text;
        c.Text(std::wstring(1, s.glyph), r, Font::Icon, color, Align::Center);
    }
}

void AppsPanel::Paint() {
    PaintScope ps(m_hwnd);
    RECT client{};
    GetClientRect(m_hwnd, &client);
    m_tips.Cut().clear();
    Ui::Paint(ps.dc(), client, m_fonts, [&](Canvas& c) {
        c.CollectCut(&m_tips.Cut());
        const auto& f = m_fonts;
        const float W = static_cast<float>(client.right), H = static_cast<float>(client.bottom), p = f.F(kPad);
        // A card like the main window's: its colour over the window's background (Mica shows through).
        c.Clear(Graphics::Get().Base());
        c.Fill({0, 0, W, H}, Color::Card, f.F(kCorner));
        c.Stroke({0, 0, W, H}, Color::CardStroke, f.F(kCorner));

        // Header: title and count, refresh and close.
        const std::wstring title = Text::Get(IDS_APPS_TITLE);
        const D2D1_RECT_F titleRect{p, m_header.top + f.F(4), m_refresh.left - f.F(8), m_header.bottom};
        c.Text(title, titleRect, Font::Title, Color::Text);
        if (m_loaded)
            c.Text(std::format(L"{}", m_apps.size()), {titleRect.left + c.Width(title, Font::Title) + f.F(10), titleRect.top + f.F(3), titleRect.right, titleRect.bottom},
                   Font::Caption, Color::Text3);
        for (const auto& [rect, hit, glyph] : {std::tuple{m_refresh, Hit::Refresh, Icon::Refresh}, std::tuple{m_close, Hit::Close, Icon::Close}}) {
            if (m_hot.what == hit) c.Fill(rect, Color::ControlHot, f.F(4));
            const D2D1_COLOR_F color = hit == Hit::Refresh && m_loading ? Color::AccentText : Color::Text2;  // green while reading
            c.Text(std::wstring(1, glyph), rect, Font::Icon, color, Align::Center);
        }

        // Search field: typing anywhere in the panel filters.
        c.Fill(m_search, m_hot.what == Hit::Search ? Color::ControlHot : Color::Control, f.F(4));
        c.Stroke(m_search, Color::ControlStroke, f.F(4));
        c.Fill({m_search.left + f.F(1), m_search.bottom - f.F(m_focused ? 2.0f : 1.0f), m_search.right - f.F(1), m_search.bottom},
               m_focused ? Color::Accent : Color::InputStroke);
        c.Text(std::wstring(1, Icon::Search), {m_search.left + f.F(10), m_search.top, m_search.left + f.F(28), m_search.bottom}, Font::IconSmall,
               Color::Text3);
        const D2D1_RECT_F textRect{m_search.left + f.F(34), m_search.top, m_search.right - f.F(10), m_search.bottom};
        if (m_filter.empty()) c.Text(Text::Get(IDS_APPS_SEARCH), textRect, Font::Body, Color::Text3);
        else c.Text(m_filter, textRect, Font::Body, Color::Text);
        if (m_focused) {
            const float x = std::min(textRect.left + (m_filter.empty() ? 0 : c.Width(m_filter, Font::Body)) + f.F(1), textRect.right);
            const float midY = (m_search.top + m_search.bottom) / 2;
            c.Line({x, midY - f.F(8)}, {x, midY + f.F(8)}, Color::Text, f.F(1));
        }
        if (m_note.bottom > m_note.top) c.Paragraph(NoteText(), m_note, Font::Caption, Color::Text3);

        // The list
        c.PushClip(m_list);
        if (m_rows.empty()) {
            const std::wstring empty = !m_loaded           ? Text::Get(IDS_APPS_LOADING)
                                       : !m_filter.empty() ? Text::Format(IDS_APPS_NO_MATCH, m_filter)
                                                           : Text::Get(IDS_APPS_NONE);
            c.Text(empty, {m_list.left + p, m_list.top, m_list.right - p, m_list.top + f.F(60)}, Font::Caption, Color::Text3, Align::Center);
        }
        for (std::size_t i = 0; i < m_rows.size(); ++i) {
            const float top = RowTop(i);
            if (top + m_rows[i].height >= m_list.top && top <= m_list.bottom) PaintRow(c, i);
        }
        c.PopClip();
        m_scroll.Draw(c, ListRect());

        // Drop area: Android apps dropped anywhere on the panel install; a click opens the file dialog.
        const bool hot = m_hot.what == Hit::Drop;
        if (hot) c.Fill(m_drop, Color::Hover, f.F(6));
        ComPtr<ID2D1StrokeStyle> dashes;
        ComPtr<ID2D1SolidColorBrush> brush;
        const D2D1_STROKE_STYLE_PROPERTIES style = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                                               D2D1_LINE_JOIN_MITER, 10.0f, D2D1_DASH_STYLE_DASH);
        if (SUCCEEDED(Graphics::Get().D2D()->CreateStrokeStyle(style, nullptr, 0, dashes.GetAddressOf())) &&
            SUCCEEDED(c.target().CreateSolidColorBrush(hot ? Color::AccentText : Color::Text3, brush.GetAddressOf())))
            c.target().DrawRoundedRectangle(D2D1::RoundedRect(Inset(m_drop, 0.5f, 0.5f), f.F(6), f.F(6)), brush.Get(), f.F(1), dashes.Get());
        c.Text(std::wstring(1, Icon::Upload), {m_drop.left + f.F(12), m_drop.top, m_drop.left + f.F(42), m_drop.bottom}, Font::Icon,
               Color::AccentText, Align::Center);
        const std::wstring drop = Text::Get(IDS_APPS_DROP);
        const float textLeft = m_drop.left + f.F(50), width = m_drop.right - f.F(12) - textLeft;
        const float h = c.ParagraphHeight(drop, width, Font::Caption), top = (m_drop.top + m_drop.bottom - h) / 2;
        c.Paragraph(drop, {textLeft, top, textLeft + width, top + h + f.F(2)}, Font::Caption, hot ? Color::Text : Color::Text2);
    });
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
LRESULT AppsPanel::Handle(UINT message, WPARAM wParam, LPARAM lParam) {
    m_tips.Handle(m_hwnd, message, wParam, lParam);  // only watches
    if (LRESULT result = 0; m_access.Handle(message, wParam, lParam, result)) return result;
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        Paint();
        return 0;
    case WM_SIZE:
        LayoutParts();
        BuildRows();
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        m_focused = message == WM_SETFOCUS;
        InvalidateRect(m_hwnd, nullptr, FALSE);  // UI Automation asks which element has the focus itself
        return 0;
    case WM_GETDLGCODE: {
        // Arrows and typing for the list; Enter, Esc, Delete and Backspace too (the dialog manager of
        // the main window would turn Enter and Esc into its own commands).
        LRESULT code = DLGC_WANTARROWS | DLGC_WANTCHARS;
        if (const auto* msg = reinterpret_cast<const MSG*>(lParam); msg && msg->message == WM_KEYDOWN &&
            (msg->wParam == VK_RETURN || msg->wParam == VK_ESCAPE || msg->wParam == VK_DELETE || msg->wParam == VK_BACK))
            code |= DLGC_WANTMESSAGE;
        return code;
    }
    case WM_KEYDOWN: {
        const int page = std::max(1, static_cast<int>(m_scroll.view / m_fonts.F(kRowH)) - 1);
        switch (wParam) {
        case VK_UP: Move(-1); break;
        case VK_DOWN: Move(1); break;
        case VK_PRIOR: Move(-page); break;
        case VK_NEXT: Move(page); break;
        case VK_HOME: Move(-static_cast<int>(m_rows.size())); break;
        case VK_END: Move(static_cast<int>(m_rows.size())); break;
        case VK_RETURN: Run(AppAction::Launch); break;
        case VK_DELETE: Run(AppAction::Uninstall); break;
        case VK_ESCAPE:
            if (!m_filter.empty()) {
                m_filter.clear();
                FilterChanged();
            } else {
                Open(false);
            }
            break;
        case VK_BACK:
            if (!m_filter.empty()) {
                m_filter.pop_back();
                FilterChanged();
            }
            break;
        case 'V':
            if (GetKeyState(VK_CONTROL) & 0x8000) Paste();
            break;
        default: return DefWindowProcW(m_hwnd, message, wParam, lParam);
        }
        return 0;
    }
    case WM_CHAR:
        if (wParam >= 0x20 && wParam != 0x7F && m_filter.size() < kMaxFilter) {
            m_filter += static_cast<wchar_t>(wParam);
            FilterChanged();
        }
        return 0;
    case WM_MOUSEMOVE: {
        if (!m_tracking) {
            TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, m_hwnd, 0};
            m_tracking = TrackMouseEvent(&tme) != FALSE;
        }
        const POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const RECT list = ListRect();
        bool dirty = (m_scroll.dragging || (p.y >= list.top && p.y < list.bottom)) && m_scroll.MouseMove(p, list, m_fonts);
        if (!m_scroll.dragging && m_scroll.hot && (p.y < list.top || p.y >= list.bottom)) {
            m_scroll.hot = false;
            dirty = true;
        }
        const HitResult hit = m_scroll.dragging || m_scroll.hot ? HitResult{} : HitTest(p);
        if (hit.what != m_hot.what || hit.row != m_hot.row) {
            m_hot = hit;
            dirty = true;
        }
        if (dirty) InvalidateRect(m_hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        m_tracking = false;
        if (m_hot.what != Hit::None || m_scroll.hot) {
            m_hot = {};
            m_scroll.hot = false;
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        SetFocus(m_hwnd);
        const POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const RECT list = ListRect();
        if (p.y >= list.top && p.y < list.bottom && m_scroll.MouseDown(p, list, m_fonts)) {
            SetCapture(m_hwnd);
            InvalidateRect(m_hwnd, nullptr, FALSE);
            return 0;
        }
        const HitResult hit = HitTest(p);
        switch (hit.what) {
        case Hit::Refresh: Run(AppAction::Refresh); break;
        case Hit::Close: Open(false); break;
        case Hit::Drop:
            if (m_hooks.pick) m_hooks.pick();
            break;
        case Hit::Row:
            Select(static_cast<std::ptrdiff_t>(hit.row), true);
            if (message == WM_LBUTTONDBLCLK) Run(AppAction::Launch);
            break;
        case Hit::Launch:
            Select(static_cast<std::ptrdiff_t>(hit.row), false);
            Run(AppAction::Launch);
            break;
        case Hit::Uninstall:
            Select(static_cast<std::ptrdiff_t>(hit.row), false);
            Run(AppAction::Uninstall);
            break;
        case Hit::More: {
            Select(static_cast<std::ptrdiff_t>(hit.row), false);
            const D2D1_RECT_F r = ActionRect(RowTop(hit.row), m_rows[hit.row].height, 0);
            POINT s{static_cast<LONG>(r.left), static_cast<LONG>(r.bottom)};
            ClientToScreen(m_hwnd, &s);
            if (m_hooks.menu) m_hooks.menu(s);
            break;
        }
        default: break;
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (m_scroll.dragging) {
            m_scroll.dragging = false;
            ReleaseCapture();
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CAPTURECHANGED:
        m_scroll.dragging = false;
        return 0;
    case WM_MOUSEWHEEL:
        if (m_scroll.Wheel(GET_WHEEL_DELTA_WPARAM(wParam), WheelStep(m_fonts, m_fonts.F(kRowH)))) {
            POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(m_hwnd, &p);
            m_hot = HitTest(p);
            InvalidateRect(m_hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CONTEXTMENU: {
        POINT s{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (s.x == -1 && s.y == -1) {  // keyboard: at the selected app's "More" button
            if (Selected()) ShowMenu(static_cast<std::size_t>(m_selected));
            return 0;
        } else {
            POINT p = s;
            ScreenToClient(m_hwnd, &p);
            const HitResult hit = HitTest(p);
            if (hit.what != Hit::Row && hit.what != Hit::Launch && hit.what != Hit::Uninstall && hit.what != Hit::More) return 0;
            Select(static_cast<std::ptrdiff_t>(hit.row), false);
        }
        if (m_hooks.menu) m_hooks.menu(s);
        return 0;
    }
    case WM_DROPFILES:
        if (m_hooks.dropped) m_hooks.dropped(reinterpret_cast<HDROP>(wParam));
        else DragFinish(reinterpret_cast<HDROP>(wParam));
        return 0;
    case WM_APPS_LOADED:
        OnLoaded(std::unique_ptr<Loaded>(reinterpret_cast<Loaded*>(lParam)));
        return 0;
    case WM_APPS_MANAGED: {
        const std::unique_ptr<Managed> done(reinterpret_cast<Managed*>(lParam));
        if (m_manager.joinable()) m_manager.join();  // it posted this as its last step
        OnManaged(done->package, done->uninstall, done->ok, done->text);
        return 0;
    }
    case WM_DESTROY:
        m_access.Detach();
        return 0;
    }
    return DefWindowProcW(m_hwnd, message, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Screen readers
// ---------------------------------------------------------------------------
std::vector<int> AppsPanel::AppIds() const {
    std::vector<int> ids;
    ids.reserve(m_apps.size());
    std::unordered_set<int> taken;
    for (const App& app : m_apps) {
        int id = kAccApp + 4 * static_cast<int>(std::hash<std::wstring>{}(app.package) % 0x1FFFFF);
        while (!taken.insert(id).second) id += 4;  // two packages in one slot: the later one (by label) moves on
        ids.push_back(id);
    }
    return ids;
}

std::ptrdiff_t AppsPanel::RowOfApp(std::size_t app) const {
    for (std::size_t i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].section < 0 && m_rows[i].app == app) return static_cast<std::ptrdiff_t>(i);
    return -1;
}

void AppsPanel::ShowMenu(std::size_t row) {
    Select(static_cast<std::ptrdiff_t>(row), true);
    const D2D1_RECT_F r = ActionRect(RowTop(row), m_rows[row].height, 0);
    POINT s{static_cast<LONG>(r.left), static_cast<LONG>(r.bottom)};
    ClientToScreen(m_hwnd, &s);
    if (m_hooks.menu) m_hooks.menu(s);
}

void AppsPanel::AccessElements(std::vector<Access::Element>& out) {
    const auto& f = m_fonts;
    auto add = [&](int id, int parent, Access::Role role, std::wstring name, const D2D1_RECT_F& r) -> Access::Element& {
        Access::Element e;
        e.id = id;
        e.parent = parent;
        e.role = role;
        e.name = std::move(name);
        e.bounds = {std::lround(r.left), std::lround(r.top), std::lround(r.right), std::lround(r.bottom)};
        out.push_back(std::move(e));
        return out.back();
    };
    std::wstring title = Text::Get(IDS_APPS_TITLE);
    if (m_loaded) title += std::format(L" ({})", m_apps.size());
    add(kAccHeading, 0, Access::Role::Heading, title, {f.F(kPad), m_header.top, m_refresh.left, m_header.bottom}).level = 1;
    {
        auto& refresh = add(kAccRefresh, 0, Access::Role::Button, Text::Get(IDS_MI_APPS_REFRESH), m_refresh);
        refresh.invoke = true;
        refresh.enabled = !m_loading;
    }
    add(kAccClose, 0, Access::Role::Button, Text::Get(IDS_CLOSE), m_close).invoke = true;
    {
        auto& search = add(kAccSearch, 0, Access::Role::Edit, Text::Get(IDS_APPS_SEARCH), m_search);
        search.value = m_filter;
        search.editable = search.focusable = true;
    }
    if (const std::wstring note = NoteText(); !note.empty()) add(kAccNote, 0, Access::Role::Text, note, m_note);
    add(kAccList, 0, Access::Role::List, Text::Get(IDS_APPS_TITLE), m_list).selectable = true;
    if (m_rows.empty()) {
        const std::wstring empty = !m_loaded           ? Text::Get(IDS_APPS_LOADING)
                                   : !m_filter.empty() ? Text::Format(IDS_APPS_NO_MATCH, m_filter)
                                                       : Text::Get(IDS_APPS_NONE);
        add(kAccEmpty, kAccList, Access::Role::Text, empty, {m_list.left, m_list.top, m_list.right, m_list.top + f.F(60)});
    }
    const std::vector<int> ids = AppIds();
    int group = kAccList, position = 0, count = 0;
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
        const Row& row = m_rows[i];
        const float top = RowTop(i);
        const bool hidden = top + row.height <= m_list.top || top >= m_list.bottom;
        if (row.section >= 0) {  // a section: a group with its apps
            group = kAccSection + row.section;
            position = 0;
            count = static_cast<int>(row.app);
            const UINT name = row.section == 0 ? IDS_APPS_USER : row.section == 1 ? IDS_APPS_BUILTIN : IDS_APPS_ALL;
            add(group, kAccList, Access::Role::Group, std::format(L"{} ({})", Text::Get(name), row.app),
                {m_list.left, top, m_list.right, top + row.height + static_cast<float>(count) * f.F(kRowH)});
            continue;
        }
        const App& app = m_apps[row.app];
        const int id = ids[row.app];
        {
            auto& item = add(id, group, Access::Role::ListItem, app.label, {f.F(6), top, m_list.right - f.F(12), top + row.height});
            item.help = app.package;
            item.status = app.busy;
            item.position = ++position;
            item.count = count;
            item.selectable = item.focusable = true;
            item.selected = static_cast<std::ptrdiff_t>(i) == m_selected;
            item.invoke = !app.shortcut.empty() && app.busy.empty();
            item.offscreen = hidden;
        }
        if (!app.busy.empty()) continue;
        // Its buttons (drawn under the mouse and on the selected app; Enter, Delete and the menu key do the same).
        auto button = [&](int part, int slot, UINT text) {
            auto& b = add(id + part, id, Access::Role::Button, Text::Get(text), ActionRect(top, row.height, slot));
            b.invoke = true;
            b.offscreen = hidden;
        };
        if (!app.shortcut.empty()) button(1, 2, IDS_MI_APP_LAUNCH);
        if (app.user) button(2, 1, IDS_MI_APP_UNINSTALL);
        button(3, 0, IDS_ACC_MORE);
    }
    add(kAccDrop, 0, Access::Role::Button, Text::Get(IDS_APPS_DROP), m_drop).invoke = true;
}

int AppsPanel::AccessFocus() {
    if (!Selected()) return kAccSearch;  // typing filters the list
    return AppIds()[m_rows[static_cast<std::size_t>(m_selected)].app];
}

void AppsPanel::AccessAction(int id, Access::Action action, const std::wstring& value) {
    using Access::Action;
    switch (id) {
    case kAccRefresh:
        if (action == Action::Invoke) Run(AppAction::Refresh);
        return;
    case kAccClose:
        if (action == Action::Invoke) Open(false);
        return;
    case kAccDrop:
        if (action == Action::Invoke && m_hooks.pick) m_hooks.pick();
        return;
    case kAccSearch:
        if (action == Action::SetValue) {
            m_filter.clear();
            for (wchar_t ch : value)
                if (ch >= 0x20 && ch != 0x7F && m_filter.size() < kMaxFilter) m_filter += ch;
            FilterChanged();
        } else if (action == Action::Focus) {
            SetFocus(m_hwnd);
        }
        return;
    default: break;
    }
    if (id < kAccApp) return;
    const int part = (id - kAccApp) % 4, base = id - part;
    const std::vector<int> ids = AppIds();
    const auto it = std::ranges::find(ids, base);
    if (it == ids.end()) return;
    const std::ptrdiff_t row = RowOfApp(static_cast<std::size_t>(it - ids.begin()));
    if (row < 0) return;
    if (action == Action::ScrollIntoView) {
        const Row& r = m_rows[static_cast<std::size_t>(row)];
        m_scroll.EnsureVisible(r.top, r.top + r.height);
        InvalidateRect(m_hwnd, nullptr, FALSE);
        return;
    }
    if (part == 3 && action == Action::Invoke) {
        ShowMenu(static_cast<std::size_t>(row));
        return;
    }
    Select(row, true);
    if (action == Action::Focus) SetFocus(m_hwnd);  // after: the focus lands on the app
    if (action != Action::Invoke) return;
    if (part == 2) Run(AppAction::Uninstall);
    else Run(AppAction::Launch);
}

}  // namespace WN::Ui
