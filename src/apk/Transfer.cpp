// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <sddl.h>
#include <ShlObj.h>
#include <wrl/client.h>
#include "apk/Transfer.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "install/Package.h"
#include "install/Traces.h"
#include "resources/resource.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Text.h"
#include <algorithm>
#include <atomic>
#include <cwchar>
#include <filesystem>
#include <initializer_list>
#include <format>
#include <memory>
#include <thread>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace WN::Apk {
namespace {

// android/device/wsa/wsa_x86_64/elevate/protocol.h
constexpr std::uint32_t kInstallMagic = 0x49415357;  // 'W','S','A','I'
constexpr std::uint32_t kQueryMagic = 0x51415357;    // 'W','S','A','Q'
constexpr std::uint32_t kListMagic = 0x4C415357;     // 'W','S','A','L'
constexpr std::uint32_t kUninstallMagic = 0x55415357;  // 'W','S','A','U'
constexpr std::uint32_t kClearMagic = 0x43415357;    // 'W','S','A','C'
constexpr std::uint32_t kDeveloperMagic = 0x44415357;  // 'W','S','A','D'
constexpr std::uint32_t kInstalledPackagesMagic = 0x50415357;  // 'W','S','A','P'
constexpr std::uint32_t kInstallVersion = 1;
constexpr char kReceived = 'R', kDone = 'O', kNotInstalled = 'N';
// Client -> host on the pipe, first: what it wants. An installation may start Android; a query
// about the installed version only asks an Android that runs.
constexpr char kInstallRequest = 'I', kQueryRequest = 'Q';
// Host -> client on the pipe, before the relay: Android is being started, connected, not reached.
constexpr char kStarting = 'A', kConnected = 'C', kNoAndroid = 'N';
// How long Android may take to listen: started now (a cold boot), or already running; a query
// takes only an Android that listens at once.
constexpr unsigned kBootLimitMs = 180000, kRunningLimitMs = 60000, kQueryLimitMs = 3000;
// How long a second installation waits for the first one to end.
constexpr DWORD kBusyWaitMs = 30000;

std::wstring PipeName(DWORD session) { return std::format(L"\\\\.\\pipe\\WSA-Next.Apk.{}", session); }

DWORD OwnSession() {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return session;
}

void PutU32(std::string& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 0xFF);
}
void PutU64(std::string& out, std::uint64_t v) {
    PutU32(out, static_cast<std::uint32_t>(v));
    PutU32(out, static_cast<std::uint32_t>(v >> 32));
}

// --- client --------------------------------------------------------------------------------------

class Channel {
public:
    virtual ~Channel() = default;
    virtual bool Write(const void* data, std::size_t size) = 0;
    virtual bool Read(void* data, std::size_t size) = 0;
    virtual void Cancel() = 0;  // from another thread: the blocked call returns false
};

class PipeChannel final : public Channel {
public:
    explicit PipeChannel(HANDLE pipe) : m_pipe(pipe) {}
    bool Write(const void* data, std::size_t size) override {
        const auto* p = static_cast<const std::uint8_t*>(data);
        while (size && !m_canceled) {
            DWORD written = 0;
            if (!WriteFile(m_pipe.get(), p, static_cast<DWORD>(std::min<std::size_t>(size, 1u << 20)), &written, nullptr) || written == 0) return false;
            p += written;
            size -= written;
        }
        return size == 0;
    }
    bool Read(void* data, std::size_t size) override {
        auto* p = static_cast<std::uint8_t*>(data);
        while (size && !m_canceled) {
            DWORD read = 0;
            if (!ReadFile(m_pipe.get(), p, static_cast<DWORD>(size), &read, nullptr) || read == 0) return false;
            p += read;
            size -= read;
        }
        return size == 0;
    }
    void Cancel() override {
        m_canceled = true;
        CancelIoEx(m_pipe.get(), nullptr);
    }

private:
    FileHandle m_pipe;
    std::atomic<bool> m_canceled{false};
};

