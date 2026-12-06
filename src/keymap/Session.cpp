// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include <dwmapi.h>
#include "keymap/Session.h"
#include "bluetooth/Log.h"
#include "keymap/GameWindow.h"
#include "keymap/Mapper.h"
#include "keymap/Overlay.h"
#include "keymap/TouchLink.h"
#include "support/Handle.h"
#include <algorithm>
#include <bitset>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#pragma comment(lib, "dwmapi.lib")

namespace WN::Keymap {
namespace {

struct Session {
    std::mutex lock;
    // Connected from the first game with a key map on (under lock to create; kept to the end).
    std::unique_ptr<TouchLink> link;
    std::optional<GameWindow> game;  // the Android app in front (under lock)
    std::unique_ptr<Mapper> mapper;  // its key map, if it has one (under lock)
    KernelHandle input{CreateEventW(nullptr, FALSE, FALSE, nullptr)};  // the mapper changed
    KernelHandle stopped{CreateEventW(nullptr, TRUE, FALSE, nullptr)};

    // The watch thread's own: the hooks, the WinEvent notices and the overlay run on it.
    std::unique_ptr<Overlay> overlay;
    HHOOK keyboard = nullptr, mouse = nullptr;
    bool holding = false;  // the cursor is held for the look finger
    POINT hold{};
    bool ctrl = false, shift = false;
    bool alt = false, altAlone = false, win = false;  // the editor leaves Windows its own keys
    bool pointerDown = false;     // the free cursor's finger is down: its release is ours, wherever it happens
    std::bitset<256> passedDown;  // keys and buttons whose press the game saw: their release is its too
    std::wstring front;           // the package in front, empty when none
};
Session* g_session = nullptr;

bool MouseKey(unsigned key) noexcept {
    return key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_XBUTTON1 || key == VK_XBUTTON2;
}

// A screen point as a place in the game, 0..1 across it.
Point InGame(const RECT& content, POINT pt) {
    const double width = content.right - content.left, height = content.bottom - content.top;
    if (width <= 0 || height <= 0) return {};
    return {std::clamp((pt.x - content.left + 0.5) / width, 0.0, 1.0), std::clamp((pt.y - content.top + 0.5) / height, 0.0, 1.0)};
}

// The editor is open for the app in front.
bool EditingFront(const Session& s) { return s.overlay->Editing() && !s.front.empty() && s.overlay->EditedPackage() == s.front; }

// What the overlay shows: the editor, the key map in play, or nothing.
void ShowOverlay(Session& s) {
    std::optional<GameWindow> game;
    std::optional<Profile> profile;
    bool enabled = false;
    {
        const std::lock_guard guard(s.lock);
        game = s.game;
        if (s.mapper) {
            profile = s.mapper->profile();
            enabled = s.mapper->Enabled();
        }
    }
    if (s.overlay->Editing()) {
        if (game && EditingFront(s)) s.overlay->Follow(*game);
        else s.overlay->Hide();
        return;
    }
    if (game && profile) s.overlay->Play(*game, *profile, enabled, s.holding, s.hold);
    else s.overlay->Hide();
}

// The cursor stays in the middle of the game while the mouse looks around: the hook takes every
// movement, so the cursor does not move and each one is the distance from there. The overlay
// owns the pixel it rests on, which hides it.
void HoldCursor(Session& s) {
    bool looking = false;
    RECT content{};
    {
        const std::lock_guard guard(s.lock);
        looking = s.mapper && s.game && s.mapper->Looking();
        if (s.game) content = s.game->content;
    }
    looking = looking && !EditingFront(s);
    if (looking == s.holding) return;
    s.holding = looking;
    if (looking) s.hold = {content.left + (content.right - content.left) / 2, content.top + (content.bottom - content.top) / 2};
    ShowOverlay(s);
    if (looking) SetCursorPos(s.hold.x, s.hold.y);
}

void Hook(Session& s);

// Ctrl+Shift+K: the editor for the app in front opens, or closes saving.
void ToggleEditor(Session& s) {
    if (s.overlay->Editing()) {
        s.overlay->Finish(true);
        return;
    }
    std::optional<GameWindow> game;
    {
        const std::lock_guard guard(s.lock);
        game = s.game;
        if (s.mapper) s.mapper->Reset();  // its fingers are lifted while the key map is edited
        s.pointerDown = false;
    }
    if (!game) return;
    auto profile = LoadProfile(game->package);
    if (!profile && GetFileAttributesW((ProfileFolder() / (game->package + L".json")).c_str()) != INVALID_FILE_ATTRIBUTES)
        Bt::Log("keymapper: {} - editing a new key map", ToUtf8(profile.error()));
    Profile edited = profile ? std::move(*profile) : Profile{};
    edited.package = game->package;
    Bt::Log("keymapper: editing the key map of {}", ToUtf8(game->package));
    s.overlay->Edit(*game, std::move(edited));
    HoldCursor(s);
    Hook(s);
    SetEvent(s.input.get());
}

// The editor closed: a saved key map is in play at once.
void EditorDone(Session& s, std::optional<Profile> saved) {
    if (saved) {
        if (auto r = SaveProfile(*saved); !r) {
            Bt::Log("keymapper: the key map was not saved: {}", ToUtf8(r.error()));
        } else {
            Bt::Log("keymapper: key map of {} saved ({} controls)", ToUtf8(saved->package), saved->controls.size());
            const std::lock_guard guard(s.lock);
            if (s.game && s.game->package == saved->package) {
                if (!s.link) s.link = std::make_unique<TouchLink>();
                s.link->SetTarget(s.game->package);
                s.mapper = std::make_unique<Mapper>(std::move(*saved));
            }
        }
    }
    Hook(s);
    HoldCursor(s);
    ShowOverlay(s);
    SetEvent(s.input.get());
}

// A key for the editor, which binds it to the chosen control, except Windows' own: the Windows key
// and whatever is pressed with it (Win+D, Win+Tab), Alt+Tab, Alt+Esc and Alt+F4. Switching away
// keeps the editor open for when the game comes back. Alt itself reaches Windows and binds on its
// release, when no other key came while it was held. True when Windows must not see the key.
bool EditorTakes(Session& s, unsigned key, bool down) {
    if (key == VK_LMENU || key == VK_RMENU || key == VK_MENU) {
        if (down) {
            if (!s.alt) s.altAlone = true;
            s.alt = true;
        } else {
            const bool bind = s.alt && s.altAlone;
            s.alt = s.altAlone = false;
            if (bind) s.overlay->EditorKey(key, true);
        }
        return false;
    }
    if (down) s.altAlone = false;
    if (key == VK_LWIN || key == VK_RWIN) {
        s.win = down;
        return false;
    }
    if (s.win || (s.alt && (key == VK_TAB || key == VK_ESCAPE || key == VK_F4))) return false;
    return s.overlay->EditorKey(key, down);
}

// A key or button through the editor or the mapper; true when the game must not see it.
bool Through(Session& s, unsigned key, bool down) {
    if (key == VK_LCONTROL || key == VK_RCONTROL || key == VK_CONTROL) s.ctrl = down;
    if (key == VK_LSHIFT || key == VK_RSHIFT || key == VK_SHIFT) s.shift = down;
    bool taken = false;
    if (down && key == 'K' && s.ctrl && s.shift && !s.front.empty()) {
        ToggleEditor(s);
        taken = true;
    } else if (EditingFront(s)) {
        taken = !MouseKey(key) && EditorTakes(s, key, down);  // clicks go to the overlay itself
    } else {
        const std::lock_guard guard(s.lock);
        taken = s.mapper && s.mapper->Button(key, down);
    }
    if (key < s.passedDown.size()) {
        if (down && !taken) s.passedDown.set(key);
        if (!down && s.passedDown.test(key)) {  // pressed before the key map took the key: no stuck key in the game
            s.passedDown.reset(key);
            taken = false;
        }
    }
    SetEvent(s.input.get());
    HoldCursor(s);
    ShowOverlay(s);  // the key map turned on or off (nothing is drawn when nothing changed)
    return taken;
}

LRESULT CALLBACK OnKeyboard(int code, WPARAM message, LPARAM data) {
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
    if (code == HC_ACTION && g_session && !(k->flags & LLKHF_INJECTED)) {
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        if (Through(*g_session, k->vkCode, down)) return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
}

LRESULT CALLBACK OnMouse(int code, WPARAM message, LPARAM data) {
    const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
    if (code != HC_ACTION || !g_session || (m->flags & LLMHF_INJECTED)) return CallNextHookEx(nullptr, code, message, data);
    Session& s = *g_session;
    if (message == WM_MOUSEMOVE) {
        if (s.pointerDown) {  // the cursor's finger follows it: a drag
            {
                const std::lock_guard guard(s.lock);
                if (s.mapper && s.game) s.mapper->PointerMove(InGame(s.game->content, m->pt));
            }
            SetEvent(s.input.get());
        }
        if (!s.holding) return CallNextHookEx(nullptr, code, message, data);
        {
            const std::lock_guard guard(s.lock);
            if (s.mapper) s.mapper->Move(m->pt.x - s.hold.x, m->pt.y - s.hold.y);  // per-monitor aware: physical pixels
        }
        SetEvent(s.input.get());
        return 1;
    }
    if (message == WM_MOUSEWHEEL) {
        if (EditingFront(s) && s.overlay->EditorWheel(m->pt, GET_WHEEL_DELTA_WPARAM(m->mouseData))) return 1;
        return CallNextHookEx(nullptr, code, message, data);  // otherwise the game's
    }
    unsigned key = 0;
    bool down = false;
    switch (message) {
    case WM_LBUTTONDOWN: down = true; [[fallthrough]];
    case WM_LBUTTONUP: key = VK_LBUTTON; break;
    case WM_RBUTTONDOWN: down = true; [[fallthrough]];
    case WM_RBUTTONUP: key = VK_RBUTTON; break;
    case WM_MBUTTONDOWN: down = true; [[fallthrough]];
    case WM_MBUTTONUP: key = VK_MBUTTON; break;
    case WM_XBUTTONDOWN: down = true; [[fallthrough]];
    case WM_XBUTTONUP: key = HIWORD(m->mouseData) == XBUTTON2 ? VK_XBUTTON2 : VK_XBUTTON1; break;
    default: break;
    }
    if (!key) return CallNextHookEx(nullptr, code, message, data);
    const bool editing = EditingFront(s);
    bool inGame = false, playing = false;
    Point at;
    {
        const std::lock_guard guard(s.lock);
        if (s.game) {
            inGame = PtInRect(&s.game->content, m->pt) != FALSE;
            at = InGame(s.game->content, m->pt);
        }
        playing = s.mapper && s.mapper->Enabled();
    }
    // A free cursor outside the game (the taskbar, WsaClient's caption, another window) is not
    // the key map's, except the release of a click that began in the game.
    const bool pointerUp = key == VK_LBUTTON && !down && s.pointerDown;
    if (!s.holding && !editing && !inGame && !pointerUp) return CallNextHookEx(nullptr, code, message, data);
    bool taken = Through(s, key, down);
    if (!taken && key == VK_LBUTTON && !editing && !s.holding) {
        // The free cursor clicks with a finger of the keys' touchscreen where it points
        // (Mapper::Pointer): a click through WsaClient would cancel the fingers of held keys.
        const std::lock_guard guard(s.lock);
        if (down && playing && inGame && s.mapper) {
            s.mapper->Pointer(true, at);
            s.pointerDown = taken = true;
        } else if (pointerUp) {
            if (s.mapper) s.mapper->Pointer(false, at);
            s.pointerDown = false;
            taken = true;
        }
    }
    if (taken) {
        SetEvent(s.input.get());
        return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
}

// The keyboard is hooked while an Android app is in front (Ctrl+Shift+K opens the editor for
// any), the mouse while its key map plays or is edited. Nothing is hooked otherwise.
void Hook(Session& s) {
    bool mapped = false;
    {
        const std::lock_guard guard(s.lock);
        mapped = s.mapper != nullptr;
    }
    const bool keyboard = !s.front.empty();
    const bool mouse = keyboard && (mapped || EditingFront(s));
    if (keyboard && !s.keyboard) {
        s.keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, OnKeyboard, GetModuleHandleW(nullptr), 0);
        if (!s.keyboard) Bt::Log("keymapper: cannot hook the keyboard (error {})", GetLastError());
    } else if (!keyboard && s.keyboard) {
        UnhookWindowsHookEx(s.keyboard);
        s.keyboard = nullptr;
        s.passedDown.reset();
        s.ctrl = s.shift = s.alt = s.altAlone = s.win = false;
    }
    if (mouse && !s.mouse) {
        s.mouse = SetWindowsHookExW(WH_MOUSE_LL, OnMouse, GetModuleHandleW(nullptr), 0);
        if (!s.mouse) Bt::Log("keymapper: cannot hook the mouse (error {})", GetLastError());
    } else if (!mouse && s.mouse) {
        UnhookWindowsHookEx(s.mouse);
        s.mouse = nullptr;
        s.pointerDown = false;
    }
}

// An Android app came to the front, moved, or left (nullopt). Its key map is read anew each
// time it comes to the front, so an edited file counts from the next time.
void OnGame(Session& s, const std::optional<GameWindow>& game) {
    const bool arrived = game && game->package != s.front;  // not only moved or resized
    s.front = game ? game->package : std::wstring();
    {
        const std::lock_guard guard(s.lock);
        s.game = game;
        if ((arrived || !game) && s.mapper) {
            s.mapper.reset();
            s.link->ReleaseAll();
            s.pointerDown = false;
        }
    }
    if (arrived) {
        auto profile = LoadProfile(game->package);
        if (profile) {
            Bt::Log("keymapper: {} in front, {} controls (toggle {})", ToUtf8(game->package), profile->controls.size(),
                    ToUtf8(KeyName(profile->toggle)));
            const std::lock_guard guard(s.lock);
            if (!s.link) s.link = std::make_unique<TouchLink>();
            if (s.game && s.game->package == game->package) s.mapper = std::make_unique<Mapper>(std::move(*profile));
        } else if (GetFileAttributesW((ProfileFolder() / (game->package + L".json")).c_str()) != INVALID_FILE_ATTRIBUTES) {
            Bt::Log("keymapper: {}", ToUtf8(profile.error()));  // there is a file, and it is wrong
        }
    }
    if (game) {
        // Android puts the touchscreen on the display of the app in front (a monitor each).
        const std::lock_guard guard(s.lock);
        if (s.link) s.link->SetTarget(game->package);
    }
    Hook(s);
    HoldCursor(s);
    ShowOverlay(s);
    SetEvent(s.input.get());
}

using CompositorClockWait = DWORD(WINAPI*)(UINT count, const HANDLE* handles, DWORD timeoutMs);

// Frames to Android: at once when nothing is down (a tap is not delayed), then on the compositor's
// clock while fingers are down (the mouse moves a thousand times a second; Android takes one
// frame per display frame).
void RunFrames(Session& s) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);  // the display in physical pixels
    // Windows 11; Windows 10 waits for DWM's next frame.
    const HMODULE dcomp = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto waitClock = dcomp ? reinterpret_cast<CompositorClockWait>(GetProcAddress(dcomp, "DCompositionWaitForCompositorClock")) : nullptr;
    const HANDLE stopped = s.stopped.get();
    for (;;) {
        bool busy = false;
        {
            const std::lock_guard guard(s.lock);
            busy = s.mapper && s.mapper->Busy();
        }
        if (busy) {
            if (waitClock) {
                if (waitClock(1, &stopped, INFINITE) == WAIT_OBJECT_0) break;
            } else {
                DwmFlush();
                if (WaitForSingleObject(stopped, 0) == WAIT_OBJECT_0) break;
            }
        } else {
            const HANDLE events[] = {s.input.get(), stopped};
            if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0) break;
        }
        std::vector<Touch::Contact> frame;
        TouchLink* link = nullptr;
        {
            const std::lock_guard guard(s.lock);
            if (s.mapper && s.game) {
                // On the Android display of the game's monitor, which starts at the monitor's corner.
                const RECT& monitor = s.game->monitor;
                RECT content = s.game->content;
                OffsetRect(&content, -monitor.left, -monitor.top);
                frame = s.mapper->Frame(content, {monitor.right - monitor.left, monitor.bottom - monitor.top});
            }
            link = s.link.get();
        }
        if (link && !frame.empty()) link->Send(frame);
    }
    if (dcomp) FreeLibrary(dcomp);
}

}  // namespace

void RunKeymapper(std::stop_token stop) {
    // Physical pixels everywhere: the overlay's window, the cursor, the hooks' points.
    const DPI_AWARENESS_CONTEXT awareness = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Session s;
    s.overlay = std::make_unique<Overlay>([&s](std::optional<Profile> saved) { EditorDone(s, std::move(saved)); });
    g_session = &s;
    std::jthread frames([&s] { RunFrames(s); });
    {
        const std::stop_callback onStop(stop, [&s] { SetEvent(s.stopped.get()); });
        RunGameWindowWatch(stop, [&s](const std::optional<GameWindow>& game) { OnGame(s, game); });
    }
    s.front.clear();
    Hook(s);  // unhooks
    g_session = nullptr;
    SetEvent(s.stopped.get());
    frames.join();
    s.overlay.reset();
    if (s.link) s.link->ReleaseAll();
    if (awareness) SetThreadDpiAwarenessContext(awareness);
}

}  // namespace WN::Keymap
