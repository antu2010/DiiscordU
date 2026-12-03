#include "tcp.h"

#include "resolver.h"
#include "../util/log.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace net {

namespace {

// connect() has no timeout of its own: make the socket briefly non-blocking, start the connect, wait for it with
// select(), restore blocking mode either way.
bool connectWithTimeout(int sock, const sockaddr_in& server, int timeoutSeconds) {
    const int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    const int rc = connect(sock, (const sockaddr*)&server, sizeof(server));
    if (rc == 0) {
        fcntl(sock, F_SETFL, flags);
        return true;
    }
    if (errno != EINPROGRESS) {
        fcntl(sock, F_SETFL, flags);
        return false;
    }
    fd_set writeSet;
    FD_ZERO(&writeSet);
    FD_SET(sock, &writeSet);
    timeval tv;
    tv.tv_sec = timeoutSeconds;
    tv.tv_usec = 0;
    const int sel = select(sock + 1, nullptr, &writeSet, nullptr, &tv);
    fcntl(sock, F_SETFL, flags);
    if (sel <= 0) return false;
    int soErr = 0;
    socklen_t errLen = sizeof(soErr);
    return getsockopt(sock, SOL_SOCKET, SO_ERROR, &soErr, &errLen) == 0 && soErr == 0;
}

} // namespace

int tcpConnect(const std::string& host, int port, int timeoutSeconds, std::string& error) {
    sockaddr_in server;
    memset(&server, 0, sizeof(server));
    server.sin_family = AF_INET;
    server.sin_port = htons((uint16_t)port);

    std::string ip, dnsError;
    if (!defaultResolver().resolve(host, ip, dnsError) || inet_pton(AF_INET, ip.c_str(), &server.sin_addr) != 1) {
        error = dnsError.empty() ? "could not resolve " + host : dnsError;
        return -1;
    }
    dcu::logf("tcp: connecting to %s:%d (%s)", host.c_str(), port, ip.c_str());
    const int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        error = "socket() failed";
        return -1;
    }
    if (!connectWithTimeout(sock, server, timeoutSeconds > 0 ? timeoutSeconds : 10)) {
        dcu::logf("tcp: connect to %s:%d failed or timed out", host.c_str(), port);
        close(sock);
        error = "could not connect to " + host + " (refused or timed out)";
        return -1;
    }
    return sock;
}

} // namespace net
