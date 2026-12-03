// A WebSocket client over TLS (wss://), implementing net::ITransport for the Discord gateway.
//
// open() does the whole connect + TLS + HTTP upgrade, blocking, so call it from the network worker thread. After that
// recv() never blocks: it returns what has arrived, answers pings, and reports a close.
#pragma once
#include <mutex>
#include <string>

#include "secure_conn.h"
#include "transport.h"
#include "ws_frame.h"

namespace net {

class WsClient : public ITransport {
public:
    WsClient() = default;
    ~WsClient() override { close(1000); }

    bool open(const std::string& url) override;
    void close(int code = 1000) override;
    bool is_open() const override { return open_; }
    bool send_text(const std::string& payload) override;
    bool send_binary(const uint8_t* data, size_t len) override;
    RecvResult recv(std::vector<uint8_t>& out, bool& is_text) override;
    int close_code() const override { return closeCode_; }

    const std::string& lastError() const { return error_; }
    // Extra request headers for the upgrade ("Name: value\r\n" lines), e.g. a User-Agent.
    void setExtraHeaders(const std::string& h) { extraHeaders_ = h; }

private:
    bool sendFrame(ws::Opcode op, const uint8_t* data, size_t len);
    void fillMask(uint8_t mask[4]);

    SecureConn conn_;
    ws::Parser parser_;
    bool open_ = false;
    bool closeSent_ = false;
    int closeCode_ = 0;
    std::string error_;
    std::string extraHeaders_;
    std::mutex writeMutex_;
    uint64_t rng_ = 0;
};

} // namespace net
