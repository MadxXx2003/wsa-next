// WSA-Next © 2026
// Reproduces the exact socket() arguments used by PcscNfc::StartBridge().
// Build with: m pcsc-socket-probe
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    errno = 0;
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int socketError = errno;
    std::printf("socket(AF_INET, SOCK_STREAM|SOCK_CLOEXEC, 0) = %d", fd);
    if (fd < 0) {
        std::printf(" errno=%d (%s)\n", socketError, std::strerror(socketError));
        return 1;
    }
    std::printf("\n");

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(37373);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    errno = 0;
    const int result = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    const int connectError = errno;
    std::printf("connect(127.0.0.1:37373) = %d", result);
    if (result != 0) {
        std::printf(" errno=%d (%s)", connectError, std::strerror(connectError));
    }
    std::printf("\n");
    ::close(fd);
    return result == 0 ? 0 : 2;
}
