// WebSocket (RFC 6455) framing, pure: encode a masked client frame, assemble server frames into messages, and the
// handshake accept key. No sockets here, so it is host-tested byte for byte (tests/host/test_ws_frame.cpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace net {
namespace ws {

enum Opcode : uint8_t { Continuation = 0x0, Text = 0x1, Binary = 0x2, Close = 0x8, Ping = 0x9, Pong = 0xA };

// A complete, masked client frame (FIN set, no fragmentation) for `data`.
std::vector<uint8_t> encodeClientFrame(Opcode op, const uint8_t* data, size_t len, const uint8_t mask[4]);

// A Close frame payload: the 2-byte code and an optional reason.
std::vector<uint8_t> closePayload(int code, const std::string& reason = "");

struct Message {
    Opcode op = Text;               // Text, Binary, Close, Ping or Pong (continuations are assembled away)
    std::vector<uint8_t> data;      // for Close: code (2 bytes, big-endian) + reason
    int closeCode() const;          // Close only: the code, 1005 when none was sent
};

// Feed bytes as they arrive; take messages out. Control frames may arrive between the fragments of a data message.
class Parser {
public:
    void feed(const uint8_t* data, size_t len);
    enum class Status { NeedMore, Message, Error };
    Status next(Message& out);
    const std::string& error() const { return error_; }
    // Frames above this size are refused (a runaway length must not eat the console's memory).
    void setMaxMessage(size_t bytes) { maxMessage_ = bytes; }

private:
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    std::vector<uint8_t> assembling_;
    Opcode assemblingOp_ = Text;
    bool inFragment_ = false;
    size_t maxMessage_ = 32u * 1024u * 1024u;
    std::string error_;
};

// Sec-WebSocket-Accept for a Sec-WebSocket-Key: base64(sha1(key + GUID)).
std::string acceptKey(const std::string& clientKey);
std::string base64(const uint8_t* data, size_t len);

} // namespace ws
} // namespace net