class SocketChannel final : public Channel {
public:
    explicit SocketChannel(SOCKET s) : m_socket(s) {}
    ~SocketChannel() override { closesocket(m_socket); }
    bool Write(const void* data, std::size_t size) override {
        const auto* p = static_cast<const char*>(data);
        while (size) {
            const int n = send(m_socket, p, static_cast<int>(std::min<std::size_t>(size, 1u << 20)), 0);
            if (n <= 0) return false;
            p += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }
    bool Read(void* data, std::size_t size) override {
        auto* p = static_cast<char*>(data);
        while (size) {
            const int n = recv(m_socket, p, static_cast<int>(size), 0);
            if (n <= 0) return false;
            p += n;
            size -= static_cast<std::size_t>(n);
        }
        return true;
    }
    void Cancel() override {
        shutdown(m_socket, SD_BOTH);
        CancelIoEx(reinterpret_cast<HANDLE>(m_socket), nullptr);
    }

private:
    SOCKET m_socket;
};

// Android's answer: a status byte (kReceived first, once every byte arrived), its length, its text.
Result<std::wstring> ReadAnswer(Channel& channel, const StageFn& progress, std::uint64_t total) {
    char status = 0;
    if (!channel.Read(&status, 1)) return Fail(Text::Get(IDS_APK_LOST));
    if (status == kReceived) {
        progress(Stage::Installing, total, total);
        if (!channel.Read(&status, 1)) return Fail(Text::Get(IDS_APK_LOST));
    }
    std::uint8_t length[2] = {};
    if (!channel.Read(length, 2)) return Fail(Text::Get(IDS_APK_LOST));
    std::string message(static_cast<std::size_t>(length[0] | length[1] << 8), '\0');
    if (!message.empty() && !channel.Read(message.data(), message.size())) return Fail(Text::Get(IDS_APK_LOST));
    const std::wstring text = FromUtf8(message);
    if (status == kDone) return text;
    return Fail(text.empty() ? Text::Get(IDS_APK_LOST) : text);
}

// --- host ----------------------------------------------------------------------------------------

// One overlapped read or write on the host's end of the pipe; false when it failed or one of
// `abort` was set first.
bool PipeIo(HANDLE pipe, HANDLE event, bool write, void* data, DWORD size, DWORD& done, std::initializer_list<HANDLE> abort) {
    OVERLAPPED io{};
    io.hEvent = event;
    ResetEvent(event);
    done = 0;
    const BOOL started = write ? WriteFile(pipe, data, size, nullptr, &io) : ReadFile(pipe, data, size, nullptr, &io);
    if (!started && GetLastError() != ERROR_IO_PENDING) return false;
    std::vector<HANDLE> events{event};
    events.insert(events.end(), abort.begin(), abort.end());
    if (WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &io);
        GetOverlappedResult(pipe, &io, &done, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &io, &done, FALSE) && done > 0;
}

bool PipeWriteAll(HANDLE pipe, HANDLE event, const void* data, std::size_t size, HANDLE stopEvent) {
    auto* p = static_cast<std::uint8_t*>(const_cast<void*>(data));
    while (size) {
        DWORD written = 0;
        if (!PipeIo(pipe, event, true, p, static_cast<DWORD>(size), written, {stopEvent})) return false;
        p += written;
        size -= written;
    }
    return true;
}

void Relay(HANDLE pipe, HANDLE stopEvent, std::stop_token stop) {
    const KernelHandle writeEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)), readEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle finished(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!writeEvent || !readEvent || !finished) return;
    auto tell = [&](char c) { return PipeWriteAll(pipe, writeEvent.get(), &c, 1, stopEvent); };

    // What the client wants: an installation, or the installed version (only from an Android that
    // runs now: WSA is not started for a question).
    char request = 0;
    DWORD got = 0;
    if (!PipeIo(pipe, readEvent.get(), false, &request, 1, got, {stopEvent}) || (request != kInstallRequest && request != kQueryRequest)) return;
    const bool query = request == kQueryRequest;
    const bool running = Guest::FindWsaVm().has_value();
    if (query && !running) {
        (void)tell(kNoAndroid);
        FlushFileBuffers(pipe);
        return;
    }

    // Until Android listens the client sends nothing: a read that completes means it went away.
    std::stop_source waiting;
    const std::stop_callback forward(stop, [&] { waiting.request_stop(); });
    std::uint8_t probe = 0;
    OVERLAPPED io{};
    io.hEvent = readEvent.get();
    // Anything but a pending read (the client is gone, or it sent a byte out of turn) ends it here,
    // before Android is started for no one.
    if (ReadFile(pipe, &probe, 1, nullptr, &io) || GetLastError() != ERROR_IO_PENDING) return;
    std::jthread watch([&] {
        const HANDLE events[] = {readEvent.get(), finished.get()};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0) waiting.request_stop();
    });
    const unsigned limit = query ? kQueryLimitMs : running ? kRunningLimitMs : kBootLimitMs;
    const SOCKET s = static_cast<SOCKET>(Guest::ConnectWhenReady(kInstallPort, waiting.get_token(), limit, [&] {
        if (query) return;  // Android is not started for a question
        Bt::Log("apk: starting Android");
        (void)tell(kStarting);
        (void)Install::StartAndroid();
    }));
    SetEvent(finished.get());
    watch.join();
    ResetEvent(finished.get());
    CancelIoEx(pipe, &io);
    DWORD ignored = 0;
    GetOverlappedResult(pipe, &io, &ignored, TRUE);
    if (s == INVALID_SOCKET) {
        if (!waiting.stop_requested()) {
            if (!query) Bt::Log("apk: Android does not listen on vsock port 0x{:08X}", kInstallPort);
            (void)tell(kNoAndroid);
            FlushFileBuffers(pipe);
        }
        return;
    }
    const std::stop_callback cancel(stop, [s] {
        shutdown(s, SD_BOTH);
        CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
    });
    if (!tell(kConnected)) {
        closesocket(s);
        return;
    }
    if (!query) Bt::Log("apk: relaying a request to Android");
    // Client -> Android on its own thread; Android -> client here until Android closes.
    std::jthread up([&] {
        std::vector<std::uint8_t> buffer(1u << 18);
        for (;;) {
            DWORD read = 0;
            if (!PipeIo(pipe, readEvent.get(), false, buffer.data(), static_cast<DWORD>(buffer.size()), read, {stopEvent, finished.get()})) break;
            const char* p = reinterpret_cast<const char*>(buffer.data());
            for (DWORD left = read; left;) {
                const int n = send(s, p, static_cast<int>(left), 0);
                if (n <= 0) return;
                p += n;
                left -= static_cast<DWORD>(n);
            }
        }
        shutdown(s, SD_SEND);  // the client went away: Android stops receiving
    });
    std::vector<char> buffer(4096);
    for (;;) {
        const int n = recv(s, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (n <= 0 || !PipeWriteAll(pipe, writeEvent.get(), buffer.data(), static_cast<std::size_t>(n), stopEvent)) break;
    }
    SetEvent(finished.get());
    up.join();
    closesocket(s);
    FlushFileBuffers(pipe);
    if (!query) Bt::Log("apk: request relayed");
}

