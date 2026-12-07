// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <objbase.h>
#include <wrl/client.h>
#include "host/Folders.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "host/Host.h"
#include "support/Common.h"
#include "support/Handle.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <format>
#include <map>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace WN::Host {
namespace {
using Microsoft::WRL::ComPtr;

// device/wsa/wsa_x86_64/folders/protocol.h
constexpr std::uint32_t kListMagic = 0x53444C46;    // 'F','L','D','S'
constexpr std::uint32_t kResultMagic = 0x53455246;  // 'F','R','E','S'
constexpr std::size_t kMaxShares = 64;
constexpr std::size_t kMaxFolderBytes = 255;  // a folder name in Android, UTF-8
constexpr std::size_t kMaxFolderChars = 80;   // what this host makes of a Windows folder's name

// WSL's Plan9ShareFlags: options after the share's name in the client's aname (uid, gid, masks: what
// the files show as in Android). No sub-paths: Android reaches the shares and nothing else.
constexpr UINT32 kAllowOptions = 0x20;
constexpr DWORD kServerEndMs = 5000;  // for the server to tear down before its job ends it

// The folders-server's requests on its standard input: a uint32 operation, a uint32 size and the
// data; each answered with an HRESULT on its standard output.
enum class Op : std::uint32_t { Init = 1, Add = 2, Remove = 3 };
constexpr std::uint32_t kMaxRequest = 64 * 1024;

// Windows' Plan9 file server (WSL's windowsdefs.idl).
MIDL_INTERFACE("7649D52D-D275-4289-901E-EB626C967ECE")
IPlan9FileSystem : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE AddShare(LPCWSTR name, HANDLE handle, UINT32 flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE RemoveShare(LPCWSTR name) = 0;
    virtual HRESULT STDMETHODCALLTYPE Pause() = 0;
    virtual HRESULT STDMETHODCALLTYPE Resume() = 0;
    virtual HRESULT STDMETHODCALLTYPE Teardown() = 0;
    virtual HRESULT STDMETHODCALLTYPE SetAllowedFiles(LPCWSTR shareName, const LPCWSTR* files, int count) = 0;
    virtual HRESULT STDMETHODCALLTYPE Init(LPCGUID vmId, ULONG port) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddSharePath(LPCWSTR name, LPCWSTR path, UINT32 flags) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateVirtioDevice(LPCWSTR vmId, IUnknown* deviceHostSupport, LPCWSTR tag, GUID* instanceId) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsRunning() = 0;
};
constexpr CLSID kPlan9FileSystem = {0xAFC7B6DE, 0xD642, 0x41B7, {0xAB, 0x0C, 0xA0, 0x10, 0x19, 0x51, 0x07, 0x41}};

HANDLE ChangedEvent() {
    static const KernelHandle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    return event.get();
}

bool SameText(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

struct NoCaseLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const { return _wcsicmp(a.c_str(), b.c_str()) < 0; }
};

// A folder's name in /sdcard/PC: its own name ("E" for a drive's root), without leading dots
// (hidden in Android) and not too long for Android's file names.
std::wstring FolderName(const std::wstring& path) {
    std::wstring trimmed = path;
    while (trimmed.size() > 3 && (trimmed.back() == L'\\' || trimmed.back() == L'/')) trimmed.pop_back();
    const std::filesystem::path p(trimmed);
    std::wstring name = p.filename().wstring();
    if (name.empty()) name = p.root_name().wstring();  // "E:"
    std::erase(name, L':');
    while (!name.empty() && (name.front() == L'.' || std::iswspace(name.front()))) name.erase(0, 1);
    if (name.size() > kMaxFolderChars) name.resize(kMaxFolderChars);
    while (!name.empty() && ToUtf8(name).size() > kMaxFolderBytes) name.pop_back();
    return name.empty() ? std::wstring(L"Folder") : name;
}

// ---- The Plan9 server's process ----

bool ReadExactly(HANDLE file, void* data, std::size_t size) {
    auto* p = static_cast<BYTE*>(data);
    while (size > 0) {
        DWORD read = 0;
        if (!ReadFile(file, p, static_cast<DWORD>(size), &read, nullptr) || read == 0) return false;
        p += read;
        size -= read;
    }
    return true;
}

bool WriteExactly(HANDLE file, const void* data, std::size_t size) {
    const auto* p = static_cast<const BYTE*>(data);
    while (size > 0) {
        DWORD written = 0;
        if (!WriteFile(file, p, static_cast<DWORD>(size), &written, nullptr) || written == 0) return false;
        p += written;
        size -= written;
    }
    return true;
}

// The token UAC gives the user's own programs, made from this host's (elevated) one: the groups that
// token holds for deny only (Administrators...) disabled, no privileges, its integrity level and
// default DACL, the user as the owner of what it creates. A restricted copy of the caller's own token
// needs no privilege to start a process with. A host that is not elevated (a standard user, UAC off)
// gives its own rights without privileges.
KernelHandle UserToken() {
    KernelHandle own;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT, own.put()))
        return {};
    auto info = [](HANDLE token, TOKEN_INFORMATION_CLASS type) {
        DWORD size = 0;
        GetTokenInformation(token, type, nullptr, 0, &size);
        std::vector<BYTE> data(size);
        if (size == 0 || !GetTokenInformation(token, type, data.data(), size, &size)) data.clear();
        return data;
    };
    TOKEN_ELEVATION_TYPE type = TokenElevationTypeDefault;
    DWORD size = 0;
    GetTokenInformation(own.get(), TokenElevationType, &type, sizeof type, &size);
    KernelHandle linked;
    if (type == TokenElevationTypeFull) {
        TOKEN_LINKED_TOKEN link{};
        if (GetTokenInformation(own.get(), TokenLinkedToken, &link, sizeof link, &size)) linked.reset(link.LinkedToken);
        if (!linked) return {};
    }

    std::vector<SID_AND_ATTRIBUTES> disable;
    const std::vector<BYTE> ownGroups = info(own.get(), TokenGroups);
    const std::vector<BYTE> userGroups = linked ? info(linked.get(), TokenGroups) : std::vector<BYTE>();
    if (linked && (ownGroups.empty() || userGroups.empty())) return {};
    if (linked) {
        const auto* mine = reinterpret_cast<const TOKEN_GROUPS*>(ownGroups.data());
        const auto* theirs = reinterpret_cast<const TOKEN_GROUPS*>(userGroups.data());
        for (DWORD i = 0; i < mine->GroupCount; ++i) {
            const SID_AND_ATTRIBUTES& group = mine->Groups[i];
            if (!(group.Attributes & SE_GROUP_ENABLED) || (group.Attributes & (SE_GROUP_INTEGRITY | SE_GROUP_LOGON_ID))) continue;
            bool usable = false;
            for (DWORD j = 0; j < theirs->GroupCount; ++j)
                if (EqualSid(group.Sid, theirs->Groups[j].Sid)) usable = !(theirs->Groups[j].Attributes & SE_GROUP_USE_FOR_DENY_ONLY);
            if (!usable) disable.push_back({group.Sid, 0});
        }
    }
    KernelHandle restricted;
    if (!CreateRestrictedToken(own.get(), DISABLE_MAX_PRIVILEGE, static_cast<DWORD>(disable.size()), disable.empty() ? nullptr : disable.data(),
                               0, nullptr, 0, nullptr, restricted.put()))
        return {};
    if (linked) {
        std::vector<BYTE> level = info(linked.get(), TokenIntegrityLevel), dacl = info(linked.get(), TokenDefaultDacl);
        if (level.empty() || !SetTokenInformation(restricted.get(), TokenIntegrityLevel, level.data(), static_cast<DWORD>(level.size()))) return {};
        if (!dacl.empty()) SetTokenInformation(restricted.get(), TokenDefaultDacl, dacl.data(), static_cast<DWORD>(dacl.size()));
    }
    if (std::vector<BYTE> user = info(own.get(), TokenUser); !user.empty()) {
        TOKEN_OWNER owner{reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid};
        SetTokenInformation(restricted.get(), TokenOwner, &owner, sizeof owner);
    }
    return restricted;
}

