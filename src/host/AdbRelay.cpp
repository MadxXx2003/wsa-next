// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <Windows.h>
#include "host/AdbRelay.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "install/Package.h"
#include <algorithm>
#include <atomic>
#include <format>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#pragma comment(lib, "ws2_32.lib")

namespace WN::Adb {
namespace {

// How long a connection waits for adbd: Android started for it (a cold boot), or already running.
constexpr unsigned kBootLimitMs = 180000, kRunningLimitMs = 10000;
constexpr std::size_t kMaxSessions = 32;

// Copies `from` to `to` until either side ends, then ends the sending direction.
void Pump(SOCKET from, SOCKET to) {
    char buffer[64 * 1024];
    for (;;) {
        const int n = recv(from, buffer, sizeof buffer, 0);
        if (n <= 0) break;
        for (int done = 0; done < n;) {
            const int sent = send(to, buffer + done, n - done, 0);
            if (sent <= 0) {
                shutdown(from, SD_BOTH);
                return;
            }
            done += sent;
        }
    }
    shutdown(to, SD_SEND);
}

// One adb client: adbd in Android, then both directions. A stop request shuts both sockets down,
// which ends the blocking calls.
void Session(SOCKET client, std::stop_token stop) {
    const bool running = Guest::FindWsaVm().has_value();
    // adbd starts before Android's boot pauses in a "partially running" VM (see ConnectWhenReady),
    // so it answers there while the rest of Android waits for an app: started here too.
    if (running) (void)Install::StartAndroid();
    const auto vm = static_cast<SOCKET>(Guest::ConnectWhenReady(kAdbdPort, stop, running ? kRunningLimitMs : kBootLimitMs, [] {
        (void)Install::StartAndroid();  // "adb connect" starts Android as an app would
    }));
    if (vm == INVALID_SOCKET) {
        closesocket(client);
        return;
    }
    {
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

}  // namespace

void RunRelay(std::stop_token stop) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // Not exclusive: WsaClient's binding of the same port on every address keeps working.
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
        listen(listener, SOMAXCONN) != 0) {
        const int error = WSAGetLastError();
        if (error == WSAEACCES || error == WSAEADDRINUSE) Bt::Log("adb: WSA's WsaClient holds port {} and serves adb itself", kPort);
        else Bt::Log("adb: cannot listen on 127.0.0.1:{} (error {})", kPort, error);
        if (listener != INVALID_SOCKET) closesocket(listener);
        WSACleanup();
        return;
    }
    Bt::Log("adb: 127.0.0.1:{} relays to Android", kPort);
    std::atomic<bool> closed{false};
    auto closeListener = [&closed, listener] {
        if (!closed.exchange(true)) closesocket(listener);
    };
    {
        struct Running {
            std::jthread thread;
            std::shared_ptr<std::atomic<bool>> done;
        };
        std::list<Running> sessions;
        const std::stop_callback close(stop, closeListener);  // ends accept
        for (;;) {
            const SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                if (stop.stop_requested() || WSAGetLastError() != WSAECONNRESET) break;
                continue;
            }
            // Turned off in WSA Settings, which tells Android at once but not this host: nothing
            // to relay to, and the port goes back to WsaClient for WSA's own switch.
            if (!Install::DeveloperMode()) {
                closesocket(client);
                Bt::Log("adb: developer mode was turned off in WSA Settings");
                break;
            }
            std::erase_if(sessions, [](const Running& s) { return s.done->load(); });  // joins the finished ones
            if (sessions.size() >= kMaxSessions) {  // adb needs one per device: a flood is turned away
                closesocket(client);
                continue;
            }
            auto done = std::make_shared<std::atomic<bool>>(false);
            sessions.push_back({std::jthread([client, done](std::stop_token s) {
                                    Session(client, s);
                                    *done = true;
                                }),
                                done});
        }
        // Leaving the scope stops and joins the sessions.
    }
    closeListener();
    Bt::Log("adb: relay stopped");
    WSACleanup();
}

void ForgetInAdbServer() {
    constexpr std::uint16_t kAdbServerPort = 5037;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
    for (const char* serial : {"127.0.0.1:58526", "localhost:58526"}) {
        const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) break;
        // Windows repeats a refused connection to its own address for about two seconds; without
        // an adb server the answer must come at once.
        TCP_INITIAL_RTO_PARAMETERS rto{TCP_INITIAL_RTO_UNSPECIFIED_RTT, TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS};
        DWORD bytes = 0;
        WSAIoctl(s, SIO_TCP_INITIAL_RTO, &rto, sizeof rto, nullptr, 0, &bytes, nullptr, nullptr);
        // A server that does not answer is left alone: stopping WSA never hangs on it.
        const DWORD limitMs = 2000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&limitMs), sizeof limitMs);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&limitMs), sizeof limitMs);
        sockaddr_in server{};
        server.sin_family = AF_INET;
        server.sin_port = htons(kAdbServerPort);
        server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<const sockaddr*>(&server), sizeof server) != 0) {
            closesocket(s);
            break;  // no adb server: nothing to forget
        }
        // The adb server's protocol: 4 hex digits of length, then the request; it answers "OKAY" or
        // "FAIL" (a device it does not know), each followed by a message.
        const std::string body = std::string("host:disconnect:") + serial;
        const std::string request = std::format("{:04x}{}", body.size(), body);
        char answer[4];
        if (send(s, request.data(), static_cast<int>(request.size()), 0) == static_cast<int>(request.size()) &&
            recv(s, answer, sizeof answer, MSG_WAITALL) == sizeof answer && std::string_view(answer, 4) == "OKAY")
            Bt::Log("adb: the adb server forgot {}", serial);
        closesocket(s);
    }
    WSACleanup();
}

}  // namespace WN::Adb