// The pipe: this user (not elevated too) and SYSTEM, reading and writing but not creating
// instances; medium integrity; no remote clients.
std::wstring PipeSecurity() {
    HANDLE token = nullptr;
    std::wstring sid;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<std::uint8_t> buffer(size);
        PWSTR text = nullptr;
        if (size && GetTokenInformation(token, TokenUser, buffer.data(), size, &size) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) {
            sid = text;
            LocalFree(text);
        }
        CloseHandle(token);
    }
    if (sid.empty()) return {};
    return std::format(L"D:P(A;;GA;;;SY)(A;;0x12019b;;;{})S:(ML;;NW;;;ME)", sid);
}

// A connection to Android's installer: through the host's pipe, which relays it, or - elevated and
// without a host (an unsigned build runs none) - straight over vsock. A query does not wait for
// another installation and never starts Android.
Result<std::unique_ptr<Channel>> OpenChannel(bool query, const StageFn& progress, std::uint64_t total, std::stop_token stop) {
    // No virtual machine can run at all: say why now instead of waiting out Android's start.
    if (!query && Install::VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));
    const std::wstring name = PipeName(OwnSession());
    auto open = [&] {
        return CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    };
    HANDLE pipe = open();
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        // Another app is being installed: its turn ends when the host takes the next client.
        if (query || !WaitNamedPipeW(name.c_str(), kBusyWaitMs)) return Fail(Text::Get(IDS_APK_BUSY));
        pipe = open();
        if (pipe == INVALID_HANDLE_VALUE) return Fail(Text::Get(IDS_APK_BUSY));
    }
    if (pipe != INVALID_HANDLE_VALUE) {
        auto channel = std::make_unique<PipeChannel>(pipe);
        PipeChannel* const raw = channel.get();  // stays valid when the owner moves
        const std::stop_callback cancel(stop, [raw] { raw->Cancel(); });
        const char request = query ? kQueryRequest : kInstallRequest;
        if (!channel->Write(&request, 1)) return Fail(Text::Get(IDS_APK_LOST));
        for (;;) {
            char c = 0;
            if (!channel->Read(&c, 1)) return Fail(Text::Get(stop.stop_requested() ? IDS_CANCELED : IDS_APK_LOST));
            if (c == kConnected) break;
            if (c != kStarting) return Fail(Text::Get(IDS_APK_NO_ANDROID));
            progress(Stage::StartingAndroid, 0, total);
        }
        return std::unique_ptr<Channel>(std::move(channel));
    }
    if (!IsElevated()) return Fail(Text::Get(IDS_APK_NO_HOST));
    const bool running = Guest::FindWsaVm().has_value();
    if (query && !running) return Fail(Text::Get(IDS_APK_NO_ANDROID));
    const SOCKET s = static_cast<SOCKET>(Guest::ConnectWhenReady(kInstallPort, stop, query ? kQueryLimitMs : running ? kRunningLimitMs : kBootLimitMs, [&] {
        if (query) return;
        progress(Stage::StartingAndroid, 0, total);
        (void)Install::StartAndroid();
    }));
    if (s == INVALID_SOCKET) return Fail(Text::Get(stop.stop_requested() ? IDS_CANCELED : IDS_APK_NO_ANDROID));
    return std::unique_ptr<Channel>(std::make_unique<SocketChannel>(s));
}

}  // namespace

