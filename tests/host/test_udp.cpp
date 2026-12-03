// A voice UDP socket must receive media even if the SFU's source port differs
// from the endpoint used for discovery. A connected UDP socket filters it out.
#include "check.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

#include "net/udp.h"

static int bindLoopback(uint16_t* port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(fd, (const sockaddr*)&a, sizeof(a)) != 0) { close(fd); return -1; }
    socklen_t n = sizeof(a);
    if (getsockname(fd, (sockaddr*)&a, &n) != 0) { close(fd); return -1; }
    *port = ntohs(a.sin_port);
    return fd;
}

int main() {
    uint16_t discoveryPort = 0, mediaPort = 0;
    const int discovery = bindLoopback(&discoveryPort);
    const int media = bindLoopback(&mediaPort);
    CHECK(discovery >= 0);
    CHECK(media >= 0);
    if (discovery < 0 || media < 0) return check::finish("test_udp");

    net::UdpSocket client;
    std::string error;
    CHECK(client.open("127.0.0.1", discoveryPort, error));

    const uint8_t probe[] = {1, 2, 3, 4};
    CHECK(client.send(probe, sizeof(probe)));

    uint8_t buf[64]{};
    sockaddr_in clientAddr{};
    socklen_t clientAddrLen = sizeof(clientAddr);
    const ssize_t got = recvfrom(discovery, buf, sizeof(buf), 0,
                                 (sockaddr*)&clientAddr, &clientAddrLen);
    CHECK_EQ(got, (ssize_t)sizeof(probe));

    // Simulate the voice SFU returning media from a different UDP source port.
    const uint8_t mediaPacket[] = {0x80, 120, 0, 1, 0, 0, 0, 1, 0, 0, 0, 9};
    CHECK_EQ(sendto(media, mediaPacket, sizeof(mediaPacket), 0,
                    (const sockaddr*)&clientAddr, clientAddrLen), (ssize_t)sizeof(mediaPacket));

    const int n = client.recv(buf, sizeof(buf), 1000);
    CHECK_EQ(n, (int)sizeof(mediaPacket));
    CHECK(memcmp(buf, mediaPacket, sizeof(mediaPacket)) == 0);
    CHECK(client.lastPeer().find(":" + std::to_string(mediaPort)) != std::string::npos);

    client.close();
    close(discovery);
    close(media);
    return check::finish("test_udp");
}
