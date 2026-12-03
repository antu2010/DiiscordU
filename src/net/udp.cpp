#include "udp.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <cstdio>
#include <unistd.h>

namespace net {

bool UdpSocket::open(const std::string& ip, int port, std::string& error) {
    close();
    if (port <= 0 || port > 65535) { error = "bad voice server port"; return false; }
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) { error = "bad voice server address " + ip; return false; }

    fd_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) { error = "could not create a UDP socket"; return false; }
    const int flags = fcntl(fd_, F_GETFL, 0);
    if (flags < 0 || fcntl(fd_, F_SETFL, flags | O_NONBLOCK) < 0) {
        error = "could not make the UDP socket non-blocking";
        close();
        return false;
    }

    // A video frame is a burst of a dozen or more datagrams, and a keyframe a hundred; the stack's default receive buffer holds only a
    // few of them while we are busy with the audio. Ask for a roomy one (best effort: not every stack allows it).
    {
        int want = 256 * 1024;
        setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &want, sizeof(want));
        int got = 0;
        socklen_t gl = sizeof(got);
        rcvBuf_ = getsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &got, &gl) == 0 ? got : 0;
    }

    // Do not connect() this UDP socket. The discovery response comes from the
    // advertised endpoint, but media may be emitted by another SFU source tuple.
    // A connected datagram socket silently filters those packets before recv().
    remoteIp_ = ip;
    remotePort_ = port;
    lastPeer_.clear();
    return true;
}

void UdpSocket::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    remoteIp_.clear();
    remotePort_ = 0;
    lastPeer_.clear();
}

bool UdpSocket::send(const uint8_t* data, size_t len) {
    if (fd_ < 0 || remoteIp_.empty() || remotePort_ <= 0) return false;
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)remotePort_);
    if (inet_pton(AF_INET, remoteIp_.c_str(), &addr.sin_addr) != 1) return false;
    return ::sendto(fd_, data, len, 0, (const sockaddr*)&addr, sizeof(addr)) == (ssize_t)len;
}

int UdpSocket::recv(uint8_t* buf, size_t cap, int waitMs) {
    if (fd_ < 0) return -1;
    // Always ask select() first, even for waitMs == 0 (a pure poll). On the Wii U's
    // nsysnet stack a bare non-blocking recvfrom() on an empty socket does not reliably
    // report "would block" as EAGAIN/EWOULDBLOCK, so every empty poll was counted as a
    // socket error (rx_socket_err in the log). select() is known to work here: the IP
    // discovery step relies on it.
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(fd_, &rs);
    timeval tv;
    if (waitMs < 0) waitMs = 0;
    tv.tv_sec = waitMs / 1000;
    tv.tv_usec = (waitMs % 1000) * 1000;
    const int ready = select(fd_ + 1, &rs, nullptr, nullptr, &tv);
    if (ready == 0) return 0;
    if (ready < 0) { lastErrno_ = errno; return errno == EINTR ? 0 : -1; }

    // The log from the previous attempt showed select() reporting the socket readable forever
    // while recvfrom() failed with errno 122 (EMSGSIZE) on every call, so the first incoming
    // datagram was never consumed. The Wii U socket layer evidently rejects a receive length
    // that is too large for it, even when the datagram itself is small. Start at the caller's
    // size and step the length down until the stack accepts it, then remember what worked.
    static const size_t kCaps[] = {1500, 1472, 1400, 1280, 1024, 768, 512, 384, 256};
    for (;;) {
        const size_t useCap = cap < recvCap_ ? cap : recvCap_;
        sockaddr_in from;
        socklen_t fromLen = sizeof(from);
        const ssize_t n = ::recvfrom(fd_, buf, useCap, 0, (sockaddr*)&from, &fromLen);
        if (n >= 0) {
            char ip[INET_ADDRSTRLEN] = {};
            if (inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip))) {
                char peer[INET_ADDRSTRLEN + 8];
                snprintf(peer, sizeof(peer), "%s:%u", ip, (unsigned)ntohs(from.sin_port));
                lastPeer_ = peer;
            }
            return (int)n;
        }
        lastErrno_ = errno;
        if (errno == EMSGSIZE) {
            size_t next = 0;
            for (size_t c : kCaps) if (c < useCap) { next = c; break; }
            if (next == 0) return -1;
            recvCap_ = next;
            continue;
        }
        return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == 0) ? 0 : -1;
    }
}

} // namespace net