std::optional<InstalledVersion> QueryInstalled(const std::wstring& package, bool& known) {
    known = false;
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    struct WsaExit {
        ~WsaExit() { WSACleanup(); }
    } wsaExit;
    auto channel = OpenChannel(true, [](Stage, std::uint64_t, std::uint64_t) {}, 0, {});
    if (!channel) return std::nullopt;
    const std::string name = ToUtf8(package);
    std::string head;
    PutU32(head, kQueryMagic);
    PutU32(head, kInstallVersion);
    PutU32(head, 0);
    PutU32(head, static_cast<std::uint32_t>(name.size()));
    head += name;
    char status = 0;
    std::uint8_t length[2] = {};
    if (!(*channel)->Write(head.data(), head.size()) || !(*channel)->Read(&status, 1) || !(*channel)->Read(length, 2)) return std::nullopt;
    std::string text(static_cast<std::size_t>(length[0] | length[1] << 8), '\0');
    if (!text.empty() && !(*channel)->Read(text.data(), text.size())) return std::nullopt;
    if (status == kNotInstalled) {
        known = true;
        return std::nullopt;
    }
    if (status != kDone) return std::nullopt;  // Android is still starting
    // "<versionCode>\n<versionName>"
    const std::size_t line = text.find('\n');
    const std::string code = text.substr(0, line);
    if (code.empty() || code.size() > 19 || code.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    known = true;
    return InstalledVersion{std::stoull(code), line == std::string::npos ? std::wstring() : FromUtf8(text.substr(line + 1))};
}

namespace {

// One request without files (a list, an uninstallation, clearing data): its answer's text.
// `startAndroid` false: asked like a version query, only from an Android that runs now.
Result<std::wstring> Request(std::uint32_t magic, const std::wstring& package, std::stop_token stop, bool startAndroid = true) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    struct WsaExit {
        ~WsaExit() { WSACleanup(); }
    } wsaExit;
    auto opened = OpenChannel(!startAndroid, [](Stage, std::uint64_t, std::uint64_t) {}, 0, stop);
    if (!opened) return std::unexpected(opened.error());
    const std::unique_ptr<Channel> channel = std::move(*opened);
    const std::stop_callback cancel(stop, [&] { channel->Cancel(); });
    const std::string name = ToUtf8(package);
    std::string head;
    PutU32(head, magic);
    PutU32(head, kInstallVersion);
    PutU32(head, 0);
    PutU32(head, static_cast<std::uint32_t>(name.size()));
    head += name;
    if (!channel->Write(head.data(), head.size())) return Fail(Text::Get(stop.stop_requested() ? IDS_CANCELED : IDS_APK_LOST));
    return ReadAnswer(*channel, [](Stage, std::uint64_t, std::uint64_t) {}, 0);
}

void DeleteLauncherShortcut(const LauncherApp& app) {
    std::error_code ec;
    if (std::filesystem::remove(app.shortcut, ec))
        SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, app.shortcut.c_str(), nullptr);
}

}  // namespace