// "WSA-Next.exe folders-server" with the user's token, in a job that ends it with this host.
class FolderServer {
public:
    FolderServer() = default;
    FolderServer(const FolderServer&) = delete;
    FolderServer& operator=(const FolderServer&) = delete;
    ~FolderServer() { Stop(); }

    bool Start() {
        const KernelHandle token = UserToken();
        if (!token) {
            Bt::Log("windows folders: no token without administrator rights (error {})", GetLastError());
            return false;
        }
        SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
        KernelHandle childInput, childOutput;
        if (!CreatePipe(childInput.put(), m_input.put(), &inheritable, 0) || !CreatePipe(m_output.put(), childOutput.put(), &inheritable, 0))
            return false;
        SetHandleInformation(m_input.get(), HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(m_output.get(), HANDLE_FLAG_INHERIT, 0);
        // It inherits its two pipe ends and nothing else.
        HANDLE inherited[] = {childInput.get(), childOutput.get()};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<BYTE> attributes(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return false;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = childInput.get();
        startup.StartupInfo.hStdOutput = childOutput.get();
        startup.lpAttributeList = list;
        const std::wstring exe = ModulePath();
        std::wstring command = L"\"" + exe + L"\" folders-server";
        PROCESS_INFORMATION process{};
        const BOOL created =
            UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr) &&
            CreateProcessAsUserW(token.get(), exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                 CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo,
                                 &process);
        const DWORD error = GetLastError();
        DeleteProcThreadAttributeList(list);
        if (!created) {
            Bt::Log("windows folders: cannot start the file server's process (error {})", error);
            return false;
        }
        m_process.reset(process.hProcess);
        const KernelHandle thread(process.hThread);
        m_job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        if (!m_job || !SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits) ||
            !AssignProcessToJobObject(m_job.get(), m_process.get())) {
            Bt::Log("windows folders: no job for the file server's process (error {})", GetLastError());
            TerminateProcess(m_process.get(), 1);
            m_process.reset();
            return false;
        }
        m_killJob.store(m_job.get());
        ResumeThread(thread.get());
        return true;
    }

