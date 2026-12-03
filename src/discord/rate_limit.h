// Discord REST rate limits, enforced on the client so Discord never has to enforce them on us (repeated 429s and a burst of
// rejected requests are what gets accounts and IPs flagged).
//
// It plugs into the existing HTTPS layer as a net::HttpGate on the REST session (discord::Api sets it up):
//   * afterResponse() reads X-RateLimit-Bucket / -Limit / -Remaining / -Reset-After / -Global / -Scope and Retry-After
//     (and the JSON body of a 429: retry_after, global) from every answer;
//   * beforeRequest() puts the caller in a per-route FIFO queue and releases it only when its bucket still has budget:
//     a bucket that is down to 0 remaining is waited out until it resets (plus a small cushion), a global limit holds
//     everybody, and an HTTP 429 blocks the bucket (or everything, for a global one) for exactly Retry-After plus a growing
//     penalty for repeated 429s. Nothing is ever sent into a known block.
//   * a route Discord has not told us about yet is sent one request at a time until its first answer shows the bucket.
//   * a budget of rejected requests (401 / 403 / 429) per 10 minutes keeps a misbehaving loop far below the point where
//     Discord's edge bans the IP.
// A wait longer than maxWaitMs is refused instead (the caller reports "try again in N s") so a UI job never hangs.
//
// Thread-safe: one mutex guards the state, nobody sleeps while holding it, and the queue keeps callers in arrival order.
// The clock and the sleep are injectable so the logic is tested without waiting.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>

#include "../net/http.h"

namespace discord {

// ---- pure helpers (host-tested) --------------------------------------------------------------------------------------

struct RateLimitInfo {
    std::string bucket;          // X-RateLimit-Bucket ("" = none sent)
    int limit = -1;              // X-RateLimit-Limit
    int remaining = -1;          // X-RateLimit-Remaining
    double resetAfter = -1;      // X-RateLimit-Reset-After, seconds
    double retryAfter = -1;      // Retry-After (header) or retry_after (429 body), seconds
    bool global = false;         // X-RateLimit-Global / scope "global" / "global": true in the body
    std::string scope;           // X-RateLimit-Scope: user | global | shared
    bool hasBucketInfo() const { return !bucket.empty() && remaining >= 0 && resetAfter >= 0; }
};
// Reads the headers (names lower-cased, as HttpResponse has them); `body` is only looked at for a 429.
RateLimitInfo parseRateLimitInfo(const net::Headers& headers, int status, const std::string& body);

struct RouteInfo {
    std::string key;     // "GET /channels/123/messages": method + path with ids replaced, except the "major" one
    std::string major;   // the channel / guild / webhook id the limits are scoped to ("" = none)
};
// "/api/v10/channels/123/messages/456?limit=5" -> key "DELETE /channels/123/messages/:id" (major "123").
RouteInfo routeOf(const std::string& method, const std::string& pathWithQuery);

// ---- the limiter -----------------------------------------------------------------------------------------------------

class RateLimiter : public net::HttpGate {
public:
    struct Clock {
        std::function<int64_t()> nowMs;    // monotonic
        std::function<void(int)> sleepMs;
    };
    struct Config {
        int64_t maxWaitMs = 10000;         // longer than this and the request is refused, not delayed
        int64_t cushionMs = 60;            // extra after a reset, for clock skew and the network
        int pollMs = 20;                   // how often a queued caller re-checks
        int invalidBudget = 250;           // rejected (401 / 403 / 429) requests allowed per window
        int64_t invalidWindowMs = 10 * 60 * 1000;
    };

    RateLimiter();                                         // real clock (nettime), default config
    RateLimiter(const Clock& clock, const Config& cfg);

    bool beforeRequest(const net::HttpRequest& req, const std::string& path, std::string& error) override;
    void afterResponse(const net::HttpRequest& req, const std::string& path, const net::HttpResponse& resp) override;

    // For tests and the log.
    struct BucketView { int limit = 0, remaining = 0, inflight = 0; int64_t resetInMs = 0; bool known = false; };
    BucketView bucketFor(const std::string& method, const std::string& path);
    int64_t globalBlockMs();            // how long everything is blocked from now (0 = not)
    int invalidCount();                 // rejected requests in the current window
    size_t queued();                    // callers waiting right now

private:
    struct Bucket {
        int limit = 0;                  // 0 = not learned yet
        int remaining = 1;
        int64_t resetAt = 0;
        int64_t windowMs = 1000;
        int64_t blockedUntil = 0;       // an HTTP 429 on this bucket
        int strikes = 0;                // consecutive 429s
        bool unlimited = false;         // Discord sent no bucket for this route
    };
    struct Route {
        std::string bucketKey;          // "" until the first answer names the bucket
        std::deque<uint64_t> queue;     // waiting callers, in arrival order
        int inflight = 0;               // sent, not answered
    };

    Bucket& bucketOf(const Route& r, const std::string& routeKey);                 // mu_ held
    int inflightOn(const std::string& bucketKey);                                  // mu_ held
    int64_t delayFor(Route& r, const std::string& routeKey, int64_t now);          // mu_ held; 0 = may go
    void noteInvalid(int64_t now);                                                 // mu_ held
    int64_t invalidDelay(int64_t now);                                             // mu_ held

    Clock clock_;
    Config cfg_;
    std::mutex mu_;
    std::map<std::string, Route> routes_;       // by route key
    std::map<std::string, Bucket> buckets_;     // by bucket key ("hash:major", or "r:<route>" before the hash is known)
    int64_t globalUntil_ = 0;
    uint64_t nextTicket_ = 1;
    std::deque<int64_t> invalid_;               // times of recent rejected requests
    size_t waiting_ = 0;
};

// The process-wide limiter every discord::Api shares (limits belong to the account, not to one object).
RateLimiter& rateLimiter();

} // namespace discord