namespace {

// WSA's app execution alias, the program of WsaClient's shortcuts.
std::filesystem::path WsaClientAlias() {
    PWSTR local = nullptr;
    std::filesystem::path alias;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        alias = std::filesystem::path(local) / L"Microsoft" / L"WindowsApps" / Config::kPackageFamily / L"WsaClient.exe";
    CoTaskMemFree(local);
    return alias;
}

void CollectLauncherApps(const std::filesystem::path& shortcuts, const std::filesystem::path& alias, std::vector<LauncherApp>& found) {
    if (shortcuts.empty()) return;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(shortcuts, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != L".lnk") continue;
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        Microsoft::WRL::ComPtr<IPersistFile> file;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) ||
            FAILED(link.As(&file)) || FAILED(file->Load(it->path().c_str(), STGM_READ)))
            continue;
        wchar_t arguments[1024]{};
        if (FAILED(link->GetArguments(arguments, 1024))) continue;
        const std::wstring_view text(arguments);
        const std::size_t at = text.find(L"wsa://");
        if (at == std::wstring_view::npos) continue;
        std::wstring package(text.substr(at + 6));
        package = package.substr(0, package.find_first_of(L" \"/"));
        // "system": WSA-Next's own entry for Android's Settings starts Android itself, not an app.
        if (package.empty() || package == L"system") continue;
        // A shortcut in two folders for a moment (moved while WsaClient wrote it again): once.
        if (std::ranges::any_of(found, [&](const LauncherApp& app) { return app.package == package; })) continue;
        wchar_t icon[MAX_PATH]{};
        int index = 0;
        if (FAILED(link->GetIconLocation(icon, MAX_PATH, &index))) icon[0] = 0;
        wchar_t target[MAX_PATH * 2]{};
        const bool wsaAlias = !alias.empty() && text == L"/launch wsa://" + package &&
            link->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH) == S_OK &&
            _wcsicmp(target, alias.c_str()) == 0;
        found.push_back({std::move(package), it->path().stem().wstring(), it->path(), icon, index, wsaAlias});
    }
}

}  // namespace

// WSA's Start menu shortcuts of Android apps: "<label>.lnk" starting "WsaClient ... wsa://<package>".
std::vector<LauncherApp> LauncherApps() {
    std::vector<LauncherApp> found;
    PWSTR programs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs))) return found;
    const std::filesystem::path folder = programs;
    CoTaskMemFree(programs);
    const std::filesystem::path alias = WsaClientAlias();
    // Also those in the Start menu folder chosen for them (#53) and those WSA-Next keeps out of the
    // Start menu while Android apps stay out of Windows (#51). The Start menu's own come first: a
    // shortcut WsaClient has just written again there is the newest.
    for (const std::filesystem::path& shortcuts : {folder, Install::AppsStartMenuFolder(), Install::HiddenShortcutsFolder()})
        CollectLauncherApps(shortcuts, alias, found);
    return found;
}

std::vector<LauncherApp> LauncherAppsIn(const std::filesystem::path& folder) {
    std::vector<LauncherApp> found;
    CollectLauncherApps(folder, WsaClientAlias(), found);
    return found;
}

