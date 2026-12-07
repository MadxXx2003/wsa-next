// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>
#include <lm.h>
#include <ShlObj.h>
#include <Dbt.h>
#include "host/Share.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "host/Identity.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include <array>
#include <atomic>
#include <cstring>
#include <cwctype>
#include <list>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Host {
namespace {

// device/wsa/wsa_x86_64/smb/protocol.h
constexpr std::uint32_t kControlMagic = 0x43424D53;  // 'S','M','B','C'
constexpr std::uint32_t kDataMagic = 0x44424D53;     // 'S','M','B','D'
constexpr char kStarted = 'K';
constexpr wchar_t kAccount[] = L"wsa-next";

constexpr char kServer[] = "127.0.0.1";
constexpr wchar_t kRemote[] = L"\\\\127.0.0.1\\Android";
constexpr wchar_t kLabelKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MountPoints2\\##127.0.0.1#Android";
constexpr char kPasswordLabel[] = "WSA-Next Android drive password 1";  // HMAC message (host/Identity.h)
constexpr char kSidLabel[] = "WSA-Next Android drive SID 1";            // the server SID: apart from the password
constexpr std::size_t kSidSize = 12;                                     // its three sub-authorities
constexpr wchar_t kDriveSetting[] = L"AndroidDriveLetter";  // the letter while mapped
constexpr wchar_t kLastDriveSetting[] = L"AndroidDriveLast";  // the letter mapped last: taken again when free
constexpr unsigned kConnectLimitMs = 10000;
constexpr std::size_t kMaxRelays = 64;
constexpr DWORD kAlternativePortBuild = 26100;

// The share's password: 24 characters from the installation's secret (host/Identity.h).
std::wstring Password() {
    auto key = IdentityKey(kPasswordLabel);
    if (!key) return {};
    static constexpr wchar_t kChars[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::wstring password;
    for (std::size_t i = 0; i + 2 < 18; i += 3) {
        const std::uint32_t bits = (std::uint32_t{(*key)[i]} << 16) | (std::uint32_t{(*key)[i + 1]} << 8) | (*key)[i + 2];
        for (int shift = 18; shift >= 0; shift -= 6) password += kChars[(bits >> shift) & 63];
    }
    SecureZeroMemory(key->data(), key->size());
    return password;
}

// MD4 of the UTF-16LE password: what the SMB server checks NTLM sign-ins against.
std::optional<std::array<BYTE, 16>> NtHash(const std::wstring& password) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    std::array<BYTE, 16> hash{};
    const bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_MD4_ALGORITHM, nullptr, 0)) &&
                    BCRYPT_SUCCESS(BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(password.data())),
                                              static_cast<ULONG>(password.size() * sizeof(wchar_t)), hash.data(), static_cast<ULONG>(hash.size())));
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return std::nullopt;
    return hash;
}

bool SameUser(HANDLE token) {
    alignas(TOKEN_USER) BYTE mine[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    alignas(TOKEN_USER) BYTE theirs[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    DWORD size = 0;
    return GetTokenInformation(GetCurrentProcessToken(), TokenUser, mine, sizeof mine, &size) &&
           GetTokenInformation(token, TokenUser, theirs, sizeof theirs, &size) &&
           EqualSid(reinterpret_cast<TOKEN_USER*>(mine)->User.Sid, reinterpret_cast<TOKEN_USER*>(theirs)->User.Sid);
}

// The user's shell (Explorer) token, to impersonate: drive letters belong to a logon session, and
// this elevated host has another one than the desktop. Empty when the shell is not this user's or
// is elevated too (UAC off): this process' own session is then the desktop's.
KernelHandle ShellToken() {
    const HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || pid == 0) return {};
    const KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    KernelHandle token, impersonation;
    if (!process || !OpenProcessToken(process.get(), TOKEN_DUPLICATE | TOKEN_QUERY, token.put()) || !SameUser(token.get())) return {};
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof elevation, &size) || elevation.TokenIsElevated) return {};
    if (!DuplicateTokenEx(token.get(), TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation, TokenImpersonation, impersonation.put()))
        return {};
    return impersonation;
}

// Whether `token` is in this process's logon session (a standard user's host, which runs unelevated).
bool OwnLogonSession(HANDLE token) {
    TOKEN_STATISTICS theirs{}, ours{};
    DWORD size = 0;
    HANDLE own = nullptr;
    if (!GetTokenInformation(token, TokenStatistics, &theirs, sizeof theirs, &size) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &own))
        return false;
    const KernelHandle ownToken(own);
    return GetTokenInformation(own, TokenStatistics, &ours, sizeof ours, &size) &&
           theirs.AuthenticationId.LowPart == ours.AuthenticationId.LowPart &&
           theirs.AuthenticationId.HighPart == ours.AuthenticationId.HighPart;
}

