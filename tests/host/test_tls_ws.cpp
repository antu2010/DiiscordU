// End to end over real TLS 1.2: the HTTPS client, the WebSocket client and the Gateway against tls_ws_server.py
// (a throw-away CA, an ECDSA certificate for gateway.test, a fake Discord-style gateway with zlib-stream).
// Usage: test_tls_ws <workdir the server wrote ca.pem and port into>
#include "check.h"
#include "discord/api.h"
#include "discord/gateway.h"
#include "net/dns_client.h"
#include "net/http.h"
#include "net/net_time.h"
#include "net/tls_conn.h"
#include "net/ws_client.h"

#include "tjson.h"

#include <csignal>
#include <cstdio>
#include <fstream>
#include <sstream>

static std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN); // (the console has no SIGPIPE; a PC kills the process on a write to a closed socket)
    if (argc < 2) { fprintf(stderr, "usage: test_tls_ws <workdir>\n"); return 2; }
    const std::string work = argv[1];
    const int port = atoi(slurp(work + "/port").c_str());
    const std::string ca = slurp(work + "/ca.pem");
    CHECK(port > 0 && !ca.empty());
    tlsconn::setExtraRootsForTests(ca);
    dns::setHostOverride("gateway.test", "127.0.0.1");
    dns::setHostOverride("other.test", "127.0.0.1"); // resolves, but the certificate is for gateway.test
    const std::string base = "https://gateway.test:" + std::to_string(port);

    // ---- HTTPS ----
    {
        net::HttpRequest r;
        r.url = base + "/chunked";
        const net::HttpResponse resp = net::httpRequest(r);
        CHECK(resp.ok);
        CHECK_EQ(resp.status, 200);
        CHECK(resp.body.find("chunked world") != std::string::npos);
        CHECK(resp.body.size() > 40000);
        if (!resp.ok) fprintf(stderr, "  chunked: %s\n", resp.error.c_str());
    }
    {
        net::HttpRequest r;
        r.method = "POST";
        r.url = base + "/echo";
        r.headers = {{"Authorization", "tok-123"}, {"Content-Type", "application/json"}};
        r.body = "{\"content\":\"hello wii u\"}";
        const net::HttpResponse resp = net::httpRequest(r);
        CHECK(resp.ok && resp.status == 200);
        CHECK_STR(resp.body, r.body);
        CHECK_STR(resp.header("x-method"), "POST");
        CHECK_STR(resp.header("x-auth"), "tok-123");
    }
    {
        net::HttpRequest r;
        r.url = base + "/limited";
        const net::HttpResponse resp = net::httpRequest(r);
        CHECK(resp.ok && resp.status == 429);
        CHECK_STR(resp.header("retry-after"), "3");
    }
    {
        net::HttpRequest r;
        r.url = base + "/redirect";
        const net::HttpResponse resp = net::httpRequest(r);
        CHECK(resp.ok && resp.status == 200);
    }
    {   // wrong host name on the certificate: must be refused
        net::HttpRequest r;
        r.url = "https://other.test:" + std::to_string(port) + "/echo";
        const net::HttpResponse resp = net::httpRequest(r);
        CHECK(!resp.ok);
        CHECK(resp.error.find("certificate") != std::string::npos);
    }

    // ---- REST API: sign in (with two-factor), read, send (rate limited once) ----
    {
        discord::Api api;
        api.setBase(base + "/api/v10");
        discord::LoginResult bad = api.login("a@b.c", "bad");
        CHECK(!bad.ok && bad.error == "Login or password is invalid.");
        discord::LoginResult mfa = api.login("mfa@x", "pw");
        CHECK(mfa.mfaRequired && mfa.ticket == "T1" && mfa.totp);
        CHECK(!api.mfaTotp("T1", "000000").ok);
        discord::LoginResult done = api.mfaTotp("T1", "123456");
        CHECK(done.ok && done.token == "user-token-abc-0123456789");
        CHECK(api.login("a@b.c", "good").ok);

        std::vector<discord::Message> msgs;
        std::string err;
        CHECK(!api.fetchMessages("9", 50, "", msgs, err)); // not signed in yet: 401
        CHECK(err.find("Unauthorized") != std::string::npos);
        api.setToken(done.token);
        CHECK(api.fetchMessages("9", 50, "", msgs, err));
        CHECK(msgs.size() == 2 && msgs[0].id == "1001" && msgs[1].text == "second"); // reversed to oldest first
        CHECK(!api.fetchMessages("403", 50, "", msgs, err) && err == "Missing Access");

        discord::Message created;
        err.clear();
        const int64_t t0 = nettime::nowMs();
        CHECK(api.sendMessage("9", "hello from the wii u", "", &created, err)); // 429, waits 0.2 s, retries
        CHECK(nettime::nowMs() - t0 >= 200);
        CHECK(created.id == "2000" && created.text == "hello from the wii u");
        if (!err.empty()) fprintf(stderr, "  send: %s\n", err.c_str());
    }

    // ---- Gateway over WebSocket over TLS ----
    {
        net::WsClient ws;
        int readyGuilds = -1;
        std::string tokenSeen;
        int closedCode = -1;
        bool closedFinal = false;
        int reconnects = 0;
        discord::GatewayCallbacks cb;
        cb.on_dispatch = [&](const std::string& ev, djson::View d) {
            if (ev != "READY") return;
            const djson::View g = d["guilds"];
            readyGuilds = g.isArray() ? (int)g.size() : -2;
            if (d["token_seen"].isString()) tokenSeen = d.str("token_seen", djson::kMaxToken);
        };
        cb.on_closed = [&](int code, bool willReconnect) {
            closedCode = code;
            closedFinal = !willReconnect;
            if (willReconnect) reconnects++;
        };
        cb.on_log = [](const std::string& s) { fprintf(stderr, "  [gateway] %s\n", s.c_str()); };
        discord::Gateway gw(ws, cb);
        discord::GatewayConfig cfg;
        cfg.token = "tok-xyz";
        cfg.url = "wss://gateway.test:" + std::to_string(port) + "/?v=10&encoding=json&compress=zlib-stream";
        gw.connect(cfg);

        auto pump = [&](int ms, const std::function<bool()>& until) {
            const int64_t end = nettime::nowMs() + ms;
            while (nettime::nowMs() < end && !until()) {
                gw.tick((uint64_t)nettime::nowMs());
                nettime::sleepMs(5);
            }
        };
        pump(15000, [&] { return readyGuilds != -1; });
        CHECK_EQ(readyGuilds, 1500);          // a ~150 KB READY, inflated across many TLS records
        CHECK_STR(tokenSeen, "tok-xyz");
        CHECK(gw.state() == discord::GatewayState::Ready);

        pump(1600, [] { return false; });     // four heartbeat intervals: each must be ACKed
        CHECK(gw.state() == discord::GatewayState::Ready);
        CHECK_EQ(reconnects, 0);

        gw.send_json("{\"op\":99}");          // the server closes with 4004 (authentication failed): fatal
        pump(5000, [&] { return gw.state() == discord::GatewayState::Closed; });
        CHECK(gw.state() == discord::GatewayState::Closed);
        CHECK_EQ(closedCode, 4004);
        CHECK(closedFinal);
    }
    return check::finish("test_tls_ws");
}