void ReconcileLauncherApps(std::vector<LauncherApp>& apps, std::stop_token stop) {
    // Read before Android is asked, like `apps`: WsaClient writes an app's records only once its
    // package is installed, so a record read here whose package the answer lacks is a removed app's.
    const auto traces = Install::AndroidAppTraces();
    if (traces.empty() && std::ranges::none_of(apps, &LauncherApp::wsaAlias)) return;
    auto answer = Request(kInstalledPackagesMagic, {}, stop, false);
    if (!answer || stop.stop_requested()) return;
    std::unordered_set<std::wstring_view> packages;
    std::wstring_view remaining(*answer);
    while (!remaining.empty()) {
        const auto end = remaining.find(L'\n');
        auto line = remaining.substr(0, end);
        if (line.ends_with(L'\r')) line.remove_suffix(1);
        if (!line.starts_with(L"package:") || line.size() == 8) return;
        packages.insert(line.substr(8));
        if (end == std::wstring_view::npos) break;
        remaining.remove_prefix(end + 1);
    }
    // Settings is always installed. An empty or partial answer must never remove anything.
    if (!packages.contains(L"com.android.settings")) return;
    std::erase_if(apps, [&](const LauncherApp& app) {
        if (stop.stop_requested() || !app.wsaAlias || packages.contains(app.package)) return false;
        DeleteLauncherShortcut(app);
        return true;
    });
    for (const auto& package : traces)
        if (!stop.stop_requested() && !packages.contains(package)) Install::RemoveAndroidAppTraces(package);
}