// Runs this thread as the shell's user while it lives (nothing to do for an empty token).
class AsShellUser {
public:
    explicit AsShellUser(HANDLE token) : m_on(token && SetThreadToken(nullptr, token)) {}
    ~AsShellUser() {
        if (m_on) RevertToSelf();
    }
    AsShellUser(const AsShellUser&) = delete;
    AsShellUser& operator=(const AsShellUser&) = delete;

private:
    bool m_on;
};

// The session's mapped drives: their letters, and the mappings of this share.
struct Uses {
    DWORD letters = 0;
    std::vector<std::wstring> ours;
};

Uses SessionUses() {
    Uses uses;
    USE_INFO_0* list = nullptr;
    DWORD read = 0, total = 0;
    if (NetUseEnum(nullptr, 0, reinterpret_cast<LPBYTE*>(&list), MAX_PREFERRED_LENGTH, &read, &total, nullptr) == NERR_Success) {
        for (DWORD i = 0; i < read; ++i) {
            const wchar_t* local = list[i].ui0_local;
            if (!local || !local[0] || local[1] != L':') continue;
            const wchar_t letter = static_cast<wchar_t>(std::towupper(local[0]));
            if (letter >= L'A' && letter <= L'Z') uses.letters |= 1u << (letter - L'A');
            if (list[i].ui0_remote && _wcsicmp(list[i].ui0_remote, kRemote) == 0) uses.ours.emplace_back(local);
        }
    }
    if (list) NetApiBufferFree(list);
    return uses;
}

// A letter free in `used`, from Z: down, the one mapped last first.
std::wstring FreeLetter(DWORD used) {
    const std::wstring last = Settings::Read(kLastDriveSetting);
    if (last.size() == 2 && last[0] >= L'D' && last[0] <= L'Z' && !(used & (1u << (last[0] - L'A')))) return last;
    for (wchar_t c = L'Z'; c >= L'D'; --c)
        if (!(used & (1u << (c - L'A')))) return std::wstring{c, L':'};
    return {};
}

// net use <letter> \\127.0.0.1\Android /TCPPORT:<port> /user:wsa-next <password>, not persistent.
DWORD Map(const std::wstring& letter, const std::wstring& password, std::uint16_t port, TRANSPORT_TYPE type) {
    std::array<BYTE, sizeof(USE_OPTION_TRANSPORT_PARAMETERS) + sizeof(TRANSPORT_INFO)> options{};
    const USE_OPTION_TRANSPORT_PARAMETERS header{USE_OPTION_TRANSPORT_PARAMS, static_cast<USHORT>(options.size()), 0};
    TRANSPORT_INFO transport{};
    transport.Type = type;
    transport.TcpPort = port;
    transport.Flags = TcpPortSetFlag;
    std::memcpy(options.data(), &header, sizeof header);
    std::memcpy(options.data() + sizeof header, &transport, sizeof transport);
    std::wstring local = letter, remote = kRemote, user = kAccount, secret = password;
    USE_INFO_5 info{};
    USE_INFO_2& use = info.ui4_ui3.ui3_ui2;
    use.ui2_local = local.data();
    use.ui2_remote = remote.data();
    use.ui2_password = secret.data();
    use.ui2_asg_type = USE_DISKDEV;
    use.ui2_username = user.data();
    info.ui5_use_options_length = static_cast<DWORD>(options.size());
    info.ui5_use_options = options.data();
    DWORD parameter = 0;
    const DWORD status = NetUseAdd(nullptr, 5, reinterpret_cast<LPBYTE>(&info), &parameter);
    SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
    return status;
}

void Unmap(const std::wstring& letter) {
    std::wstring local = letter;
    NetUseDel(nullptr, local.data(), USE_LOTS_OF_FORCE);
}

// A drive letter for the log ("Z:").
std::string Ascii(const std::wstring& text) {
    std::string out;
    for (const wchar_t c : text) out += static_cast<char>(c);
    return out;
}