    // From another thread (a stop request): ends the process and its children at once, so a Call
    // blocked on the process's pipes returns instead of waiting for a server that does not answer.
    void Terminate() {
        if (const HANDLE job = m_killJob.load()) TerminateJobObject(job, 1);
    }

    HRESULT Call(Op op, const void* data, std::size_t size) {
        const std::uint32_t header[] = {static_cast<std::uint32_t>(op), static_cast<std::uint32_t>(size)};
        HRESULT result = E_FAIL;
        if (!m_input || !WriteExactly(m_input.get(), header, sizeof header) || !WriteExactly(m_input.get(), data, size) ||
            !ReadExactly(m_output.get(), &result, sizeof result))
            return HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE);
        return result;
    }

    HRESULT Init(const GUID& vm) {
        BYTE data[sizeof(GUID) + sizeof(std::uint32_t)];
        std::memcpy(data, &vm, sizeof vm);
        std::memcpy(data + sizeof vm, &kPlan9Port, sizeof kPlan9Port);
        return Call(Op::Init, data, sizeof data);
    }

    HRESULT Add(const std::wstring& name, const std::wstring& path) {
        std::wstring data = name;
        data.push_back(L'\0');
        data.append(path).push_back(L'\0');
        return Call(Op::Add, data.data(), data.size() * sizeof(wchar_t));
    }

    HRESULT Remove(const std::wstring& name) { return Call(Op::Remove, name.c_str(), (name.size() + 1) * sizeof(wchar_t)); }

    [[nodiscard]] HANDLE process() const { return m_process.get(); }

    // Its input ends: it tears the server down and exits; the job ends it if it does not.
    void Stop() {
        m_input.reset();
        if (m_process) WaitForSingleObject(m_process.get(), kServerEndMs);
        m_killJob.store(nullptr);
        m_job.reset();
        m_process.reset();
        m_output.reset();
    }

private:
    KernelHandle m_job, m_process, m_input, m_output;
    std::atomic<HANDLE> m_killJob{nullptr};  // m_job for Terminate(), which runs on another thread
};

// ---- Android's side ----

bool SendAll(SOCKET s, const std::string& data) {
    for (std::size_t done = 0; done < data.size();) {
        const int sent = send(s, data.data() + done, static_cast<int>(data.size() - done), 0);
        if (sent <= 0) return false;
        done += static_cast<std::size_t>(sent);
    }
    return true;
}