Result<std::vector<AppEntry>> ListApps(std::stop_token stop, bool startAndroid) {
    auto text = Request(kListMagic, {}, stop, startAndroid);
    if (!text) return std::unexpected(text.error());
    const auto shortcuts = LauncherApps();
    std::vector<AppEntry> apps;
    std::size_t at = 0;
    while (at < text->size()) {
        const std::size_t end = text->find(L'\n', at);
        const std::wstring line = text->substr(at, end == std::wstring::npos ? std::wstring::npos : end - at);
        at = end == std::wstring::npos ? text->size() : end + 1;
        const std::size_t space = line.find(L' ');
        if (line.empty()) continue;
        AppEntry app;
        app.package = line.substr(0, space);
        // "<package> <versionCode> <label>"; older Android releases send no label.
        std::wstring named;
        if (space != std::wstring::npos) {
            wchar_t* rest = nullptr;
            app.versionCode = std::wcstoull(line.c_str() + space + 1, &rest, 10);
            if (rest && *rest == L' ') named = rest + 1;
        }
        for (const LauncherApp& s : shortcuts)
            if (s.package == app.package) app.label = s.label;  // as the Start menu shows it
        if (app.label.empty() && named != app.package) app.label = std::move(named);  // Android's own
        apps.push_back(std::move(app));
    }
    std::ranges::sort(apps, [](const AppEntry& a, const AppEntry& b) {
        const std::wstring& x = a.label.empty() ? a.package : a.label;
        const std::wstring& y = b.label.empty() ? b.package : b.label;
        return CompareStringOrdinal(x.c_str(), -1, y.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    return apps;
}

Result<std::wstring> UninstallApp(const std::wstring& package, std::stop_token stop) {
    auto answer = Request(kUninstallMagic, package, stop);
    if (answer) {
        // The guest may finish the uninstall without WsaClient removing its Start menu link and its
        // "Installed apps" entry (#40).
        for (const LauncherApp& app : LauncherApps()) {
            if (app.wsaAlias && app.package == package) DeleteLauncherShortcut(app);
        }
        Install::RemoveAndroidAppTraces(package);
    }
    return answer;
}

Result<std::wstring> ClearAppData(const std::wstring& package, std::stop_token stop) { return Request(kClearMagic, package, stop); }

bool ApplyDeveloperMode(bool enabled) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    struct WsaExit {
        ~WsaExit() { WSACleanup(); }
    } wsaExit;
    auto channel = OpenChannel(true, [](Stage, std::uint64_t, std::uint64_t) {}, 0, {});  // never starts Android
    if (!channel) return false;
    std::string head;
    PutU32(head, kDeveloperMagic);
    PutU32(head, kInstallVersion);
    PutU32(head, enabled ? 1 : 0);
    PutU32(head, 0);
    char status = 0;
    std::uint8_t length[2] = {};
    if (!(*channel)->Write(head.data(), head.size()) || !(*channel)->Read(&status, 1) || !(*channel)->Read(length, 2)) return false;
    std::string text(static_cast<std::size_t>(length[0] | length[1] << 8), '\0');
    if (!text.empty() && !(*channel)->Read(text.data(), text.size())) return false;
    return status == kDone;
}

bool HostListening() {
    const std::wstring name = PipeName(OwnSession());
    return WaitNamedPipeW(name.c_str(), 1) || GetLastError() != ERROR_FILE_NOT_FOUND;
}

Result<std::wstring> Install(const Bundle& bundle, const StageFn& progress, std::stop_token stop) {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    struct WsaExit {
        ~WsaExit() { WSACleanup(); }
    } wsaExit;
    progress(Stage::Connecting, 0, 0);
    const std::uint64_t total = bundle.TotalBytes();
    auto opened = OpenChannel(false, progress, total, stop);
    if (!opened) return std::unexpected(opened.error());
    const std::unique_ptr<Channel> channel = std::move(*opened);
    const std::stop_callback cancel(stop, [&] { channel->Cancel(); });
    auto lost = [&] { return Fail(Text::Get(stop.stop_requested() ? IDS_CANCELED : IDS_APK_LOST)); };

    const std::string package = ToUtf8(bundle.package);
    std::string head;
    PutU32(head, kInstallMagic);
    PutU32(head, kInstallVersion);
    PutU32(head, static_cast<std::uint32_t>(bundle.parts.size()));
    PutU32(head, static_cast<std::uint32_t>(package.size()));
    head += package;
    if (!channel->Write(head.data(), head.size())) return lost();
    std::uint64_t done = 0;
    progress(Stage::Sending, 0, total);
    for (const Part& part : bundle.parts) {
        const std::string fileName = ToUtf8(part.name);
        std::string entry;
        PutU32(entry, part.obb ? 1u : 0u);
        PutU32(entry, static_cast<std::uint32_t>(fileName.size()));
        PutU64(entry, part.size);
        entry += fileName;
        bool broken = !channel->Write(entry.data(), entry.size());
        if (!broken) {
            const auto copied = bundle.Copy(part, [&](std::span<const std::uint8_t> bytes) {
                if (stop.stop_requested() || !channel->Write(bytes.data(), bytes.size())) {
                    broken = true;
                    return false;
                }
                done += bytes.size();
                progress(Stage::Sending, done, total);
                return true;
            });
            if (!copied && !broken) return std::unexpected(copied.error());  // the file could not be read
        }
        if (broken) {
            if (stop.stop_requested()) return lost();
            return ReadAnswer(*channel, progress, total);  // Android refused and said why, or is gone
        }
    }
    return ReadAnswer(*channel, progress, total);
}

void RunRelay(std::stop_token stop) {
    const std::wstring sddl = PipeSecurity();
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        Bt::Log("apk: no pipe security descriptor ({})", GetLastError());
        return;
    }
    SECURITY_ATTRIBUTES attributes{sizeof attributes, descriptor, FALSE};
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const KernelHandle connected(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::stop_callback onStop(stop, [event = stopEvent.get()] { SetEvent(event); });
    const DWORD session = OwnSession();
    const std::wstring name = PipeName(session);
    while (!stop.stop_requested()) {
        const FileHandle pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                               PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1u << 18, 1u << 18, 0,
                                               &attributes));
        if (!pipe) {
            Bt::Log("apk: cannot create {} ({})", ToUtf8(name), GetLastError());
            break;
        }
        OVERLAPPED io{};
        io.hEvent = connected.get();
        ResetEvent(connected.get());
        bool client = ConnectNamedPipe(pipe.get(), &io) != FALSE;
        if (!client) {
            const DWORD error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                client = true;
            } else if (error == ERROR_IO_PENDING) {
                const HANDLE events[] = {stopEvent.get(), connected.get()};
                if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(pipe.get(), &io);
                    DWORD ignored = 0;
                    GetOverlappedResult(pipe.get(), &io, &ignored, TRUE);
                    break;
                }
                DWORD ignored = 0;
                client = GetOverlappedResult(pipe.get(), &io, &ignored, FALSE) != FALSE;
            }
        }
        ULONG clientSession = ~0UL;
        if (client && GetNamedPipeClientSessionId(pipe.get(), &clientSession) && clientSession == session) Relay(pipe.get(), stopEvent.get(), stop);
        DisconnectNamedPipe(pipe.get());
    }
    LocalFree(descriptor);
}

}  // namespace WN::Apk
