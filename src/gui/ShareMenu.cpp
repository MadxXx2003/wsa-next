// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "gui/ShareMenu.h"
#include "apk/Transfer.h"
#include "gui/AppsPanel.h"
#include "install/Package.h"
#include "support/Config.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace WN::Ui {
namespace fs = std::filesystem;
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kClass[] = L"WSANext.ShareMenu";

int Failed(const std::wstring& text) {
    MessageBoxW(nullptr, text.c_str(), Config::kAppTitle, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return 1;
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &path))) return {};
    fs::path folder = path;
    CoTaskMemFree(path);
    return folder;
}

// A menu item's bitmap: 32-bit premultiplied BGRA, top-down, which menus draw with its alpha.
HBITMAP MenuBitmap(const std::vector<std::uint8_t>& pixels, int px) {
    if (pixels.size() != static_cast<std::size_t>(px) * static_cast<std::size_t>(px) * 4) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = px;
    info.bmiHeader.biHeight = -px;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap && bits) std::memcpy(bits, pixels.data(), pixels.size());
    return bitmap;
}

// The Android app chosen in a menu at the mouse pointer: empty when the menu closed without a
// choice, nullopt when there was nothing to choose from (said in a message box).
std::optional<std::wstring> PickApp() {
    std::vector<Apk::LauncherApp> apps;
    for (Apk::LauncherApp& app : Apk::LauncherApps())  // a shortcut in two places is one app
        if (std::ranges::none_of(apps, [&](const Apk::LauncherApp& a) { return a.package == app.package; })) apps.push_back(std::move(app));
    if (apps.empty()) {
        Failed(Text::Get(IDS_SHARE_NO_APPS));
        return std::nullopt;
    }
    std::ranges::sort(apps, [](const Apk::LauncherApp& a, const Apk::LauncherApp& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.label.c_str(), -1, b.label.c_str(), -1,
                               nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });

    // The menu's owner: an invisible window at the pointer (its monitor's DPI sizes the icons). It
    // must be the foreground window, or the menu would not close on a click elsewhere.
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    POINT pt{};
    GetCursorPos(&pt);
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, Config::kAppTitle, WS_POPUP, pt.x, pt.y, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    if (!owner) return std::wstring();
    const int px = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(owner));

    HMENU menu = CreatePopupMenu();
    std::vector<HBITMAP> bitmaps;
    ComPtr<IWICImagingFactory> wic;
    const bool icons = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf())));
    const fs::path pngs = KnownFolder(FOLDERID_LocalAppData) / L"Packages" / Config::kPackageFamily / L"LocalState";
    for (std::size_t i = 0; i < apps.size(); ++i) {
        std::wstring label;  // '&' would mark a mnemonic
        for (const wchar_t c : apps[i].label) label += c == L'&' ? std::wstring(L"&&") : std::wstring(1, c);
        MENUITEMINFOW item{sizeof item};
        item.fMask = MIIM_ID | MIIM_STRING;
        item.wID = static_cast<UINT>(i + 1);
        item.dwTypeData = label.data();
        if (icons) {
            HBITMAP bitmap = MenuBitmap(AndroidAppIcon(wic.Get(), pngs / (apps[i].package + L".png"), apps[i].icon, apps[i].iconIndex, px), px);
            if (bitmap) {
                item.fMask |= MIIM_BITMAP;
                item.hbmpItem = bitmap;
                bitmaps.push_back(bitmap);
            }
        }
        InsertMenuItemW(menu, static_cast<UINT>(i), TRUE, &item);
    }
    SetForegroundWindow(owner);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const int chosen = static_cast<int>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | align, pt.x, pt.y, owner, nullptr));
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);
    for (HBITMAP bitmap : bitmaps) DeleteObject(bitmap);
    DestroyWindow(owner);
    return chosen > 0 && static_cast<std::size_t>(chosen) <= apps.size() ? apps[static_cast<std::size_t>(chosen) - 1].package : std::wstring();
}

}  // namespace

int ShareWithAndroid(int argc, wchar_t** argv) {
    std::wstring package;
    std::vector<fs::path> files;
    for (int i = 0; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--package") == 0 && i + 1 < argc && package.empty()) {
            package = argv[++i];
            continue;
        }
        files.emplace_back(argv[i]);
    }
    if (files.empty()) return Failed(L"WSA-Next.exe share [--package <package>] <file>...");
    if (package.empty()) {
        const auto picked = PickApp();
        if (!picked) return 1;
        if (picked->empty()) return 2;
        package = *picked;
    }
    if (auto r = Install::ShareWithAndroidApp(package, files); !r) return Failed(r.error());
    return 0;
}

}  // namespace WN::Ui
