// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <Windows.h>
#include "install/Privacy.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include <array>
#include <cstddef>

namespace WN::Install {
namespace {

constexpr wchar_t kConsentStore[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\";
constexpr std::array kDevices = {Device::Microphone, Device::Camera};

std::wstring ConsentKey(Device device) {
    return std::wstring(kConsentStore) + (device == Device::Microphone ? L"microphone" : L"webcam");
}

// "Allow", "Deny" or "Prompt"; empty when Windows has not written it.
std::wstring Consent(HKEY root, const std::wstring& key) {
    wchar_t text[16]{};
    DWORD size = sizeof text;
    if (RegGetValueW(root, key.c_str(), L"Value", RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) return {};
    return text;
}

// The group policy "Let Windows apps access the microphone" (camera): 1 force allow, 2 force deny,
// 0 or none: the user decides.
DWORD Policy(Device device) {
    DWORD value = 0, size = sizeof value;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Policies\\Microsoft\\Windows\\AppPrivacy",
                 device == Device::Microphone ? L"LetAppsAccessMicrophone" : L"LetAppsAccessCamera", RRF_RT_REG_DWORD, nullptr, &value,
                 &size);
    return value;
}

bool Watch(HKEY key, HANDLE event) {
    return RegNotifyChangeKeyValue(key, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, event,
                                   TRUE) == ERROR_SUCCESS;
}

}  // namespace

Access DeviceAccess(Device device) {
    const DWORD policy = Policy(device);
    if (policy == 1) return Access::Allowed;
    const std::wstring key = ConsentKey(device);
    if (policy == 2 || Consent(HKEY_LOCAL_MACHINE, key) == L"Deny") return Access::BlockedOnPc;
    if (Consent(HKEY_CURRENT_USER, key) == L"Deny") return Access::BlockedForApps;
    const std::wstring wsa = Consent(HKEY_CURRENT_USER, key + L"\\" + Config::kPackageFamily);
    if (wsa == L"Allow") return Access::Allowed;
    if (wsa == L"Deny") return Access::BlockedForWsa;
    if (wsa == L"Prompt") return Access::Ask;
    return Access::Unknown;
}

const wchar_t* SettingsPage(Device device) {
    return device == Device::Microphone ? L"ms-settings:privacy-microphone" : L"ms-settings:privacy-webcam";
}

void WatchDeviceAccess(std::stop_token stop) {
    const KernelHandle stopped(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopped) return;
    std::stop_callback onStop(stop, [event = stopped.get()] { SetEvent(event); });
    std::array<RegKey, kDevices.size()> keys;
    std::array<KernelHandle, kDevices.size()> changed;
    HANDLE waits[1 + kDevices.size()] = {stopped.get()};
    std::size_t watched[kDevices.size()]{};  // waits[1 + i] belongs to keys[watched[i]]
    DWORD count = 1;
    for (std::size_t i = 0; i < kDevices.size(); ++i) {
        changed[i].reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!changed[i] || RegOpenKeyExW(HKEY_CURRENT_USER, ConsentKey(kDevices[i]).c_str(), 0, KEY_NOTIFY, keys[i].put()) != ERROR_SUCCESS ||
            !Watch(keys[i].get(), changed[i].get()))
            continue;
        watched[count - 1] = i;
        waits[count++] = changed[i].get();
    }
    if (count == 1) return;  // nothing to watch: no consent store for this user
    for (;;) {
        const DWORD r = WaitForMultipleObjects(count, waits, FALSE, INFINITE);
        if (r <= WAIT_OBJECT_0 || r >= WAIT_OBJECT_0 + count) break;  // stopped, or the wait failed
        const std::size_t i = watched[r - WAIT_OBJECT_0 - 1];
        (void)Watch(keys[i].get(), changed[i].get());  // again before reading, so no change goes unseen
        NotifyHostChanged();
    }
}

}  // namespace WN::Install
