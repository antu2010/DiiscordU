#include "remote_auth.h"

#include <nlohmann/json.hpp>

#include "../util/json_safe.h"

namespace auth {

namespace {
using djson::Json;
// Frames of the QR login socket are tiny; the base64 blobs in them (RSA-encrypted) are under 1 KB.
constexpr size_t kMaxFrame = 64 * 1024;
constexpr size_t kMaxBlob = 8 * 1024;
std::string send(const Json& o) { return djson::dump(o); }
} // namespace

void RemoteAuth::start(const std::string& url) {
    url_ = url;
    qrUrl_.clear();
    user_.clear();
    error_.clear();
    state_ = State::Connecting;
}

void RemoteAuth::cancel() {
    if (state_ == State::Idle || finished()) return;
    tx_.close(1000);
    state_ = State::Cancelled;
}

void RemoteAuth::fail(const std::string& why) {
    error_ = why;
    log("remote auth failed: " + why);
    tx_.close(1000);
    state_ = State::Failed;
}

void RemoteAuth::tick(uint64_t nowMs) {
    if (state_ == State::Idle || finished()) return;
    if (state_ == State::Connecting) {
        startedAt_ = nowMs;
        log("remote auth: connecting");
        if (!tx_.open(url_)) { fail("could not reach Discord's QR login service"); return; }
        state_ = State::Handshake;
        deadline_ = nowMs + 120000; // until hello says otherwise
    }
    for (int i = 0; i < 16; i++) {
        std::vector<uint8_t> raw;
        bool isText = false;
        const net::RecvResult r = tx_.recv(raw, isText);
        if (r == net::RecvResult::None) break;
        if (r == net::RecvResult::Closed) {
            // Discord closes the socket itself once the ticket has been handed out.
            if (state_ != State::GotTicket) fail("the connection to Discord's QR login service closed (" + std::to_string(tx_.close_code()) + ")");
            return;
        }
        handle(std::string(raw.begin(), raw.end()), nowMs);
        if (finished()) return;
    }
    if (nextHeartbeat_ && nowMs >= nextHeartbeat_) {
        tx_.send_text("{\"op\":\"heartbeat\"}");
        nextHeartbeat_ = nowMs + heartbeatMs_;
    }
    if (nowMs > deadline_) fail("the QR code expired");
}

void RemoteAuth::handle(const std::string& text, uint64_t nowMs) {
    Json doc;
    if (!djson::parse(text, doc, kMaxFrame)) return;
    const djson::View msg(doc);
    if (!msg.isObject()) return;
    const std::string op = msg.str("op", 64);
    std::string err;

    if (op == "hello") {
        const double hb = msg.number("heartbeat_interval"), to = msg.number("timeout_ms");
        if (hb >= 1000 && hb <= 600000) heartbeatMs_ = (uint64_t)hb;
        if (to > 0 && to <= 3600000.0) deadline_ = nowMs + (uint64_t)to;
        nextHeartbeat_ = nowMs + heartbeatMs_;
        Json o = Json::object();
        o["op"] = "init";
        o["encoded_public_key"] = key_.publicKeyBase64();
        tx_.send_text(send(o));
    } else if (op == "nonce_proof") {
        std::string nonce;
        if (!key_.decryptBase64(msg.str("encrypted_nonce", kMaxBlob), nonce, err)) { fail("QR handshake, " + err); return; }
        log("remote auth: nonce opened (OAEP-" + key_.lastHash() + ")");
        Json o = Json::object();
        o["op"] = "nonce_proof";
        // The proof is the decrypted nonce itself, base64url-encoded: NOT a hash of it. (Hashing it, as an earlier version of
        // this did, makes Discord close the connection with code 4002.)
        o["nonce"] = base64UrlNoPad(nonce);
        tx_.send_text(send(o));
    } else if (op == "pending_remote_init") {
        const std::string fp = msg.str("fingerprint", djson::kMaxName);
        if (fp.empty()) { fail("Discord sent no QR code"); return; }
        // Discord derives the fingerprint from the public key we sent. If it is not the one we compute, the key was altered
        // or misread on the way: do not show a QR code that would hand the token to anyone but us.
        if (fp != key_.publicKeyFingerprint()) { fail("Discord's QR login did not recognise our key (fingerprint mismatch)"); return; }
        qrUrl_ = "https://discord.com/ra/" + fp;
        state_ = State::ShowingQr;
        log("remote auth: QR ready");
    } else if (op == "pending_ticket") {
        // "id:discriminator:avatar:username", encrypted: who is scanning, so the screen can say "confirm on your phone".
        std::string who;
        if (key_.decryptBase64(msg.str("encrypted_user_payload", kMaxBlob), who, err)) {
            std::string parts[4];
            size_t n = 0, from = 0;
            while (n < 3) {
                const size_t c = who.find(':', from);
                if (c == std::string::npos) break;
                parts[n++] = who.substr(from, c - from);
                from = c + 1;
            }
            user_ = n == 3 ? djson::truncateUtf8(who.substr(from), djson::kMaxName) : "someone";
        } else {
            user_ = "someone";
        }
        state_ = State::Scanned;
        log("remote auth: scanned by " + user_);
    } else if (op == "pending_login") {
        const std::string ticket = msg.str("ticket", djson::kMaxToken);
        if (ticket.empty()) { fail("Discord sent no login ticket"); return; }
        state_ = State::GotTicket;
        log("remote auth: got the ticket");
        if (cb_.onTicket) cb_.onTicket(ticket);
        tx_.close(1000);
    } else if (op == "cancel") {
        state_ = State::Cancelled;
        error_ = "cancelled on the phone";
        tx_.close(1000);
    }
}

} // namespace auth
