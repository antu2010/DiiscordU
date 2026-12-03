// Host test for discord/rate_limit: header parsing, route / bucket keys, proactive waiting, 429 backoff (bucket and global),
// the queue under real threads, the invalid-request budget, and the HttpGate hook on a session.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "check.h"
#include "discord/rate_limit.h"
#include "net/net_time.h"

using namespace discord;

// A clock that only moves when somebody sleeps: the limiter's waits are checked exactly, without waiting.
struct FakeClock {
    std::atomic<int64_t> t{1000};
    RateLimiter::Clock clock() {
        return {[this] { return t.load(); }, [this](int ms) { t += ms; }};
    }
};

static net::HttpRequest req(const char* method, const std::string& url = "https://x/api/v10/x") {
    net::HttpRequest r;
    r.method = method;
    r.url = url;
    return r;
}
static net::HttpResponse answer(int status, net::Headers h, const std::string& body = "") {
    net::HttpResponse r;
    r.ok = true;
    r.status = status;
    r.headers = std::move(h);
    r.body = body;
    return r;
}
static net::Headers rl(const char* bucket, int limit, int remaining, const char* resetAfter) {
    return {{"x-ratelimit-bucket", bucket}, {"x-ratelimit-limit", std::to_string(limit)}, {"x-ratelimit-remaining", std::to_string(remaining)},
            {"x-ratelimit-reset-after", resetAfter}};
}

// send one request through the limiter, return how long it waited (or -1 when refused)
static int64_t go(RateLimiter& rl_, FakeClock& fc, const char* method, const std::string& path, const net::HttpResponse& resp, std::string* err = nullptr) {
    const int64_t t0 = fc.t;
    net::HttpRequest r = req(method);
    std::string e;
    if (!rl_.beforeRequest(r, path, e)) { if (err) *err = e; return -1; }
    const int64_t waited = fc.t - t0;
    rl_.afterResponse(r, path, resp);
    return waited;
}

