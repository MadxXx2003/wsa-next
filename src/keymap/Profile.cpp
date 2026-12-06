// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include "keymap/Profile.h"
#include "bluetooth/Log.h"
#include "support/Json.h"
#include <algorithm>
#include <array>
#include <cwctype>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

namespace WN::Keymap {
namespace {

struct NamedKey {
    const wchar_t* name;
    unsigned key;
};

// Keys that are not a letter, a digit or F1..F24.
constexpr std::array kNamedKeys{
    NamedKey{L"LButton", VK_LBUTTON},     NamedKey{L"RButton", VK_RBUTTON},     NamedKey{L"MButton", VK_MBUTTON},
    NamedKey{L"XButton1", VK_XBUTTON1},   NamedKey{L"XButton2", VK_XBUTTON2},   NamedKey{L"Backspace", VK_BACK},
    NamedKey{L"Tab", VK_TAB},             NamedKey{L"Enter", VK_RETURN},        NamedKey{L"Shift", VK_SHIFT},
    NamedKey{L"Ctrl", VK_CONTROL},        NamedKey{L"Alt", VK_MENU},            NamedKey{L"Pause", VK_PAUSE},
    NamedKey{L"CapsLock", VK_CAPITAL},    NamedKey{L"Escape", VK_ESCAPE},       NamedKey{L"Space", VK_SPACE},
    NamedKey{L"PageUp", VK_PRIOR},        NamedKey{L"PageDown", VK_NEXT},       NamedKey{L"End", VK_END},
    NamedKey{L"Home", VK_HOME},           NamedKey{L"Left", VK_LEFT},           NamedKey{L"Up", VK_UP},
    NamedKey{L"Right", VK_RIGHT},         NamedKey{L"Down", VK_DOWN},           NamedKey{L"Insert", VK_INSERT},
    NamedKey{L"Delete", VK_DELETE},       NamedKey{L"Numpad0", VK_NUMPAD0},     NamedKey{L"Numpad1", VK_NUMPAD1},
    NamedKey{L"Numpad2", VK_NUMPAD2},     NamedKey{L"Numpad3", VK_NUMPAD3},     NamedKey{L"Numpad4", VK_NUMPAD4},
    NamedKey{L"Numpad5", VK_NUMPAD5},     NamedKey{L"Numpad6", VK_NUMPAD6},     NamedKey{L"Numpad7", VK_NUMPAD7},
    NamedKey{L"Numpad8", VK_NUMPAD8},     NamedKey{L"Numpad9", VK_NUMPAD9},     NamedKey{L"Multiply", VK_MULTIPLY},
    NamedKey{L"Add", VK_ADD},             NamedKey{L"Subtract", VK_SUBTRACT},   NamedKey{L"Decimal", VK_DECIMAL},
    NamedKey{L"Divide", VK_DIVIDE},       NamedKey{L"LShift", VK_LSHIFT},       NamedKey{L"RShift", VK_RSHIFT},
    NamedKey{L"LCtrl", VK_LCONTROL},      NamedKey{L"RCtrl", VK_RCONTROL},      NamedKey{L"LAlt", VK_LMENU},
    NamedKey{L"RAlt", VK_RMENU},          NamedKey{L"Semicolon", VK_OEM_1},     NamedKey{L"Equals", VK_OEM_PLUS},
    NamedKey{L"Comma", VK_OEM_COMMA},     NamedKey{L"Minus", VK_OEM_MINUS},     NamedKey{L"Period", VK_OEM_PERIOD},
    NamedKey{L"Slash", VK_OEM_2},         NamedKey{L"Grave", VK_OEM_3},         NamedKey{L"LBracket", VK_OEM_4},
    NamedKey{L"Backslash", VK_OEM_5},     NamedKey{L"RBracket", VK_OEM_6},      NamedKey{L"Quote", VK_OEM_7},
};

const wchar_t* KindName(ControlKind kind) {
    switch (kind) {
    case ControlKind::Joystick: return L"joystick";
    case ControlKind::Look: return L"look";
    default: return L"tap";
    }
}

std::filesystem::path ProfilePath(std::wstring_view package) { return ProfileFolder() / (std::wstring(package) + L".json"); }

// A package name can be a file name only when it is one (it comes from a window class).
bool SafeFileName(std::wstring_view package) {
    return !package.empty() && package.size() <= 200 && package.front() != L'.' &&
           std::ranges::all_of(package, [](wchar_t c) { return c < 0x80 && (std::iswalnum(c) || c == L'.' || c == L'_'); });
}

Result<Point> PointOf(const Json::Value& control, std::size_t index) {
    const auto x = control[L"x"].Double(), y = control[L"y"].Double();
    if (!x || !y || *x < 0 || *x > 1 || *y < 0 || *y > 1) return Fail(std::format(L"control {}: x and y from 0 to 1", index + 1));
    return Point{*x, *y};
}

Result<unsigned> KeyOf(const Json::Value& value, std::wstring_view what) {
    const auto name = value.String();
    const unsigned key = name ? KeyFromName(*name) : 0;
    if (!key) return Fail(std::format(L"{}: unknown key \"{}\"", what, name.value_or(L"")));
    return key;
}

}  // namespace

bool Profile::Looks() const noexcept {
    return std::ranges::any_of(controls, [](const Control& c) { return c.kind == ControlKind::Look; });
}

std::filesystem::path ProfileFolder() { return Bt::LogFolder() / L"keymaps"; }

unsigned KeyFromName(std::wstring_view name) {
    if (name.size() == 1) {
        const wchar_t c = static_cast<wchar_t>(std::towupper(name[0]));
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) return c;  // VK_A.. and VK_0.. are the characters
    }
    if (name.size() >= 2 && name.size() <= 3 && (name[0] == L'F' || name[0] == L'f')) {
        unsigned n = 0;
        for (const wchar_t c : name.substr(1)) {
            if (c < L'0' || c > L'9') return 0;
            n = n * 10 + static_cast<unsigned>(c - L'0');
        }
        return n >= 1 && n <= 24 ? VK_F1 + n - 1 : 0;
    }
    for (const auto& named : kNamedKeys) {
        if (_wcsnicmp(named.name, name.data(), name.size()) == 0 && named.name[name.size()] == L'\0') return named.key;
    }
    return 0;
}

