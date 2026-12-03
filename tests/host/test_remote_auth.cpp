// QR sign-in protocol against tls_ws_server.py's fake remote-auth service, over real TLS: hello, init with our public
// key, nonce proof, fingerprint -> QR link, "scanned by", ticket; plus the expiry and the missing-Origin refusal.
// Usage: test_remote_auth <workdir with ca.pem and port>
#include "check.h"
#include "auth/remote_auth.h"
#include "net/dns_client.h"
#include "net/net_time.h"
#include "net/tls_conn.h"
#include "net/ws_client.h"

#include <csignal>
#include <cstdio>
#include <fstream>
#include <sstream>

static std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void pump(auth::RemoteAuth& ra, int ms, const std::function<bool()>& until) {
    const int64_t end = nettime::nowMs() + ms;
    while (nettime::nowMs() < end && !until()) {
        ra.tick((uint64_t)nettime::nowMs());
        nettime::sleepMs(5);
    }
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) return 2;
    const std::string work = argv[1];
    const int port = atoi(slurp(work + "/port").c_str());
    tlsconn::setExtraRootsForTests(slurp(work + "/ca.pem"));
    dns::setHostOverride("gateway.test", "127.0.0.1");
    const std::string base = "wss://gateway.test:" + std::to_string(port);

    auth::RsaKey key;
    std::string err;
    CHECK(key.generate(2048, err));
    using S = auth::RemoteAuth::State;

    {   // the whole happy path
        net::WsClient ws;
        ws.setExtraHeaders("Origin: https://discord.com\r\n");
        std::string ticket;
        std::vector<S> seen;
        auth::RemoteAuth::Callbacks cb;
        cb.onTicket = [&](const std::string& t) { ticket = t; };
        auth::RemoteAuth ra(ws, key, cb);
        CHECK(ra.state() == S::Idle);
        ra.start(base + "/ra?v=2");
        pump(ra, 10000, [&] { if (seen.empty() || seen.back() != ra.state()) seen.push_back(ra.state()); return ra.state() == S::ShowingQr; });
        CHECK(ra.state() == S::ShowingQr);
        CHECK_STR(ra.qrUrl(), "https://discord.com/ra/" + key.publicKeyFingerprint());   // what Discord derived from OUR key
        pump(ra, 10000, [&] { return ra.state() == S::Scanned; });
        CHECK(ra.state() == S::Scanned);
        CHECK_STR(ra.scannedUser(), "Test Alt");
        pump(ra, 10000, [&] { return ra.finished(); });
        CHECK(ra.state() == S::GotTicket);
        CHECK_STR(ticket, "TICKET1");
    }
    {   // the QR code expires when nobody scans it
        net::WsClient ws;
        ws.setExtraHeaders("Origin: https://discord.com\r\n");
        auth::RemoteAuth ra(ws, key, auth::RemoteAuth::Callbacks());
        ra.start(base + "/ra?mode=expire");
        pump(ra, 10000, [&] { return ra.finished(); });
        CHECK(ra.state() == S::Failed);
        CHECK_STR(ra.error(), "the QR code expired");
    }
    {   // a fingerprint that is not the one our key gives: refuse, and never show a QR code
        net::WsClient ws;
        ws.setExtraHeaders("Origin: https://discord.com\r\n");
        auth::RemoteAuth ra(ws, key, auth::RemoteAuth::Callbacks());
        ra.start(base + "/ra?mode=badfp");
        pump(ra, 10000, [&] { return ra.finished(); });
        CHECK(ra.state() == S::Failed);
        CHECK(ra.error().find("fingerprint mismatch") != std::string::npos);
        CHECK(ra.qrUrl().empty());
    }
    {   // without the Origin header Discord's service refuses: a clear failure, not a hang
        net::WsClient ws;
        auth::RemoteAuth ra(ws, key, auth::RemoteAuth::Callbacks());
        ra.start(base + "/ra?v=2");
        pump(ra, 10000, [&] { return ra.finished(); });
        CHECK(ra.state() == S::Failed && !ra.error().empty());
    }
    {   // cancelling
        net::WsClient ws;
        ws.setExtraHeaders("Origin: https://discord.com\r\n");
        auth::RemoteAuth ra(ws, key, auth::RemoteAuth::Callbacks());
        ra.start(base + "/ra?mode=expire");
        pump(ra, 10000, [&] { return ra.state() == S::ShowingQr; });
        ra.cancel();
        CHECK(ra.state() == S::Cancelled && ra.finished());
    }
    return check::finish("test_remote_auth");
}