int main() {
    // ---- headers ----
    {
        const RateLimitInfo i = parseRateLimitInfo({{"X-RateLimit-Bucket", "abcd1234"}, {"X-RateLimit-Limit", "5"}, {"X-RateLimit-Remaining", "0"},
                                                    {"X-RateLimit-Reset-After", "1.250"}, {"Retry-After", "2"}, {"X-RateLimit-Scope", "user"}}, 200, "");
        CHECK_STR(i.bucket, "abcd1234");
        CHECK(i.limit == 5 && i.remaining == 0);
        CHECK_NEAR(i.resetAfter, 1.25, 1e-9);
        CHECK_NEAR(i.retryAfter, 2, 1e-9);
        CHECK(!i.global && i.scope == "user" && i.hasBucketInfo());
        // garbage is ignored, never turned into 0 or a huge wait
        const RateLimitInfo g = parseRateLimitInfo({{"x-ratelimit-remaining", "-5"}, {"x-ratelimit-reset-after", "abc"}, {"retry-after", "1e9"},
                                                    {"x-ratelimit-limit", "99999999999999999999"}, {"x-ratelimit-bucket", "bad bucket!"}}, 200, "");
        CHECK(g.remaining == -1 && g.resetAfter < 0 && g.retryAfter < 0 && g.limit == -1 && g.bucket.empty() && !g.hasBucketInfo());
        // a 429: the body is more precise than the header, and says whether it is global
        const RateLimitInfo r = parseRateLimitInfo({{"retry-after", "2"}}, 429, R"({"message":"You are being rate limited.","retry_after":1.337,"global":true})");
        CHECK_NEAR(r.retryAfter, 1.337, 1e-9);
        CHECK(r.global);
        CHECK(parseRateLimitInfo({{"x-ratelimit-global", "true"}, {"retry-after", "3"}}, 429, "<html>").global);
        CHECK(parseRateLimitInfo({{"x-ratelimit-scope", "global"}}, 429, "").global);
        CHECK_NEAR(parseRateLimitInfo({{"retry-after", "3"}}, 429, "not json").retryAfter, 3, 1e-9);
        CHECK(parseRateLimitInfo({}, 429, R"({"retry_after":-4})").retryAfter < 0);
    }
    // ---- routes: ids replaced, the channel / guild id kept (limits are per major parameter) ----
    {
        CHECK_STR(routeOf("GET", "/api/v10/channels/123/messages?limit=50&before=9").key, "GET /channels/123/messages");
        CHECK_STR(routeOf("GET", "/api/v10/channels/123/messages?limit=50").major, "123");
        CHECK_STR(routeOf("DELETE", "/api/v10/channels/123/messages/456").key, "DELETE /channels/123/messages/:id");
        CHECK_STR(routeOf("PUT", "/api/v10/channels/1/messages/2/reactions/%F0%9F%91%8D/@me").key, "PUT /channels/1/messages/:id/reactions/:emoji/@me");
        CHECK_STR(routeOf("GET", "/channels/5/messages").key, "GET /channels/5/messages");
        CHECK_STR(routeOf("POST", "/api/v10/auth/login").key, "POST /auth/login");
        CHECK_STR(routeOf("GET", "/api/v10/guilds/77/channels").major, "77");
        CHECK(routeOf("GET", "/api/v10/channels/1/messages").key != routeOf("GET", "/api/v10/channels/2/messages").key);
        CHECK(routeOf("GET", "/api/v10/channels/1/messages").key != routeOf("POST", "/api/v10/channels/1/messages").key);
        CHECK(routeOf("GET", "/api/v10/users/@me").major.empty());
    }
    // ---- proactive: a bucket at 0 remaining is waited out; before that nothing waits ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        const std::string p = "/api/v10/channels/100/messages";
        CHECK_EQ(go(rlim, fc, "POST", p, answer(200, rl("b1", 5, 4, "5.0"))), 0);               // first ever: goes at once
        CHECK(rlim.bucketFor("POST", p).known);
        for (int left = 3; left >= 0; left--) CHECK_EQ(go(rlim, fc, "POST", p, answer(200, rl("b1", 5, left, "5.0"))), 0);   // 3,2,1,0 remaining
        // the next one would hit 0: it is held until the window resets (about 5 s from the first answers), plus the cushion
        const int64_t w = go(rlim, fc, "POST", p, answer(200, rl("b1", 5, 4, "5.0")));
        CHECK(w >= 4900 && w <= 5200);
        CHECK_EQ(go(rlim, fc, "POST", p, answer(200, rl("b1", 5, 3, "5.0"))), 0);   // and the new window flows again
        // another channel is another bucket: not held
        CHECK_EQ(go(rlim, fc, "POST", "/api/v10/channels/200/messages", answer(200, rl("b1", 5, 0, "5.0"))), 0);
        CHECK(go(rlim, fc, "POST", "/api/v10/channels/200/messages", answer(200, rl("b1", 5, 4, "5.0"))) > 4000);
        CHECK_EQ(go(rlim, fc, "POST", p, answer(200, rl("b1", 5, 2, "5.0"))), 0);   // channel 100's bucket was not affected by channel 200
    }
    // ---- a refused wait: longer than maxWait is reported, not slept ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        const std::string p = "/api/v10/channels/1/messages";
        go(rlim, fc, "GET", p, answer(200, rl("b2", 1, 0, "60.0")));
        std::string err;
        const int64_t t0 = fc.t;
        CHECK_EQ(go(rlim, fc, "GET", p, answer(200, {}), &err), -1);
        CHECK(err.find("try again in") != std::string::npos);
        CHECK(fc.t - t0 < 200);   // it did not sleep a minute
        CHECK_EQ(rlim.queued(), (size_t)0);
    }
    // ---- 429: exactly Retry-After (+ a penalty), never earlier; repeated 429s back off further ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        const std::string p = "/api/v10/channels/9/messages";
        CHECK_EQ(go(rlim, fc, "POST", p, answer(429, rl("b3", 5, 0, "2.0"), R"({"retry_after":2.0,"global":false})")), 0);
        const int64_t w1 = go(rlim, fc, "POST", p, answer(200, rl("b3", 5, 4, "5.0")));
        CHECK(w1 >= 2000);
        CHECK(w1 <= 2000 + 250 + 200);          // Retry-After + first-strike penalty (250 ms)
        // two 429s in a row: a longer penalty the second time
        go(rlim, fc, "POST", p, answer(429, rl("b3", 5, 0, "1.0"), R"({"retry_after":1.0})"));
        const int64_t w2 = go(rlim, fc, "POST", p, answer(429, rl("b3", 5, 0, "1.0"), R"({"retry_after":1.0})"));
        CHECK(w2 >= 1000);
        const int64_t w3 = go(rlim, fc, "POST", p, answer(200, rl("b3", 5, 4, "5.0")));
        CHECK(w3 >= 1000 + 500);                 // retry_after + the second-strike penalty
        // a long 429 is refused up front (the caller reports "try again in 40 s"), and nothing was sent into the block
        go(rlim, fc, "POST", p, answer(429, rl("b3", 5, 0, "40.0"), R"({"retry_after":40.0})"));
        std::string err;
        CHECK_EQ(go(rlim, fc, "POST", p, answer(200, {}), &err), -1);
        CHECK(err.find("Rate limited") != std::string::npos);
    }
    // ---- global 429: every route waits ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        go(rlim, fc, "GET", "/api/v10/users/@me", answer(200, {}));
        go(rlim, fc, "GET", "/api/v10/channels/1/messages", answer(200, rl("g1", 5, 4, "5.0")));
        go(rlim, fc, "GET", "/api/v10/channels/1/messages", answer(429, {{"x-ratelimit-global", "true"}, {"retry-after", "3"}}, R"({"retry_after":3,"global":true})"));
        CHECK(rlim.globalBlockMs() >= 3000);
        const int64_t w = go(rlim, fc, "GET", "/api/v10/users/@me", answer(200, {}));   // a different route, still held
        CHECK(w >= 3000);
        CHECK_EQ(rlim.globalBlockMs(), (int64_t)0);
    }
    // ---- a route without rate-limit headers is not throttled; a network failure releases its slot ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        for (int i = 0; i < 20; i++) CHECK_EQ(go(rlim, fc, "GET", "/api/v10/users/@me", answer(200, {})), 0);
        net::HttpResponse fail;
        fail.ok = false;
        CHECK_EQ(go(rlim, fc, "GET", "/api/v10/channels/3/messages", fail), 0);
        CHECK_EQ(go(rlim, fc, "GET", "/api/v10/channels/3/messages", fail), 0);   // not stuck "in flight"
    }
    // ---- the invalid-request budget: a loop of 401s stops before Discord's edge would ban the IP ----
    {
        FakeClock fc;
        RateLimiter::Config cfg;
        cfg.invalidBudget = 10;
        RateLimiter rlim(fc.clock(), cfg);
        for (int i = 0; i < 10; i++) go(rlim, fc, "GET", "/api/v10/users/@me", answer(401, {}));
        CHECK_EQ(rlim.invalidCount(), 10);
        std::string err;
        CHECK_EQ(go(rlim, fc, "GET", "/api/v10/users/@me", answer(200, {}), &err), -1);
        CHECK(err.find("rejected") != std::string::npos);
        fc.t += 11 * 60 * 1000;   // the window passes
        CHECK_EQ(go(rlim, fc, "GET", "/api/v10/users/@me", answer(200, {})), 0);
        CHECK_EQ(rlim.invalidCount(), 0);
    }
    // ---- cancellation leaves the queue ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        const std::string p = "/api/v10/channels/4/messages";
        go(rlim, fc, "GET", p, answer(200, rl("c1", 1, 0, "8.0")));
        net::HttpRequest r = req("GET");
        int calls = 0;
        r.cancelled = [&] { return ++calls > 3; };
        std::string err;
        CHECK(!rlim.beforeRequest(r, p, err) && err == "cancelled");
        CHECK_EQ(rlim.queued(), (size_t)0);
    }
    // ---- real threads, real clock: nobody exceeds the bucket, everybody gets through, in order of arrival per route ----
    {
        RateLimiter rlim;   // nettime clock
        const std::string p = "/api/v10/channels/55/messages";
        std::atomic<int> sentInWindow{0}, maxSeen{0}, done{0};
        int64_t windowStart = 0;
        std::mutex wm;
        auto worker = [&](int) {
            net::HttpRequest r = req("POST");
            std::string e;
            if (!rlim.beforeRequest(r, p, e)) return;
            int seen;
            {   // a fake "server": 3 requests per 400 ms window, as the headers announce
                std::lock_guard<std::mutex> l(wm);
                const int64_t now = nettime::nowMs();
                if (windowStart == 0 || now - windowStart >= 400) { windowStart = now; sentInWindow = 0; }
                seen = ++sentInWindow;
                if (seen > maxSeen) maxSeen = seen;
            }
            const int remaining = seen >= 3 ? 0 : 3 - seen;
            int64_t left;
            { std::lock_guard<std::mutex> l(wm); left = std::max<int64_t>(0, windowStart + 400 - nettime::nowMs()); }
            char ra[32];
            snprintf(ra, sizeof ra, "%.3f", left / 1000.0);
            rlim.afterResponse(r, p, answer(200, rl("t1", 3, remaining, ra)));
            done++;
        };
        std::vector<std::thread> ts;
        for (int i = 0; i < 8; i++) ts.emplace_back(worker, i);
        for (auto& t : ts) t.join();
        CHECK_EQ(done.load(), 8);
        CHECK(maxSeen.load() <= 3);   // never more than the bucket allows in one window
        CHECK_EQ(rlim.queued(), (size_t)0);
    }
    // ---- as an HttpGate on a session: refused requests never reach the network ----
    {
        FakeClock fc;
        RateLimiter rlim(fc.clock(), RateLimiter::Config());
        net::HttpSession session;
        session.setGate(&rlim);
        net::HttpRequest r;
        r.url = "https://127.0.0.1:1/api/v10/channels/1/messages";
        r.timeoutSeconds = 1;
        std::string e;
        go(rlim, fc, "GET", "/api/v10/channels/1/messages", answer(429, {}, R"({"retry_after":50,"global":false})"));
        const net::HttpResponse resp = session.request(r);
        CHECK(!resp.ok && resp.error.find("Rate limited") != std::string::npos);   // refused by the gate: no connection attempt was made
    }
    return check::finish("test_rate_limit");
}
