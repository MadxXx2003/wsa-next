// WSA-Next © 2026
// Reproduces the AF_UNIX abstract-stream connection used by PcscNfc::StartBridge().
// Run with: adb reverse localabstract:nfc-pcsc tcp:37373
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
constexpr char kSocketName[] = "nfc-pcsc";
}

int main() {
    errno = 0;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int socketError = errno;
    std::printf("socket(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0) = %d", fd);
    if (fd < 0) {
        std::printf(" errno=%d (%s)\n", socketError, std::strerror(socketError));
        return 1;
    }
    std::printf("\n");

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    address.sun_path[0] = '\0';
    std::memcpy(address.sun_path + 1, kSocketName, sizeof(kSocketName) - 1);
    constexpr socklen_t addressLength = static_cast<socklen_t>(
        offsetof(sockaddr_un, sun_path) + 1 + sizeof(kSocketName) - 1);

    errno = 0;
    const int result = ::connect(fd, reinterpret_cast<sockaddr*>(&address), addressLength);
    const int connectError = errno;
    std::printf("connect @%s = %d", kSocketName, result);
    if (result != 0) {
        std::printf(" errno=%d (%s)", connectError, std::strerror(connectError));
    }
    std::printf("\n");
    ::close(fd);
    return result == 0 ? 0 : 2;
}
