// Abstract WebSocket transport. The Wii U implementation (mbedtls or libcurl ws)
// and a host-test mock both implement this, so the gateway logic stays portable.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace net {

enum class RecvResult { None, Message, Closed };

class ITransport {
public:
    virtual ~ITransport() = default;

    // Begin connecting (may complete asynchronously). Returns false on immediate failure.
    virtual bool open(const std::string& url) = 0;
    virtual void close(int code = 1000) = 0;
    virtual bool is_open() const = 0;

    virtual bool send_text(const std::string& payload) = 0;
    // A binary WebSocket frame (the voice gateway's DAVE messages). Transports that cannot send one say so.
    virtual bool send_binary(const uint8_t* /*data*/, size_t /*len*/) { return false; }

    // Non-blocking. On Message, `out` holds one complete WebSocket message.
    // `is_text` is false for binary frames (zlib-stream arrives as binary).
    virtual RecvResult recv(std::vector<uint8_t>& out, bool& is_text) = 0;

    // Close code reported by the peer after Closed (0 if unknown).
    virtual int close_code() const { return 0; }
};

} // namespace net