bool RecvAll(SOCKET s, void* data, std::size_t size) {
    auto* p = static_cast<char*>(data);
    while (size > 0) {
        const int n = recv(s, p, static_cast<int>(size), 0);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

template <class T>
void Append(std::string& out, const T& value) {
    out.append(reinterpret_cast<const char*>(&value), sizeof value);
}

void AppendText(std::string& out, const std::string& text) {
    Append(out, static_cast<std::uint16_t>(text.size()));
    out += text;
}

// Android's answers: a share mounted or not.
void ReadResults(SOCKET control) {
    for (;;) {
        std::uint32_t magic = 0;
        std::uint16_t size = 0;
        std::int32_t error = 0;
        std::string folder;
        if (!RecvAll(control, &magic, sizeof magic) || magic != kResultMagic || !RecvAll(control, &size, sizeof size)) return;
        folder.resize(size);
        if (!RecvAll(control, folder.data(), size) || !RecvAll(control, &error, sizeof error)) return;
        if (error == 0) Bt::Log("windows folders: /sdcard/PC/{} mounted", folder);
        else Bt::Log("windows folders: Android cannot mount /sdcard/PC/{} (errno {})", folder, error);
    }
}

// Blocks until the connection ends (Android or WSA ended, or a stop shut it down).
void WaitForEnd(SOCKET control) {
    char rest;
    while (recv(control, &rest, 1, 0) > 0) {
    }
}

// One connection to wsa-folders: the shares while it lasts.
void Session(SOCKET control, std::stop_token stop) {
    const auto vm = Guest::FindWsaVm();
    if (!vm) return;
    FolderServer server;
    // A stop ends the file server's process: a request to it that is blocked on its pipes (a server
    // that hangs) then fails at once, and the host's follow() can join this thread. Declared after
    // `server`, so it is gone before the server is.
    const std::stop_callback killOnStop(stop, [&server] { server.Terminate(); });
    HRESULT hr = E_FAIL;
    if (server.Start()) {
        if (stop.stop_requested()) server.Terminate();  // asked to stop before the process had its job
        hr = server.Init(vm->id);
    }
    if (FAILED(hr)) {
        if (!stop.stop_requested())
            Bt::Log("windows folders: Windows' Plan9 file server did not start (0x{:08X})", static_cast<std::uint32_t>(hr));
        WaitForEnd(control);  // a session that ends would be connected again at once
        return;
    }
    Bt::Log("windows folders: Windows' Plan9 file server runs for WSA's VM (vsock port 0x{:08X})", kPlan9Port);

    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle ended(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    std::jthread reader([control, event = ended.get()] {
        ReadResults(control);
        SetEvent(event);
    });

    struct Served {
        std::wstring share;   // its name in the Plan9 server
        std::wstring folder;  // its name in /sdcard/PC
    };
    std::map<std::wstring, Served, NoCaseLess> served;  // by Windows path
    unsigned next = 1;
    std::string sent;
    for (;;) {
        if (stop.stop_requested()) break;
        std::vector<WindowsShare> wanted = WindowsShares();
        if (wanted.size() > kMaxShares) {
            Bt::Log("windows folders: {} shares, the first {} are served", wanted.size(), kMaxShares);
            wanted.resize(kMaxShares);
        }
        std::vector<std::wstring> removed;
        for (auto it = served.begin(); it != served.end();) {
            if (std::ranges::any_of(wanted, [&](const WindowsShare& w) { return SameText(w.path, it->first); })) {
                ++it;
                continue;
            }
            removed.push_back(it->second.share);
            it = served.erase(it);
        }
        for (const WindowsShare& share : wanted) {
            if (const auto it = served.find(share.path); it != served.end()) {
                it->second.folder = share.name;  // another share took or left its name
                continue;
            }
            const std::wstring name = std::format(L"wsa{}", next++);
            if (const HRESULT added = server.Add(name, share.path); FAILED(added)) {
                Bt::Log("windows folders: cannot share {} (0x{:08X})", ToUtf8(share.path), static_cast<std::uint32_t>(added));
                continue;
            }
            served.emplace(share.path, Served{name, share.name});
        }
        std::string list;
        Append(list, kListMagic);
        Append(list, static_cast<std::uint32_t>(served.size()));
        for (const auto& [path, share] : served) {
            AppendText(list, ToUtf8(share.share));
            AppendText(list, ToUtf8(share.folder));
        }
        if (list != sent) {
            if (!SendAll(control, list)) break;
            sent = std::move(list);
            std::string names;
            for (const auto& [path, share] : served) names += (names.empty() ? "" : ", ") + ToUtf8(share.folder);
            Bt::Log("windows folders: shared in /sdcard/PC: {}", names.empty() ? std::string("nothing") : names);
        }
        for (const std::wstring& name : removed) server.Remove(name);  // Android has unmounted it

        const HANDLE events[] = {stopEvent.get(), ChangedEvent(), ended.get(), server.process()};
        const DWORD wait = WaitForMultipleObjects(4, events, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0 + 1) continue;
        if (wait == WAIT_OBJECT_0 + 3) {
            DWORD code = 0;
            GetExitCodeProcess(server.process(), &code);
            Bt::Log("windows folders: the file server's process ended (exit code 0x{:08X})", code);
            const HANDLE end[] = {stopEvent.get(), ended.get()};  // not started again until WSA or the setting ends
            WaitForMultipleObjects(2, end, FALSE, INFINITE);
        }
        break;
    }
    shutdown(control, SD_BOTH);
    CancelIoEx(reinterpret_cast<HANDLE>(control), nullptr);
    reader.join();
}

}  // namespace

std::vector<WindowsShare> WindowsShares() {
    std::vector<WindowsShare> shares;
    if (WindowsDrivesEnabled()) {
        const DWORD drives = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if (!(drives & (1u << i))) continue;
            const std::wstring root{static_cast<wchar_t>(L'A' + i), L':', L'\\'};
            if (GetDriveTypeW(root.c_str()) == DRIVE_FIXED) shares.push_back({root.substr(0, 1), root});
        }
    }
    for (const std::wstring& path : WindowsFolders()) {
        if (std::ranges::any_of(shares, [&](const WindowsShare& s) { return SameText(s.path, path); })) continue;
        std::wstring name = FolderName(path);
        const std::wstring base = name;
        for (int n = 2; std::ranges::any_of(shares, [&](const WindowsShare& s) { return SameText(s.name, name); }); ++n)
            name = std::format(L"{} ({})", base, n);
        shares.push_back({name, path});
    }
    return shares;
}

void RunWindowsFolders(std::stop_token stop) {
    Guest::Serve(
        kFoldersPort, "Windows folders", [](std::uintptr_t socket, std::stop_token s) { Session(static_cast<SOCKET>(socket), s); }, stop);
}

void WindowsFoldersChanged() { SetEvent(ChangedEvent()); }

int RunFolderServer() {
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE), output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!input || input == INVALID_HANDLE_VALUE || !output || output == INVALID_HANDLE_VALUE) return 2;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return 3;
    {
        ComPtr<IPlan9FileSystem> server;
        const HRESULT created = CoCreateInstance(kPlan9FileSystem, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(server.GetAddressOf()));
        bool running = false;
        for (;;) {
            std::uint32_t header[2] = {};
            if (!ReadExactly(input, header, sizeof header) || header[1] > kMaxRequest) break;
            std::vector<BYTE> data(header[1]);
            if (!data.empty() && !ReadExactly(input, data.data(), data.size())) break;
            // The texts: NUL-terminated UTF-16 strings, one after the other.
            std::vector<std::wstring> texts;
            for (std::size_t at = 0; at + sizeof(wchar_t) <= data.size();) {
                const auto* text = reinterpret_cast<const wchar_t*>(data.data() + at);
                const std::size_t chars = wcsnlen(text, (data.size() - at) / sizeof(wchar_t));
                texts.emplace_back(text, chars);
                at += (chars + 1) * sizeof(wchar_t);
            }
            HRESULT hr = created;
            if (SUCCEEDED(hr)) {
                switch (static_cast<Op>(header[0])) {
                case Op::Init:
                    if (data.size() != sizeof(GUID) + sizeof(std::uint32_t) || running) {
                        hr = E_INVALIDARG;
                        break;
                    }
                    {
                        GUID vm;
                        std::uint32_t port;
                        std::memcpy(&vm, data.data(), sizeof vm);
                        std::memcpy(&port, data.data() + sizeof vm, sizeof port);
                        hr = server->Init(&vm, port);
                        if (SUCCEEDED(hr)) hr = server->Resume();  // without it the server takes no connection
                        running = SUCCEEDED(hr);
                    }
                    break;
                case Op::Add:
                    hr = running && texts.size() == 2 ? server->AddSharePath(texts[0].c_str(), texts[1].c_str(), kAllowOptions) : E_INVALIDARG;
                    break;
                case Op::Remove: hr = running && texts.size() == 1 ? server->RemoveShare(texts[0].c_str()) : E_INVALIDARG; break;
                default: hr = E_INVALIDARG; break;
                }
            }
            if (!WriteExactly(output, &hr, sizeof hr)) break;
        }
        if (server && running) server->Teardown();
    }
    CoUninitialize();
    return 0;
}

}  // namespace WN::Host
