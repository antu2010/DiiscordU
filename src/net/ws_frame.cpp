#include "ws_frame.h"

#include <cstring>

#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>

namespace net {
namespace ws {

std::vector<uint8_t> encodeClientFrame(Opcode op, const uint8_t* data, size_t len, const uint8_t mask[4]) {
    std::vector<uint8_t> f;
    f.reserve(len + 14);
    f.push_back((uint8_t)(0x80 | op));
    if (len < 126) {
        f.push_back((uint8_t)(0x80 | len));
    } else if (len <= 0xFFFF) {
        f.push_back(0x80 | 126);
        f.push_back((uint8_t)(len >> 8));
        f.push_back((uint8_t)len);
    } else {
        f.push_back(0x80 | 127);
        for (int i = 7; i >= 0; i--) f.push_back((uint8_t)((uint64_t)len >> (8 * i)));
    }
    f.insert(f.end(), mask, mask + 4);
    for (size_t i = 0; i < len; i++) f.push_back(data[i] ^ mask[i & 3]);
    return f;
}

std::vector<uint8_t> closePayload(int code, const std::string& reason) {
    std::vector<uint8_t> p;
    p.push_back((uint8_t)(code >> 8));
    p.push_back((uint8_t)code);
    p.insert(p.end(), reason.begin(), reason.end());
    return p;
}

int Message::closeCode() const {
    if (op != Close || data.size() < 2) return 1005;
    return (data[0] << 8) | data[1];
}

void Parser::feed(const uint8_t* data, size_t len) {
    // Drop what has been consumed once it dominates the buffer.
    if (pos_ > 0 && pos_ >= buf_.size() / 2) {
        buf_.erase(buf_.begin(), buf_.begin() + (long)pos_);
        pos_ = 0;
    }
    buf_.insert(buf_.end(), data, data + len);
}

Parser::Status Parser::next(Message& out) {
    for (;;) {
        const size_t avail = buf_.size() - pos_;
        if (avail < 2) return Status::NeedMore;
        const uint8_t* p = buf_.data() + pos_;
        const bool fin = (p[0] & 0x80) != 0;
        const uint8_t opcode = p[0] & 0x0F;
        const bool masked = (p[1] & 0x80) != 0;
        uint64_t len = p[1] & 0x7F;
        size_t head = 2;
        if (len == 126) {
            if (avail < 4) return Status::NeedMore;
            len = ((uint64_t)p[2] << 8) | p[3];
            head = 4;
        } else if (len == 127) {
            if (avail < 10) return Status::NeedMore;
            len = 0;
            for (int i = 0; i < 8; i++) len = (len << 8) | p[2 + i];
            head = 10;
        }
        if (p[0] & 0x70) { error_ = "reserved bits set"; return Status::Error; }
        if (len > maxMessage_) { error_ = "frame too large"; return Status::Error; }
        const bool control = (opcode & 0x8) != 0;
        if (control && (!fin || len > 125)) { error_ = "bad control frame"; return Status::Error; }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (avail < head + 4) return Status::NeedMore;
            memcpy(mask, p + head, 4);
            head += 4;
        }
        if (avail < head + (size_t)len) return Status::NeedMore;

        std::vector<uint8_t> payload(p + head, p + head + (size_t)len);
        if (masked) for (size_t i = 0; i < payload.size(); i++) payload[i] ^= mask[i & 3];
        pos_ += head + (size_t)len;

        if (control) {
            out.op = (Opcode)opcode;
            out.data = std::move(payload);
            return Status::Message;
        }
        if (opcode == Continuation) {
            if (!inFragment_) { error_ = "unexpected continuation"; return Status::Error; }
        } else if (opcode == Text || opcode == Binary) {
            if (inFragment_) { error_ = "new message inside a fragmented one"; return Status::Error; }
            assembling_.clear();
            assemblingOp_ = (Opcode)opcode;
            inFragment_ = true;
        } else {
            error_ = "unknown opcode";
            return Status::Error;
        }
        if (assembling_.size() + payload.size() > maxMessage_) { error_ = "message too large"; return Status::Error; }
        assembling_.insert(assembling_.end(), payload.begin(), payload.end());
        if (fin) {
            out.op = assemblingOp_;
            out.data = std::move(assembling_);
            assembling_.clear();
            inFragment_ = false;
            return Status::Message;
        }
        // not finished: loop for the next frame
    }
}

std::string base64(const uint8_t* data, size_t len) {
    std::string out(4 * ((len + 2) / 3) + 1, '\0');
    size_t olen = 0;
    mbedtls_base64_encode((unsigned char*)&out[0], out.size(), &olen, data, len);
    out.resize(olen);
    return out;
}

std::string acceptKey(const std::string& clientKey) {
    static const char kGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const std::string in = clientKey + kGuid;
    unsigned char digest[20];
    mbedtls_sha1_ret((const unsigned char*)in.data(), in.size(), digest);
    return base64(digest, sizeof(digest));
}

} // namespace ws
} // namespace net
