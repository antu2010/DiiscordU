#include "gateway.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <nlohmann/json.hpp>
#include <zlib.h>

#include "../util/json_safe.h"
#include "../util/secure_zero.h"

namespace discord {

// ---------------------------------------------------------------- ZlibStream

ZlibStream::ZlibStream() : zs_(new z_stream) { reset(); }

ZlibStream::~ZlibStream() {
    if (ok_) inflateEnd(zs_.get());
}

void ZlibStream::reset() {
    if (ok_) inflateEnd(zs_.get());
    std::memset(zs_.get(), 0, sizeof(z_stream));
    ok_ = (inflateInit(zs_.get()) == Z_OK);
    pending_.clear();
}

bool ZlibStream::feed(const uint8_t* data, size_t len, std::string& out) {
    if (!ok_) return false;
    pending_.insert(pending_.end(), data, data + len);

    const size_t n = pending_.size();
    if (n < 4 || pending_[n - 4] != 0x00 || pending_[n - 3] != 0x00 ||
        pending_[n - 2] != 0xFF || pending_[n - 1] != 0xFF)
        return false; // message not complete yet

    out.clear();
    zs_->next_in = pending_.data();
    zs_->avail_in = static_cast<uInt>(pending_.size());

    uint8_t buf[16 * 1024];
    int rc = Z_OK;
    do {
        if (out.size() > kMaxGatewayPayload) { pending_.clear(); return false; } // a decompression bomb, not a gateway frame
        zs_->next_out = buf;
        zs_->avail_out = sizeof(buf);
        rc = inflate(zs_.get(), Z_SYNC_FLUSH);
        if (rc != Z_OK && rc != Z_BUF_ERROR && rc != Z_STREAM_END) {
            pending_.clear();
            return false;
        }
        out.append(reinterpret_cast<char*>(buf), sizeof(buf) - zs_->avail_out);
    } while (zs_->avail_in > 0 || zs_->avail_out == 0);

    pending_.clear();
    return true;
}

// ------------------------------------------------------------------- Gateway

Gateway::Gateway(net::ITransport& transport, GatewayCallbacks cb)
    : tx_(transport), cb_(std::move(cb)) {}

void Gateway::log(const std::string& s) {
    if (cb_.on_log) cb_.on_log(s);
}

void Gateway::set_state(GatewayState s) {
    if (state_ == s) return;
    state_ = s;
    if (cb_.on_state) cb_.on_state(s);
}

bool Gateway::close_is_fatal(int code) {
    // Authentication failed, invalid shard/API version/intents: retrying cannot help.
    return code == 4004 || code == 4010 || code == 4011 || code == 4012 || code == 4013 ||
           code == 4014;
}

void Gateway::connect(const GatewayConfig& cfg) {
    cfg_ = cfg;
    seq_ = -1;
    session_id_.clear();
    resume_url_.clear();
    hb_interval_ms_ = 0;
    awaiting_ack_ = false;
    want_reconnect_ = false;
    reconnect_attempts_ = 0;
    zlib_.reset();
    set_state(GatewayState::Connecting);
    if (!tx_.open(cfg_.url)) {
        log("transport open failed");
        begin_reconnect(false, last_now_ms_);
    }
}

void Gateway::disconnect() {
    want_reconnect_ = false;
    tx_.close(1000);
    set_state(GatewayState::Closed);
}

bool Gateway::send_json(const std::string& json) { return tx_.send_text(json); }

void Gateway::send_heartbeat(uint64_t now_ms) {
    djson::Json p = djson::Json::object();
    p["op"] = op::Heartbeat;
    if (seq_ < 0) p["d"] = nullptr;
    else p["d"] = seq_;
    tx_.send_text(djson::dump(p));
    awaiting_ack_ = true;
    next_hb_ms_ = now_ms + hb_interval_ms_;
}

void Gateway::send_identify() {
    djson::Json root = djson::Json::object();
    root["op"] = op::Identify;
    djson::Json d = djson::Json::object();
    d["token"] = cfg_.token;

    djson::Json props = djson::Json::object();
    props["os"] = "Nintendo Wii U";
    props["browser"] = "DiiscordU";
    props["device"] = "DiiscordU";
    d["properties"] = std::move(props);

    if (!cfg_.identify_extra_json.empty()) {
        djson::Json extra;
        if (djson::parse(cfg_.identify_extra_json, extra, djson::kMaxSmallPayload) && extra.is_object()) {
            for (auto it = extra.begin(); it != extra.end(); ++it) {
                if (it.key() == "token") continue; // never overridden
                d[it.key()] = it.value();
            }
        } else {
            log("identify_extra_json is not valid JSON, ignored");
        }
    }
    root["d"] = std::move(d);
    std::string wire = djson::dump(root); // holds the token: wiped once sent
    tx_.send_text(wire);
    dcu::secureZero(wire);
    djson::wipe(root);
    set_state(GatewayState::Identifying);
}

void Gateway::send_resume() {
    djson::Json root = djson::Json::object();
    root["op"] = op::Resume;
    djson::Json d = djson::Json::object();
    d["token"] = cfg_.token;
    d["session_id"] = session_id_;
    d["seq"] = seq_;
    root["d"] = std::move(d);
    std::string wire = djson::dump(root);
    tx_.send_text(wire);
    dcu::secureZero(wire);
    djson::wipe(root);
    set_state(GatewayState::Resuming);
}

void Gateway::begin_reconnect(bool can_resume, uint64_t now_ms) {
    tx_.close(can_resume ? 4000 : 1000); // non-1000/1001 keeps the session resumable
    if (!can_resume) {
        session_id_.clear();
        resume_url_.clear();
        seq_ = -1;
    }
    hb_interval_ms_ = 0;
    awaiting_ack_ = false;
    want_reconnect_ = true;
    const uint32_t shift = std::min<uint32_t>(reconnect_attempts_, 5);
    const uint64_t backoff = std::min<uint64_t>(30000, 1000ull << shift);
    reconnect_at_ms_ = now_ms + backoff;
    ++reconnect_attempts_;
    set_state(GatewayState::Connecting);
    if (cb_.on_closed) cb_.on_closed(tx_.close_code(), true);
}

void Gateway::handle_message(const std::string& text, uint64_t now_ms) {
    djson::Json doc;
    if (!djson::parse(text, doc, kMaxGatewayPayload)) {
        log("unparseable gateway message");
        return;
    }
    const djson::View msg(doc);
    if (!msg.isObject()) {
        log("gateway message is not an object");
        return;
    }
    const djson::View jd = msg["d"];
    const int opcode = msg["op"].isNumber() ? msg.integer("op", -1) : -1;
    if (msg["s"].isNumber()) seq_ = msg.integer64("s");

    switch (opcode) {
    case op::Hello: {
        // Believe the server, within reason: a bogus interval must not turn into a heartbeat flood or a dead timer.
        const double iv = jd["heartbeat_interval"].isNumber() ? jd.number("heartbeat_interval") : 41250.0;
        hb_interval_ms_ = static_cast<uint64_t>(iv < 1000.0 ? 1000.0 : iv > 300000.0 ? 300000.0 : iv);
        // First heartbeat after interval * jitter(0..1), per the gateway docs.
        const double jitter = static_cast<double>(std::rand()) / static_cast<double>(RAND_MAX);
        next_hb_ms_ = now_ms + static_cast<uint64_t>(hb_interval_ms_ * jitter);
        awaiting_ack_ = false;
        if (!session_id_.empty() && seq_ >= 0)
            send_resume();
        else
            send_identify();
        break;
    }
    case op::Heartbeat:
        send_heartbeat(now_ms);
        break;
    case op::HeartbeatAck:
        awaiting_ack_ = false;
        break;
    case op::Reconnect:
        log("server requested reconnect");
        begin_reconnect(true, now_ms);
        break;
    case op::InvalidSession: {
        const bool resumable = jd.isTrue();
        log(resumable ? "invalid session (resumable)" : "invalid session");
        begin_reconnect(resumable, now_ms);
        break;
    }
    case op::Dispatch: {
        const std::string name = msg["t"].asString(64);
        if (name == "READY") {
            const std::string sid = jd["session_id"].isString() ? jd.str("session_id", djson::kMaxName) : "";
            const std::string rurl = jd["resume_gateway_url"].isString() ? jd.str("resume_gateway_url", djson::kMaxUrl) : "";
            if (!sid.empty()) session_id_ = sid;
            // The resume URL is later opened as-is: only a wss:// URL is acceptable.
            if (rurl.compare(0, 6, "wss://") == 0) resume_url_ = rurl;
            reconnect_attempts_ = 0;
            set_state(GatewayState::Ready);
        } else if (name == "RESUMED") {
            reconnect_attempts_ = 0;
            set_state(GatewayState::Ready);
        }
        if (cb_.on_dispatch) cb_.on_dispatch(name, jd);
        break;
    }
    default:
        break;
    }
}

void Gateway::tick(uint64_t now_ms) {
    last_now_ms_ = now_ms;

    // Pending reconnect.
    if (want_reconnect_) {
        if (now_ms < reconnect_at_ms_) return;
        want_reconnect_ = false;
        zlib_.reset();
        std::string url = cfg_.url;
        if (!session_id_.empty() && !resume_url_.empty())
            url = resume_url_ + "/?v=10&encoding=json&compress=zlib-stream";
        set_state(GatewayState::Connecting);
        if (!tx_.open(url)) {
            log("reconnect open failed");
            begin_reconnect(false, now_ms);
        }
        return;
    }

    if (state_ == GatewayState::Idle || state_ == GatewayState::Closed) return;

    if (state_ == GatewayState::Connecting && tx_.is_open()) set_state(GatewayState::WaitHello);

    // Drain a bounded number of messages per tick so the UI loop never starves.
    for (int i = 0; i < 64; ++i) {
        std::vector<uint8_t> raw;
        bool is_text = false;
        const net::RecvResult r = tx_.recv(raw, is_text);
        if (r == net::RecvResult::None) break;

        if (r == net::RecvResult::Closed) {
            const int code = tx_.close_code();
            log("socket closed, code " + std::to_string(code));
            if (close_is_fatal(code)) {
                want_reconnect_ = false;
                set_state(GatewayState::Closed);
                if (cb_.on_closed) cb_.on_closed(code, false);
            } else {
                begin_reconnect(code != 4007 && code != 4009 ? true : false, now_ms);
            }
            return;
        }

        std::string text;
        if (is_text) {
            text.assign(raw.begin(), raw.end());
        } else if (!zlib_.feed(raw.data(), raw.size(), text)) {
            continue; // partial zlib-stream message, or inflate error
        }
        handle_message(text, now_ms);
        if (want_reconnect_) return;
    }

    // Heartbeat timer.
    if (hb_interval_ms_ > 0 && now_ms >= next_hb_ms_ &&
        (state_ == GatewayState::Identifying || state_ == GatewayState::Resuming ||
         state_ == GatewayState::Ready)) {
        if (awaiting_ack_) {
            log("heartbeat not acknowledged, reconnecting");
            begin_reconnect(true, now_ms);
        } else {
            send_heartbeat(now_ms);
        }
    }
}

} // namespace discord
