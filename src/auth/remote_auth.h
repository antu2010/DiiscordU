// QR-code login ("remote auth"), the way Discord's own desktop client does it and the way around the captcha that
// email/password login asks for:
//
//   1. connect to the remote-auth gateway, send our RSA public key
//   2. prove we hold the private key by decrypting a nonce and returning its SHA-256
//   3. receive a fingerprint -> show the QR code for https://discord.com/ra/<fingerprint>
//   4. the phone scans it (we learn who), the user confirms there, we receive a ticket
//   5. the ticket is exchanged over REST for the token, encrypted to our key (the App does that part)
//
// Poll-driven like the main gateway: no threads here, call tick() often. Transport and key are injected, so the
// host tests run the whole dance against a fake server.
#pragma once
#include <cstdint>
#include <functional>
#include <string>

#include "../net/transport.h"
#include "rsa_oaep.h"

namespace auth {

class RemoteAuth {
public:
    enum class State { Idle, Connecting, Handshake, ShowingQr, Scanned, GotTicket, Failed, Cancelled };

    struct Callbacks {
        std::function<void(const std::string& ticket)> onTicket; // the user confirmed on the phone
        std::function<void(const std::string& line)> onLog;
    };

    RemoteAuth(net::ITransport& transport, const RsaKey& key, Callbacks cb) : tx_(transport), key_(key), cb_(std::move(cb)) {}

    static const char* defaultUrl() { return "wss://remote-auth-gateway.discord.gg/?v=2"; }

    void start(const std::string& url);
    void cancel();
    void tick(uint64_t nowMs);

    State state() const { return state_; }
    const std::string& qrUrl() const { return qrUrl_; }         // set in ShowingQr / Scanned
    const std::string& scannedUser() const { return user_; }    // set in Scanned: the name to confirm on the phone
    const std::string& error() const { return error_; }
    bool finished() const { return state_ == State::GotTicket || state_ == State::Failed || state_ == State::Cancelled; }

private:
    void handle(const std::string& text, uint64_t nowMs);
    void fail(const std::string& why);
    void log(const std::string& s) { if (cb_.onLog) cb_.onLog(s); }

    net::ITransport& tx_;
    const RsaKey& key_;
    Callbacks cb_;
    State state_ = State::Idle;
    std::string url_, qrUrl_, user_, error_;
    uint64_t heartbeatMs_ = 41250, nextHeartbeat_ = 0, deadline_ = 0, startedAt_ = 0;
};

} // namespace auth
