// A non-blocking UDP socket (IPv4) for the voice media stream. Sending targets the
// advertised voice endpoint, while receiving accepts datagrams from the media SFU even
// when its source endpoint differs from the discovery endpoint.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace net {

class IUdp {
public:
    virtual ~IUdp() = default;
    virtual bool open(const std::string& ip, int port, std::string& error) = 0;
    virtual void close() = 0;
    virtual bool is_open() const = 0;
    virtual bool send(const uint8_t* data, size_t len) = 0;
    // Waits up to waitMs for a datagram. Returns its size, 0 when none arrived, -1 on a socket error.
    virtual int recv(uint8_t* buf, size_t cap, int waitMs) = 0;
    // Last datagram source, for diagnostics. Empty when no packet has arrived.
    virtual std::string lastPeer() const { return {}; }
    // errno of the last failed recv, for diagnostics.
    virtual int lastErrno() const { return 0; }
    // The receive length actually in use (diagnostics).
    virtual size_t recvCap() const { return 0; }
    // The socket receive buffer the system actually gave us (bytes; 0 = unknown). Video arrives in bursts and the default is small.
    virtual int recvBufferBytes() const { return 0; }
};

class UdpSocket : public IUdp {
public:
    ~UdpSocket() override { close(); }
    bool open(const std::string& ip, int port, std::string& error) override;
    void close() override;
    bool is_open() const override { return fd_ >= 0; }
    bool send(const uint8_t* data, size_t len) override;
    int recv(uint8_t* buf, size_t cap, int waitMs) override;
    std::string lastPeer() const override { return lastPeer_; }
    int lastErrno() const override { return lastErrno_; }
    size_t recvCap() const override { return recvCap_; }
    int recvBufferBytes() const override { return rcvBuf_; }
private:
    int fd_ = -1;
    std::string remoteIp_;
    int remotePort_ = 0;
    std::string lastPeer_;
    int lastErrno_ = 0;
    size_t recvCap_ = 1500;
    int rcvBuf_ = 0;
};

} // namespace net
