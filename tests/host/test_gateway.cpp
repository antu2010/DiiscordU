// Host test for the gateway state machine. Uses the JSON layer in src/util/json_safe.
// Build: mkdir -p build-host && cd build-host && cmake .. && make && ./test_gateway
#include <cassert>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include <zlib.h>

#include "tjson.h"
#include "discord/gateway.h"

using namespace discord;

// Compress `json` as one zlib-stream message (shared deflate context, Z_SYNC_FLUSH).
struct StreamCompressor {
    z_stream zs{};
    StreamCompressor() { deflateInit(&zs, Z_DEFAULT_COMPRESSION); }
    ~StreamCompressor() { deflateEnd(&zs); }
    std::vector<uint8_t> pack(const std::string& json) {
        std::vector<uint8_t> out(json.size() + 128);
        zs.next_in = (Bytef*)json.data();
        zs.avail_in = (uInt)json.size();
        zs.next_out = out.data();
        zs.avail_out = (uInt)out.size();
        deflate(&zs, Z_SYNC_FLUSH);
        out.resize(out.size() - zs.avail_out);
        return out;
    }
};

struct MockTransport : net::ITransport {
    bool opened = false;
    int opens = 0;
    std::string last_url;
    std::vector<std::string> sent;
    std::deque<std::vector<uint8_t>> inbox;
    bool closed_flag = false;
    int code = 0;

    bool open(const std::string& url) override { opened = true; ++opens; last_url = url; closed_flag = false; return true; }
    void close(int) override { opened = false; }
    bool is_open() const override { return opened; }
    bool send_text(const std::string& p) override { sent.push_back(p); return true; }
    net::RecvResult recv(std::vector<uint8_t>& out, bool& is_text) override {
        if (closed_flag) { closed_flag = false; return net::RecvResult::Closed; }
        if (inbox.empty()) return net::RecvResult::None;
        out = inbox.front(); inbox.pop_front(); is_text = false;
        return net::RecvResult::Message;
    }
    int close_code() const override { return code; }
};

static int op_of(const std::string& json) {
    djson::Json j = tj(json.c_str());
    int op = djson::View(j).integer("op", -1);
    return op;
}

int main() {
    MockTransport tx;
    StreamCompressor comp;
    std::vector<std::string> events;
    GatewayCallbacks cb;
    cb.on_dispatch = [&](const std::string& e, djson::View) { events.push_back(e); };

    Gateway gw(tx, cb);
    GatewayConfig cfg;
    cfg.token = "test-token";
    gw.connect(cfg);
    assert(tx.opens == 1);

    uint64_t now = 1000;
    gw.tick(now);
    assert(gw.state() == GatewayState::WaitHello);

    // Hello -> expect IDENTIFY.
    tx.inbox.push_back(comp.pack(R"({"op":10,"d":{"heartbeat_interval":10000}})"));
    gw.tick(now);
    assert(gw.state() == GatewayState::Identifying);
    assert(!tx.sent.empty() && op_of(tx.sent.back()) == op::Identify);
    assert(tx.sent.back().find("test-token") != std::string::npos);

    // READY (seq 1) -> Ready, dispatch fired.
    tx.inbox.push_back(comp.pack(
        R"({"op":0,"s":1,"t":"READY","d":{"session_id":"abc","resume_gateway_url":"wss://resume.example"}})"));
    gw.tick(now);
    assert(gw.state() == GatewayState::Ready);
    assert(events.size() == 1 && events[0] == "READY");

    // Heartbeat fires within one interval, carrying seq 1.
    size_t before = tx.sent.size();
    now += 10001;
    gw.tick(now);
    assert(tx.sent.size() == before + 1 && op_of(tx.sent.back()) == op::Heartbeat);
    assert(tx.sent.back().find("\"d\":1") != std::string::npos);

    // No ACK by the next interval -> zombie connection, reconnect scheduled.
    now += 10001;
    gw.tick(now);
    assert(gw.state() == GatewayState::Connecting);

    // After backoff the gateway reopens against the resume URL and RESUMEs after Hello.
    now += 2000;
    gw.tick(now);
    assert(tx.opens == 2);
    assert(tx.last_url.find("wss://resume.example") == 0);
    gw.tick(now); // Connecting -> WaitHello
    tx.inbox.clear();
    StreamCompressor comp2; // new connection => new zlib context
    tx.inbox.push_back(comp2.pack(R"({"op":10,"d":{"heartbeat_interval":10000}})"));
    gw.tick(now);
    assert(gw.state() == GatewayState::Resuming);
    assert(op_of(tx.sent.back()) == op::Resume);

    // Fatal close code (4004 auth failed) must not reconnect.
    tx.code = 4004;
    tx.closed_flag = true;
    gw.tick(now);
    assert(gw.state() == GatewayState::Closed);

    std::puts("test_gateway: OK");
    return 0;
}