// The drive came or went. NetUseAdd, unlike `net use` (MPR), tells nobody: Explorer learns of a network
// drive from the WM_DEVICECHANGE broadcast MPR sends (the system copies the structure to every
// window; sent without waiting on a window that hangs), and the shell's change notification.
void TellExplorer(bool added, const std::wstring& letter) {
    DEV_BROADCAST_VOLUME volume{};
    volume.dbcv_size = sizeof volume;
    volume.dbcv_devicetype = DBT_DEVTYP_VOLUME;
    volume.dbcv_unitmask = 1u << (std::towupper(letter[0]) - L'A');
    volume.dbcv_flags = DBTF_NET;
    DWORD recipients = BSM_APPLICATIONS;
    BroadcastSystemMessageW(BSF_FORCEIFHUNG | BSF_NOHANG | BSF_NOTIMEOUTIFNOTHUNG, &recipients, WM_DEVICECHANGE,
                            added ? DBT_DEVICEARRIVAL : DBT_DEVICEREMOVECOMPLETE, reinterpret_cast<LPARAM>(&volume));
    const std::wstring root = letter + L"\\";
    SHChangeNotify(added ? SHCNE_DRIVEADD : SHCNE_DRIVEREMOVED, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root.c_str(), nullptr);
}

// Copies `from` to `to` until either side ends, then ends the sending direction.
void Pump(SOCKET from, SOCKET to) {
    std::vector<char> buffer(256 * 1024);
    for (;;) {
        const int n = recv(from, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (n <= 0) break;
        for (int done = 0; done < n;) {
            const int sent = send(to, buffer.data() + done, n - done, 0);
            if (sent <= 0) {
                shutdown(from, SD_BOTH);
                return;
            }
            done += sent;
        }
    }
    shutdown(to, SD_SEND);
}

// One connection of Windows' SMB client: to the server in Android over vsock, then both ways.
void Relay(SOCKET client, std::stop_token stop) {
    const auto vm = static_cast<SOCKET>(Guest::ConnectWhenReady(kSharePort, stop, kConnectLimitMs, [] {}));
    if (vm == INVALID_SOCKET) {
        closesocket(client);
        return;
    }
    const std::uint32_t magic = kDataMagic;
    if (send(vm, reinterpret_cast<const char*>(&magic), sizeof magic, 0) == sizeof magic) {
        const std::stop_callback end(stop, [client, vm] {
            shutdown(client, SD_BOTH);
            shutdown(vm, SD_BOTH);
        });
        std::jthread back([client, vm] { Pump(vm, client); });
        Pump(client, vm);
    }
    closesocket(vm);
    closesocket(client);
}

// Blocks until the control connection ends (Android or WSA ended, or a stop shut it down).
void WaitForEnd(SOCKET control) {
    char rest;
    while (recv(control, &rest, 1, 0) > 0) {
    }
}

// Takes the SMB client's connections until the listener is closed (`closed` set first), each one
// relayed to Android on a thread of its own. Returning stops and joins the relays.
void Accept(SOCKET listener, const std::atomic<bool>& closed) {
    struct Running {
        std::jthread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::list<Running> relays;
    for (;;) {
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (closed) break;
            if (const int error = WSAGetLastError(); error != WSAECONNRESET) {
                Bt::Log("android drive: accept failed (error {})", error);
                break;
            }
            continue;
        }
        std::erase_if(relays, [](const Running& r) { return r.done->load(); });
        if (relays.size() >= kMaxRelays) {
            closesocket(client);
            continue;
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        relays.push_back({std::jthread([client, done](std::stop_token s) {
                              Relay(client, s);
                              *done = true;
                          }),
                          done});
    }
}

// One control connection to wsa-smbd: the drive while it lasts.
void Session(SOCKET control, std::stop_token stop, const std::array<BYTE, 16>& hash, const std::array<BYTE, kSidSize>& sid,
             const std::wstring& password) {
    std::array<char, sizeof kControlMagic + 16 + kSidSize> hello{};
    std::memcpy(hello.data(), &kControlMagic, sizeof kControlMagic);
    std::memcpy(hello.data() + sizeof kControlMagic, hash.data(), hash.size());
    std::memcpy(hello.data() + sizeof kControlMagic + hash.size(), sid.data(), sid.size());
    char reply = 0;
    const bool sent = send(control, hello.data(), static_cast<int>(hello.size()), 0) == static_cast<int>(hello.size());
    SecureZeroMemory(hello.data(), hello.size());
    if (!sent || recv(control, &reply, 1, 0) != 1) return;
    if (reply != kStarted) {
        Bt::Log("android drive: Android's kernel has no SMB server");
        WaitForEnd(control);  // a session that ends would be connected again at once
        return;
    }

    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    inet_pton(AF_INET, kServer, &address.sin_addr);
    int size = sizeof address;
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
        listen(listener, SOMAXCONN) != 0 || getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
        Bt::Log("android drive: cannot listen on {} (error {})", kServer, WSAGetLastError());
        if (listener != INVALID_SOCKET) closesocket(listener);
        WaitForEnd(control);
        return;
    }
    const std::uint16_t port = ntohs(address.sin_port);
    std::atomic<bool> closed{false};
    // Windows' SMB client connects while NetUseAdd runs: connections are taken from the start.
    std::jthread acceptor([listener, &closed] { Accept(listener, closed); });
    const std::stop_callback onStop(stop, [control] { shutdown(control, SD_BOTH); });

    // Two logon sessions keep drive letters of their own: the desktop's (Explorer and what it starts)
    // and this host's (programs run as administrator: a file manager, a console). The drive gets one
    // letter free in both and is mapped in both; a mapping a host that did not end cleanly left goes
    // first. With UAC off, or for a standard user, the two are one.
    const KernelHandle shellToken = ShellToken();
    auto clearHere = [] {  // the letters this session uses, after removing our old mappings
        Uses uses = SessionUses();
        for (const std::wstring& old : uses.ours) {
            Unmap(old);
            uses.letters &= ~(1u << (std::towupper(old[0]) - L'A'));
        }
        return uses.letters | GetLogicalDrives();
    };
    auto mapHere = [&](const std::wstring& letter) {
        const DWORD status = Map(letter, password, port, UseTransportType_Wsk);
        return status == ERROR_INVALID_PARAMETER ? Map(letter, password, port, UseTransportType_None) : status;
    };
    DWORD used = clearHere();
    {
        const AsShellUser asUser(shellToken.get());
        used |= clearHere();
    }
    const std::wstring letter = FreeLetter(used);
    DWORD status = ERROR_NO_MORE_DEVICES;
    if (!letter.empty()) {
        const AsShellUser asUser(shellToken.get());
        for (int attempt = 0; attempt < 3; ++attempt) {
            status = mapHere(letter);
            if (status == NERR_Success || status != ERROR_BAD_NETPATH || stop.stop_requested()) break;
            Sleep(500);
        }
    }
    const bool mapped = status == NERR_Success;
    bool mappedElevated = false;
    if (mapped && shellToken && !OwnLogonSession(shellToken.get())) {
        const DWORD own = mapHere(letter);
        mappedElevated = own == NERR_Success;
        if (!mappedElevated) Bt::Log("android drive: {} for programs run as administrator failed (error {})", Ascii(letter), own);
    }
    if (mapped) {
        Settings::Write(kDriveSetting, letter);
        Settings::Write(kLastDriveSetting, letter);
        static constexpr wchar_t kLabel[] = L"Android";
        RegSetKeyValueW(HKEY_CURRENT_USER, kLabelKey, L"_LabelFromReg", REG_SZ, kLabel, sizeof kLabel);
        TellExplorer(true, letter);
        NotifyHostChanged();
        Bt::Log("android drive: {} = {} (port {})", Ascii(letter), "\\\\127.0.0.1\\Android", port);
    } else {
        Bt::Log("android drive: mapping {} failed (error {})", Ascii(letter), status);
    }

    WaitForEnd(control);  // Android or WSA ended, or the drive was turned off (a stop)
    if (mapped) {
        {
            const AsShellUser asUser(shellToken.get());
            Unmap(letter);
        }
        if (mappedElevated) Unmap(letter);
        Settings::Write(kDriveSetting, L"");
        TellExplorer(false, letter);
        NotifyHostChanged();
        Bt::Log("android drive: {} removed", Ascii(letter));
    }
    closed = true;
    closesocket(listener);  // ends the acceptor, which stops and joins the relays
}

}  // namespace

bool AndroidDriveSupported() {
    RTL_OSVERSIONINFOW info{sizeof info};
    using Fn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto fn = reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlGetVersion"))) fn(&info);
    return info.dwBuildNumber >= kAlternativePortBuild;
}

std::wstring AndroidDriveLetter() { return Settings::Read(kDriveSetting); }

void RunAndroidDrive(std::stop_token stop) {
    std::wstring password = Password();
    auto hash = password.empty() ? std::nullopt : NtHash(password);
    const auto sidKey = IdentityKey(kSidLabel);
    if (!hash || !sidKey) {
        Bt::Log("android drive: no password (DPAPI failed)");
        return;
    }
    std::array<BYTE, kSidSize> sid{};
    std::memcpy(sid.data(), sidKey->data(), sid.size());
    Settings::Write(kDriveSetting, L"");  // what a host that did not end cleanly left
    Guest::Serve(
        kSharePort, "Android drive",
        [&](std::uintptr_t socket, std::stop_token s) { Session(static_cast<SOCKET>(socket), s, *hash, sid, password); }, stop);
    SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    SecureZeroMemory(hash->data(), hash->size());
}

}  // namespace WN::Host
