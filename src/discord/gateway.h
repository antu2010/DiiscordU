// Discord gateway (v10, JSON, zlib-stream) as a poll-driven state machine.
// No threads inside: call tick() regularly from whichever thread owns the transport.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../net/transport.h"
#include "../util/json_safe.h"

struct z_stream_s;

namespace discord {

// The largest gateway frame accepted, compressed or not (the WebSocket layer allows the same).
constexpr size_t kMaxGatewayPayload = 32u * 1024u * 1024u;

namespace op {
constexpr int Dispatch = 0, Heartbeat = 1, Identify = 2, Resume = 6, Reconnect = 7,
              InvalidSession = 9, Hello = 10, HeartbeatAck = 11;
}

// Persistent zlib inflater for compress=zlib-stream. Messages are complete when the
// accumulated buffer ends with 00 00 FF FF.
class ZlibStream {
public:
    ZlibStream();
    ~ZlibStream();
    ZlibStream(const ZlibStream&) = delete;
    ZlibStream& operator=(const ZlibStream&) = delete;

    void reset();
    // Returns true and fills `out` when a full message has been inflated.
    bool feed(const uint8_t* data, size_t len, std::string& out);

private:
    std::unique_ptr<z_stream_s> zs_;
    std::vector<uint8_t> pending_;
    bool ok_ = false;
};

enum class GatewayState { Idle, Connecting, WaitHello, Identifying, Ready, Resuming, Closed };

struct GatewayConfig {
    std::string token;
    std::string url = "wss://gateway.discord.gg/?v=10&encoding=json&compress=zlib-stream";
    // Raw JSON for the IDENTIFY "d" object, minus the token (filled in automatically).
    // Left empty => a minimal default. TODO(import): replace with the exact
    // properties/capabilities/client_state that TriCord sends once its source is available.
    std::string identify_extra_json;
};

struct GatewayCallbacks {
    // `event` is the dispatch name (READY, MESSAGE_CREATE, ...). `d` is owned by the gateway,
    // valid only for the duration of the call.
    std::function<void(const std::string& event, djson::View d)> on_dispatch;
    std::function<void(GatewayState)> on_state;
    std::function<void(int close_code, bool will_reconnect)> on_closed;
    std::function<void(const std::string&)> on_log;
};

class Gateway {
public:
    Gateway(net::ITransport& transport, GatewayCallbacks cb);

    void connect(const GatewayConfig& cfg);
    void disconnect();
    // `now_ms` must be monotonic.
    void tick(uint64_t now_ms);

    GatewayState state() const { return state_; }
    bool send_json(const std::string& json);

private:
    void handle_message(const std::string& text, uint64_t now_ms);
    void send_heartbeat(uint64_t now_ms);
    void send_identify();
    void send_resume();
    void begin_reconnect(bool can_resume, uint64_t now_ms);
    void set_state(GatewayState s);
    void log(const std::string& s);
    static bool close_is_fatal(int code);

    net::ITransport& tx_;
    GatewayCallbacks cb_;
    GatewayConfig cfg_;
    ZlibStream zlib_;
    GatewayState state_ = GatewayState::Idle;

    int64_t seq_ = -1;
    std::string session_id_;
    std::string resume_url_;
    uint64_t hb_interval_ms_ = 0;
    uint64_t next_hb_ms_ = 0;
    bool awaiting_ack_ = false;
    bool want_reconnect_ = false;
    uint64_t reconnect_at_ms_ = 0;
    uint32_t reconnect_attempts_ = 0;
    uint64_t last_now_ms_ = 0;
};

} // namespace discord