std::wstring KeyName(unsigned key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::wstring(1, static_cast<wchar_t>(key));
    if (key >= VK_F1 && key <= VK_F24) return std::format(L"F{}", key - VK_F1 + 1);
    for (const auto& named : kNamedKeys) {
        if (named.key == key) return named.name;
    }
    return {};
}

bool KeyMatches(unsigned profileKey, unsigned hookKey) noexcept {
    if (profileKey == hookKey) return true;
    switch (profileKey) {
    case VK_SHIFT: return hookKey == VK_LSHIFT || hookKey == VK_RSHIFT;
    case VK_CONTROL: return hookKey == VK_LCONTROL || hookKey == VK_RCONTROL;
    case VK_MENU: return hookKey == VK_LMENU || hookKey == VK_RMENU;
    default: return false;
    }
}

Result<Profile> ParseProfile(std::string_view utf8) {
    auto json = Json::Parse(utf8);
    if (!json) return Fail(json.error());
    if (!json->IsObject()) return Fail(L"a key map is a JSON object");
    Profile profile;
    profile.package = json->StringOr(L"package");
    for (const auto& [name, target] : {std::pair{L"toggle", &profile.toggle}, std::pair{L"freeCursor", &profile.freeCursor}}) {
        if ((*json)[name].kind() == Json::Value::Kind::Null) continue;  // the default
        auto key = KeyOf((*json)[name], name);
        if (!key) return Fail(key.error());
        *target = *key;
    }
    profile.hints = (*json)[L"hints"].Bool().value_or(true);
    const auto& items = (*json)[L"controls"].Items();
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Json::Value& item = items[i];
        Control control;
        const std::wstring type = item.StringOr(L"type", L"tap");
        auto at = PointOf(item, i);
        if (!at) return Fail(at.error());
        control.at = *at;
        if (type == L"tap") {
            auto key = KeyOf(item[L"key"], std::format(L"control {}", i + 1));
            if (!key) return Fail(key.error());
            control.key = *key;
        } else if (type == L"joystick") {
            control.kind = ControlKind::Joystick;
            const auto& keys = item[L"keys"].Items();
            if (!keys.empty()) {
                if (keys.size() != 4) return Fail(std::format(L"control {}: a joystick has four keys (up, left, down, right)", i + 1));
                unsigned* const targets[] = {&control.up, &control.left, &control.down, &control.right};
                for (std::size_t k = 0; k < 4; ++k) {
                    auto key = KeyOf(keys[k], std::format(L"control {}", i + 1));
                    if (!key) return Fail(key.error());
                    *targets[k] = *key;
                }
            }
            if (const auto r = item[L"radius"].Double(); r && *r != 0) {  // 0: written before 0.2.8 (see LoadProfile)
                if (*r < 0 || *r > 0.5) return Fail(std::format(L"control {}: radius above 0, at most 0.5", i + 1));
                control.radius = *r;
            }
        } else if (type == L"look") {
            control.kind = ControlKind::Look;
            control.key = kCameraKey;
            if (item[L"key"].kind() != Json::Value::Kind::Null) {
                auto key = KeyOf(item[L"key"], std::format(L"control {}", i + 1));
                if (!key) return Fail(key.error());
                control.key = *key;
            }
            if (const auto s = item[L"sensitivity"].Double(); s && *s != 0) {
                if (*s < 0 || *s > 20) return Fail(std::format(L"control {}: sensitivity above 0, at most 20", i + 1));
                control.sensitivity = *s;
            }
        } else {
            return Fail(std::format(L"control {}: type is tap, joystick or look", i + 1));
        }
        profile.controls.push_back(control);
    }
    if (std::ranges::count_if(profile.controls, [](const Control& c) { return c.kind == ControlKind::Look; }) > 1)
        return Fail(L"one look control at most");
    if (std::ranges::count_if(profile.controls, [](const Control& c) { return c.kind == ControlKind::Joystick; }) > 1)
        return Fail(L"one joystick at most");
    return profile;
}

