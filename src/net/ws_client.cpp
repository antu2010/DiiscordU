#include "ws_client.h"

#include "http.h"
#include "net_time.h"
#include "../util/log.h"

#include <cstring>

namespace net {

void WsClient::fillMask(uint8_t mask[4]) {
    // xorshift64*: masking keys only need to be unpredictable to a proxy, not cryptographic.
    if (rng_ == 0) rng_ = (uint64_t)nettime::nowMs() * 0x9E3779B97F4A7C15ull ^ (uint64_t)(uintptr_t)this ^ 0xD1B54A32D192ED03ull;
    rng_ ^= rng_ >> 12;
    rng_ ^= rng_ << 25;
    rng_ ^= rng_ >> 27;
    const uint64_t v = rng_ * 0x2545F4914F6CDD1Dull;
    mask[0] = (uint8_t)(v >> 56);
    mask[1] = (uint8_t)(v >> 40);
    mask[2] = (uint8_t)(v >> 24);
    mask[3] = (uint8_t)(v >> 8);
}

bool WsClient::open(const std::string& url) {
    close(1000);
    error_.clear();
    closeSent_ = false;
    closeCode_ = 0;
    parser_ = ws::Parser();

    static const char kWss[] = "wss://";
    if (url.compare(0, sizeof(kWss) - 1, kWss) != 0) { error_ = "only wss:// URLs are supported"; return false; }
    std::string host, path;
    int port = 443;
    if (!splitHttpsUrl("https://" + url.substr(sizeof(kWss) - 1), host, port, path)) { error_ = "bad URL"; return false; }

    const int64_t deadline = nettime::nowMs() + 20000;
    dcu::logf("ws: opening wss://%s:%d", host.c_str(), port);
    if (!conn_.open(host, port, 15, error_)) return false;

    uint8_t keyBytes[16];
    for (int i = 0; i < 16; i += 4) fillMask(keyBytes + i);
    const std::string key = ws::base64(keyBytes, sizeof(keyBytes));
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + (port != 443 ? ":" + std::to_string(port) : "") +
                      "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
                      "\r\nSec-WebSocket-Version: 13\r\n" + extraHeaders_ + "\r\n";
    if (!conn_.write(req.data(), (int)req.size())) { error_ = "could not send the upgrade request"; conn_.close(); return false; }

    std::string raw;
    uint8_t buf[2048];
    size_t headEnd = std::string::npos;
    while (headEnd == std::string::npos) {
        if (nettime::nowMs() > deadline) { error_ = "websocket upgrade timed out"; conn_.close(); return false; }
        const int n = conn_.read(buf, sizeof(buf));
        if (n > 0) {
            raw.append((char*)buf, (size_t)n);
            if (raw.size() > 16384) { error_ = "upgrade response too large"; conn_.close(); return false; }
            headEnd = raw.find("\r\n\r\n");
        } else if (n == -2) {
            conn_.waitReadable(50);
        } else {
            error_ = "connection closed during the upgrade";
            conn_.close();
            return false;
        }
    }
    HttpResponse resp;
    // Parse just the head: give it a zero-length body.
    std::string head = raw.substr(0, headEnd + 4);
    head.insert(headEnd, "\r\nContent-Length: 0");
    parseResponse(head, resp);
    if (resp.status != 101) {
        error_ = "the server refused the websocket upgrade (HTTP " + std::to_string(resp.status) + ")";
        conn_.close();
        return false;
    }
    if (resp.header("sec-websocket-accept") != ws::acceptKey(key)) {
        error_ = "bad Sec-WebSocket-Accept";
        conn_.close();
        return false;
    }
    // Anything the server sent right behind the head already belongs to the frame stream.
    if (raw.size() > headEnd + 4) parser_.feed((const uint8_t*)raw.data() + headEnd + 4, raw.size() - (headEnd + 4));
    open_ = true;
    dcu::logf("ws: %s upgraded", host.c_str());
    return true;
}

bool WsClient::sendFrame(ws::Opcode op, const uint8_t* data, size_t len) {
    if (!conn_.isOpen()) return false;
    uint8_t mask[4];
    std::lock_guard<std::mutex> lock(writeMutex_);
    fillMask(mask);
    const std::vector<uint8_t> f = ws::encodeClientFrame(op, data, len, mask);
    return conn_.write(f.data(), (int)f.size());
}

bool WsClient::send_text(const std::string& payload) {
    if (!open_) return false;
    return sendFrame(ws::Text, (const uint8_t*)payload.data(), payload.size());
}

bool WsClient::send_binary(const uint8_t* data, size_t len) { return open_ && sendFrame(ws::Binary, data, len); }

void WsClient::close(int code) {
    if (conn_.isOpen()) {
        if (open_ && !closeSent_) {
            const std::vector<uint8_t> p = ws::closePayload(code);
            sendFrame(ws::Close, p.data(), p.size());
            closeSent_ = true;
        }
        conn_.close();
    }
    open_ = false;
}

RecvResult WsClient::recv(std::vector<uint8_t>& out, bool& is_text) {
    if (!conn_.isOpen()) return open_ ? RecvResult::Closed : RecvResult::None;
    uint8_t buf[4096];
    for (int spins = 0; spins < 64; spins++) {
        ws::Message m;
        const ws::Parser::Status st = parser_.next(m);
        if (st == ws::Parser::Status::Error) {
            error_ = parser_.error();
            closeCode_ = 1002;
            close(1002);
            return RecvResult::Closed;
        }
        if (st == ws::Parser::Status::Message) {
            switch (m.op) {
            case ws::Ping:
                sendFrame(ws::Pong, m.data.data(), m.data.size());
                continue;
            case ws::Pong:
                continue;
            case ws::Close:
                closeCode_ = m.closeCode();
                if (!closeSent_) {
                    sendFrame(ws::Close, m.data.data(), m.data.size() >= 2 ? 2 : 0); // echo the code
                    closeSent_ = true;
                }
                conn_.close();
                open_ = false;
                return RecvResult::Closed;
            default:
                out = std::move(m.data);
                is_text = (m.op == ws::Text);
                return RecvResult::Message;
            }
        }
        // Need more bytes.
        const int n = conn_.read(buf, sizeof(buf));
        if (n > 0) {
            parser_.feed(buf, (size_t)n);
            continue;
        }
        if (n == -2) return RecvResult::None;
        // The peer vanished without a close frame.
        closeCode_ = 1006;
        conn_.close();
        open_ = false;
        return RecvResult::Closed;
    }
    return RecvResult::None; // a lot arrived: the next call carries on
}

} // namespace net
