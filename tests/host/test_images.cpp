// Keep-alive sessions, the picture decoder, and the picture cache, over real TLS against tls_ws_server.py.
// Usage: test_images <workdir with ca.pem, port and (when PIL exists) jpeg_ok>
#include "check.h"
#include "app/image_cache.h"
#include "net/dns_client.h"
#include "net/http.h"
#include "net/net_time.h"
#include "net/tls_conn.h"
#include "util/image_decode.h"

#include "tjson.h"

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

static int hitsOf(const std::string& base, const std::string& path, int* conns = nullptr) {
    net::HttpRequest r;
    r.url = base + "/stats";
    const net::HttpResponse resp = net::httpRequest(r);
    int hits = -1;
    const djson::Json j = tj(resp.body);
    if (j.is_object()) {
        const djson::View v(j);
        hits = v["hits"].integer(path.c_str(), 0);
        if (conns) *conns = v.integer("conns");
    }
    return hits;
}

static bool waitFor(const std::function<bool()>& c, int ms = 15000) {
    const int64_t end = nettime::nowMs() + ms;
    while (nettime::nowMs() < end) {
        if (c()) return true;
        nettime::sleepMs(5);
    }
    return c();
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) return 2;
    const std::string work = argv[1];
    const int port = atoi(slurp(work + "/port").c_str());
    tlsconn::setExtraRootsForTests(slurp(work + "/ca.pem"));
    dns::setHostOverride("gateway.test", "127.0.0.1");
    dns::setHostOverride("alt.test", "127.0.0.1");       // a second name for the same server (its certificate lists both)
    const std::string base = "https://gateway.test:" + std::to_string(port);
    const bool haveJpeg = !slurp(work + "/jpeg_ok").empty();

    // ---- one connection for many requests ----
    {
        int connsBefore = 0;
        hitsOf(base, "/cdn/ok.png", &connsBefore);
        net::HttpSession session;
        for (int i = 0; i < 8; i++) {
            net::HttpRequest r;
            r.url = base + "/cdn/ok.png?n=" + std::to_string(i);
            const net::HttpResponse resp = session.request(r);
            CHECK(resp.ok && resp.status == 200 && resp.body.size() > 100);
        }
        CHECK_EQ(session.connectionsOpened(), 1);
        int connsAfter = 0;
        hitsOf(base, "/cdn/ok.png", &connsAfter);
        CHECK_EQ(connsAfter - connsBefore - 1, 1); // 8 requests, one connection (plus the one /stats call itself)
        // a different host:port means a new connection; a 404 keeps the connection usable
        net::HttpRequest nf;
        nf.url = base + "/cdn/missing.png";
        CHECK(session.request(nf).status == 404);
        net::HttpRequest again;
        again.url = base + "/cdn/ok.png";
        CHECK(session.request(again).ok);
        CHECK_EQ(session.connectionsOpened(), 1);
        // POST goes over the same connection too
        net::HttpRequest post;
        post.method = "POST";
        post.url = base + "/echo";
        post.body = "ping";
        const net::HttpResponse pr = session.request(post);
        CHECK(pr.ok && pr.body == "ping");
        CHECK_EQ(session.connectionsOpened(), 1);
        // the server hangs up on an idle connection: the next GET notices and recovers on a fresh one
        session.close();
        CHECK(session.request(again).ok);
        CHECK_EQ(session.connectionsOpened(), 2);
    }

    // ---- one connection per host: alternating between two hosts must not reconnect every time ----
    {
        net::HttpSession session;
        const std::string alt = "https://alt.test:" + base.substr(base.rfind(':') + 1);
        for (int i = 0; i < 8; i++) {
            net::HttpRequest r;
            r.url = (i % 2 ? alt : base) + "/cdn/ok.png?alt=" + std::to_string(i);
            CHECK(session.request(r).ok);
        }
        CHECK_EQ(session.connectionsOpened(), 2);            // one each, reused for the other six requests
    }

    // ---- the decoder ----
    {
        const std::string png = net::httpRequest([&] { net::HttpRequest r; r.url = base + "/cdn/ok.png"; return r; }()).body;
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        std::string err;
        CHECK(util::decodeImage((const uint8_t*)png.data(), png.size(), 1024, px, w, h, err));
        CHECK(w == 64 && h == 48 && px.size() == 64 * 48 * 4);
        CHECK(px[3] == 255 && px[0] == 200);                 // the first pixel: red 200, alpha 255
        const size_t last = ((size_t)47 * 64 + 63) * 4;
        CHECK(px[last + 1] == 255);                          // the gradient reaches full green at the right edge
        CHECK(!util::decodeImage((const uint8_t*)"garbage garbage garbage", 23, 1024, px, w, h, err) && !err.empty());
        CHECK(!util::decodeImage(nullptr, 0, 1024, px, w, h, err));
        const std::string big = net::httpRequest([&] { net::HttpRequest r; r.url = base + "/cdn/huge.png"; return r; }()).body;
        CHECK(big.size() > 1000);
        CHECK(util::decodeImage((const uint8_t*)big.data(), big.size(), 1024, px, w, h, err)); // 3000x2000 -> shrunk
        CHECK(w <= 1024 && h <= 1024 && w >= 700 && px.size() == (size_t)w * h * 4);
        // a PNG claiming absurd dimensions is refused before anything is allocated
        std::string lie = png;
        lie[16] = 0x00; lie[17] = 0x01; lie[18] = 0x00; lie[19] = 0x00;   // width 65536
        CHECK(!util::decodeImage((const uint8_t*)lie.data(), lie.size(), 1024, px, w, h, err));
    }

    // ---- the cache ----
    {
        std::vector<std::pair<int, int>> uploads;
        std::vector<uint64_t> released;
        uint64_t next = 100;
        app::ImageCache::Config cfg;
        cfg.maxTextures = 3;
        cfg.retryAfterMs = 300;
        app::ImageCache cache(cfg);
        cache.upload = [&](const uint8_t*, int w, int h) { uploads.emplace_back(w, h); return next++; };
        cache.release = [&](uint64_t hnd) { released.push_back(hnd); };
        cache.start();

        const std::string ok = base + "/cdn/ok.png";
        CHECK_EQ(cache.get(ok), (uint64_t)0);              // not there yet, and now queued
        CHECK(waitFor([&] { cache.pump(); return cache.textureCount() == 1; }));
        const uint64_t handle = cache.get(ok);
        CHECK(handle >= 100);
        CHECK(uploads.size() == 1 && uploads[0].first == 64 && uploads[0].second == 48);
        CHECK_EQ(cache.get(ok), handle);                   // the same texture again
        CHECK_EQ(hitsOf(base, "/cdn/ok.png") >= 1, 1);

        // dedupe: asking many times downloads once
        const int before = cache.downloadsStarted();
        for (int i = 0; i < 20; i++) cache.get(base + "/cdn/ok.png?x=1");
        CHECK(waitFor([&] { cache.pump(); return cache.get(base + "/cdn/ok.png?x=1") != 0; }));
        CHECK_EQ(cache.downloadsStarted() - before, 1);

        // failures: garbage, 404, unreachable host. Shown as failed, and retried only after a while
        const std::string bad = base + "/cdn/bad.png", missing = base + "/cdn/missing.png";
        cache.get(bad);
        cache.get(missing);
        CHECK(waitFor([&] { cache.pump(); return cache.failed(bad) && cache.failed(missing); }));
        CHECK_EQ(cache.get(bad), (uint64_t)0);
        const int dl = cache.downloadsStarted();
        nettime::sleepMs(50);
        cache.get(bad);                                    // too soon: no new download
        CHECK_EQ(cache.downloadsStarted(), dl);
        nettime::sleepMs(350);
        cache.get(bad);                                    // after the retry delay it tries again
        CHECK(waitFor([&] { cache.pump(); return cache.downloadsStarted() > dl; }));

        // the shrunk big one
        const std::string huge = base + "/cdn/huge.png";
        cache.get(huge);
        CHECK(waitFor([&] { cache.pump(); return cache.get(huge) != 0; }));
        CHECK(uploads.back().first <= 1024 && uploads.back().second <= 1024);

        if (haveJpeg) {
            const std::string jpg = base + "/cdn/photo.jpg";
            cache.get(jpg);
            CHECK(waitFor([&] { cache.pump(); return cache.get(jpg) != 0; }));
            CHECK(uploads.back().first == 300 && uploads.back().second == 200);
        }

        // eviction: with room for 3 textures, the oldest unused go back to the GPU
        for (int i = 0; i < 6; i++) {
            const std::string u = base + "/cdn/ok.png?e=" + std::to_string(i);
            cache.get(u);
            waitFor([&] { cache.pump(); return cache.get(u) != 0; });
            for (int k = 0; k < 4; k++) cache.pump();      // frames pass
        }
        for (int k = 0; k < 4; k++) cache.pump();
        CHECK(cache.textureCount() <= 3);
        CHECK(!released.empty());
        const size_t beforeStop = released.size();
        const size_t held = cache.textureCount();
        cache.stop();
        CHECK_EQ(released.size() - beforeStop, held);      // stopping hands every remaining texture back
    }
    // ---- the start delay: nothing is downloaded until it has passed ----
    {
        app::ImageCache::Config cfg;
        cfg.startDelayMs = 500;
        app::ImageCache cache(cfg);
        cache.upload = [](const uint8_t*, int, int) { return (uint64_t)7; };
        cache.release = [](uint64_t) {};
        cache.start();
        const std::string ok = base + "/cdn/ok.png?delay=1";
        cache.get(ok);
        nettime::sleepMs(200);
        CHECK_EQ(cache.downloadsStarted(), 0);               // still holding back
        CHECK(waitFor([&] { cache.pump(); return cache.get(ok) != 0; }));
        CHECK_EQ(cache.downloadsStarted(), 1);               // then it went ahead
        cache.stop();
    }
    return check::finish("test_images");
}