std::string WriteProfile(const Profile& profile) {
    Json::Array controls;
    for (const Control& c : profile.controls) {
        Json::Object item{{L"type", KindName(c.kind)}, {L"x", Json::Value::Real(c.at.x)}, {L"y", Json::Value::Real(c.at.y)}};
        if (c.kind == ControlKind::Tap) item[L"key"] = KeyName(c.key);
        if (c.kind == ControlKind::Joystick) {
            item[L"keys"] = Json::Array{KeyName(c.up), KeyName(c.left), KeyName(c.down), KeyName(c.right)};
            item[L"radius"] = Json::Value::Real(c.radius);
        }
        if (c.kind == ControlKind::Look) {
            item[L"key"] = KeyName(c.key);
            item[L"sensitivity"] = Json::Value::Real(c.sensitivity);
        }
        controls.emplace_back(std::move(item));
    }
    return Json::Write(Json::Object{{L"package", profile.package},
                                    {L"toggle", KeyName(profile.toggle)},
                                    {L"freeCursor", KeyName(profile.freeCursor)},
                                    {L"hints", profile.hints},
                                    {L"controls", std::move(controls)}});
}

Result<Profile> LoadProfile(std::wstring_view package) {
    if (!SafeFileName(package)) return Fail(std::format(L"\"{}\" is not a package name", package));
    const auto path = ProfilePath(package);
    std::ifstream in(path, std::ios::binary);
    if (!in) return Fail(std::format(L"no key map for {} ({})", package, path.wstring()));
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    auto profile = ParseProfile(text);
    if (!profile) return Fail(std::format(L"{}: {}", path.wstring(), profile.error()));
    profile->package = package;
    // WSA-Next up to 0.2.7 wrote every fraction as 0 (#89): all its controls sit in the corner. Their
    // keys stay; they are spread across the game, to be moved into place in the editor.
    auto& controls = profile->controls;
    if (!controls.empty() && std::ranges::all_of(controls, [](const Control& c) { return c.at.x == 0 && c.at.y == 0; })) {
        const double count = static_cast<double>(std::ranges::count_if(controls, [](const Control& c) { return c.kind != ControlKind::Joystick; }));
        double next = 1;
        for (Control& c : controls) c.at = c.kind == ControlKind::Joystick ? Point{0.16, 0.7} : Point{next++ / (count + 1), 0.5};
        Bt::Log("keymapper: {} has no positions (saved by WSA-Next 0.2.7 or older): its keys are spread across the game, Ctrl+Shift+K moves them",
                path.filename().string());
    }
    return profile;
}

Result<> SaveProfile(const Profile& profile) {
    if (!SafeFileName(profile.package)) return Fail(std::format(L"\"{}\" is not a package name", profile.package));
    std::error_code ec;
    std::filesystem::create_directories(ProfileFolder(), ec);
    const auto path = ProfilePath(profile.package);
    auto temp = path;
    temp += L".new";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        const std::string text = WriteProfile(profile);
        if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size()))) return Fail(ErrorText(temp.wstring(), GetLastError()));
    }
    // The key map before this save stays as <package>.json.bak (one step back, for a slip in the editor).
    auto backup = path;
    backup += L".bak";
    if (ReplaceFileW(path.c_str(), temp.c_str(), backup.c_str(), REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) return {};
    // The first save (nothing to replace yet), or a replace that failed part way: the plain move.
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return Fail(ErrorText(path.wstring(), GetLastError()));
    return {};
}

}  // namespace WN::Keymap
