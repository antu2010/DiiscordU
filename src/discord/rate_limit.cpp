#include "rate_limit.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "../net/net_time.h"
#include "../util/json_safe.h"
#include "../util/log.h"

namespace discord {

namespace {

constexpr size_t kPruneAbove = 512;   // routes / buckets kept before idle ones are dropped

std::string lowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// A plain decimal number, nothing else ("12", "0.25", "1e3" is refused). No atof: garbage must not turn into 0.
bool parseNumber(const std::string& text, double lo, double hi, double& out) {
    if (text.empty() || text.size() > 24) return false;
    size_t digits = 0, dots = 0;
    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i];
        if (c >= '0' && c <= '9') digits++;
        else if (c == '.' && ++dots == 1) continue;
        else return false;
    }
    if (digits == 0) return false;
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(v) || v < lo || v > hi) return false;
    out = v;
    return true;
}

bool allDigits(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) if (c < '0' || c > '9') return false;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------------- pure helpers

RateLimitInfo parseRateLimitInfo(const net::Headers& headers, int status, const std::string& body) {
    RateLimitInfo info;
    for (const auto& h : headers) {
        const std::string name = lowerAscii(h.first);
        const std::string& v = h.second;
        double n = 0;
        if (name == "x-ratelimit-bucket") {
            // An opaque hash (hex today, but not promised to stay that way). It is only a map key: keep it short and plain.
            if (v.size() <= 64 && v.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-_") == std::string::npos) info.bucket = v;
        } else if (name == "x-ratelimit-limit") {
            if (parseNumber(v, 0, 100000, n)) info.limit = (int)n;
        } else if (name == "x-ratelimit-remaining") {
            if (parseNumber(v, 0, 100000, n)) info.remaining = (int)n;
        } else if (name == "x-ratelimit-reset-after") {
            if (parseNumber(v, 0, 86400, n)) info.resetAfter = n;
        } else if (name == "retry-after") {
            if (parseNumber(v, 0, 86400, n)) info.retryAfter = n;
        } else if (name == "x-ratelimit-global") {
            if (lowerAscii(v) == "true") info.global = true;
        } else if (name == "x-ratelimit-scope") {
            const std::string s = lowerAscii(v);
            if (s == "user" || s == "global" || s == "shared") info.scope = s;
        }
    }
    if (info.scope == "global") info.global = true;
    if (status == 429 && !body.empty()) {
        djson::Json j;
        if (djson::parse(body, j, 64 * 1024)) {
            const djson::View v(j);
            if (v["retry_after"].isNumber()) {
                const double ra = v.number("retry_after", -1);
                if (ra >= 0 && ra <= 86400) info.retryAfter = ra;   // the body is more precise than the header's whole seconds
            }
            if (v["global"].isTrue()) info.global = true;
        }
    }
    return info;
}

RouteInfo routeOf(const std::string& method, const std::string& pathWithQuery) {
    RouteInfo r;
    std::string path = pathWithQuery.substr(0, pathWithQuery.find('?'));
    std::vector<std::string> segs;
    size_t i = 0;
    while (i <= path.size()) {
        const size_t j = path.find('/', i);
        const std::string s = path.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!s.empty()) segs.push_back(s);
        if (j == std::string::npos) break;
        i = j + 1;
    }
    size_t k = 0;
    if (k < segs.size() && segs[k] == "api") k++;
    if (k < segs.size() && segs[k].size() > 1 && segs[k][0] == 'v' && allDigits(segs[k].substr(1))) k++;   // the API version

    std::string key = lowerAscii(method).empty() ? "GET" : method;
    key += " ";
    std::string prev;
    bool majorSeen = false, any = false;
    for (; k < segs.size(); k++) {
        const std::string& s = segs[k];
        std::string out;
        if (allDigits(s)) {
            if (!majorSeen && (prev == "channels" || prev == "guilds")) { out = s; r.major = s; majorSeen = true; }
            else out = ":id";
        } else if (prev == "reactions") {
            out = ":emoji";
        } else {
            out = s.size() > 48 ? ":x" : s;   // a long opaque segment (a token, a hash) is not part of the route
        }
        key += "/" + out;
        prev = s;
        any = true;
    }
    if (!any) key += "/";
    r.key = key;
    return r;
}

// ---------------------------------------------------------------------------------------------------- the limiter

RateLimiter::RateLimiter() : RateLimiter(Clock{[] { return nettime::nowMs(); }, [](int ms) { nettime::sleepMs(ms); }}, Config()) {}

RateLimiter::RateLimiter(const Clock& clock, const Config& cfg) : clock_(clock), cfg_(cfg) {}

RateLimiter::Bucket& RateLimiter::bucketOf(const Route& r, const std::string& routeKey) {
    return buckets_[r.bucketKey.empty() ? "r:" + routeKey : r.bucketKey];
}

int RateLimiter::inflightOn(const std::string& bucketKey) {
    int n = 0;
    for (const auto& kv : routes_) {
        const std::string& bk = kv.second.bucketKey.empty() ? "r:" + kv.first : kv.second.bucketKey;
        if (bk == bucketKey) n += kv.second.inflight;
    }
    return n;
}

int64_t RateLimiter::delayFor(Route& r, const std::string& routeKey, int64_t now) {
    int64_t d = 0;
    if (globalUntil_ > now) d = globalUntil_ - now;
    const std::string bkey = r.bucketKey.empty() ? "r:" + routeKey : r.bucketKey;
    Bucket& b = buckets_[bkey];
    if (b.blockedUntil > now) d = std::max(d, b.blockedUntil - now);
    if (d > 0 || b.unlimited) return d;

    const int inflight = inflightOn(bkey);
    // The window has passed: the budget is back (a bucket not learned yet is worth one request at a time).
    if (b.resetAt != 0 && now >= b.resetAt + cfg_.cushionMs && inflight == 0) b.remaining = b.limit > 0 ? b.limit : 1;
    else if (b.resetAt != 0 && now >= b.resetAt + cfg_.cushionMs) b.remaining = std::max(b.remaining, b.limit > 0 ? b.limit : 1);
    if (b.remaining - inflight > 0) return 0;

    // Out of budget. Wait for the reset; with an answer still pending, wait for it (its headers say where we stand).
    if (b.resetAt > now) return b.resetAt + cfg_.cushionMs - now;
    return cfg_.pollMs;
}

void RateLimiter::noteInvalid(int64_t now) {
    invalid_.push_back(now);
    while (!invalid_.empty() && now - invalid_.front() > cfg_.invalidWindowMs) invalid_.pop_front();
    while (invalid_.size() > (size_t)cfg_.invalidBudget * 2) invalid_.pop_front();
}

int64_t RateLimiter::invalidDelay(int64_t now) {
    while (!invalid_.empty() && now - invalid_.front() > cfg_.invalidWindowMs) invalid_.pop_front();
    if ((int)invalid_.size() < cfg_.invalidBudget) return 0;
    return invalid_.front() + cfg_.invalidWindowMs - now + 1;
}

bool RateLimiter::beforeRequest(const net::HttpRequest& req, const std::string& path, std::string& error) {
    const RouteInfo ri = routeOf(req.method, path);
    uint64_t ticket;
    int64_t start;
    {
        std::lock_guard<std::mutex> l(mu_);
        start = clock_.nowMs();
        ticket = nextTicket_++;
        routes_[ri.key].queue.push_back(ticket);
        waiting_++;
    }
    for (;;) {
        const bool cancelled = req.cancelled && req.cancelled();   // outside the lock: it is the caller's code
        int sleepFor = cfg_.pollMs;
        {
            std::lock_guard<std::mutex> l(mu_);
            const int64_t now = clock_.nowMs();
            Route& r = routes_[ri.key];
            auto leave = [&] {
                const auto it = std::find(r.queue.begin(), r.queue.end(), ticket);
                if (it != r.queue.end()) r.queue.erase(it);
                if (waiting_ > 0) waiting_--;
            };
            if (cancelled) { leave(); error = "cancelled"; return false; }
            if (!r.queue.empty() && r.queue.front() == ticket) {
                const int64_t inv = invalidDelay(now);
                const int64_t rate = delayFor(r, ri.key, now);
                const int64_t d = std::max(inv, rate);
                if (d <= 0) {
                    r.queue.pop_front();
                    r.inflight++;
                    if (waiting_ > 0) waiting_--;
                    return true;
                }
                if (d > cfg_.maxWaitMs) {
                    leave();
                    if (inv >= rate) error = "Too many rejected requests: pausing for " + std::to_string((long long)((d + 999) / 1000)) + " s to keep the account safe";
                    else error = "Rate limited, try again in " + std::to_string((long long)((d + 999) / 1000)) + " s";
                    dcu::logf("ratelimit: refusing %s (would wait %lld ms)", ri.key.c_str(), (long long)d);
                    return false;
                }
                sleepFor = (int)std::min<int64_t>(d, cfg_.pollMs * 5);
                if (sleepFor < 1) sleepFor = 1;
            }
            if (now - start > cfg_.maxWaitMs + 15000) {   // stuck behind others for far too long
                leave();
                error = "Discord requests are queued up: try again in a moment";
                return false;
            }
        }
        clock_.sleepMs(sleepFor);
    }
}

void RateLimiter::afterResponse(const net::HttpRequest& req, const std::string& path, const net::HttpResponse& resp) {
    const RouteInfo ri = routeOf(req.method, path);
    std::lock_guard<std::mutex> l(mu_);
    const int64_t now = clock_.nowMs();
    Route& r = routes_[ri.key];
    if (r.inflight > 0) r.inflight--;
    if (!resp.ok) return;   // nothing arrived: no headers to learn from

    const RateLimitInfo info = parseRateLimitInfo(resp.headers, resp.status, resp.body);

    if (!info.bucket.empty()) {
        const std::string key = info.bucket + ":" + ri.major;
        if (r.bucketKey != key) {
            // The hash is learned: carry over a block recorded under the provisional key.
            const auto old = buckets_.find("r:" + ri.key);
            Bucket carried;
            if (old != buckets_.end()) carried = old->second;
            r.bucketKey = key;
            Bucket& nb = buckets_[key];
            nb.blockedUntil = std::max(nb.blockedUntil, carried.blockedUntil);
        }
    } else if (r.bucketKey.empty() && resp.status != 429) {
        buckets_["r:" + ri.key].unlimited = true;   // Discord does not limit this route (login, typing ...): only 429s matter
    }
    Bucket& b = bucketOf(r, ri.key);

    if (resp.status == 429) {
        double ra = info.retryAfter >= 0 ? info.retryAfter : (info.resetAfter >= 0 ? info.resetAfter : 1.0);
        if (ra < 0.25) ra = 0.25;
        b.strikes++;
        // Repeated 429s on one bucket: back off further each time (0.25 s, 0.5 s, 1 s ... capped at 8 s).
        const int64_t extra = std::min<int64_t>(8000, 250LL << std::min(b.strikes - 1, 5));
        const int64_t until = now + (int64_t)(ra * 1000.0) + extra;
        if (info.global) globalUntil_ = std::max(globalUntil_, until);
        else {
            b.blockedUntil = std::max(b.blockedUntil, until);
            b.remaining = 0;
            b.resetAt = std::max(b.resetAt, until);
        }
        if (info.scope != "shared") noteInvalid(now);   // a shared-resource 429 is not our fault and does not count
        dcu::logf("ratelimit: 429 on %s, holding %s for %lld ms", ri.key.c_str(), info.global ? "everything" : "the bucket", (long long)(until - now));
    } else {
        b.strikes = 0;
        if (resp.status == 401 || resp.status == 403) noteInvalid(now);
        if (info.hasBucketInfo()) {
            b.unlimited = false;
            if (info.limit > 0) b.limit = info.limit;
            const int64_t resetAt = now + (int64_t)(info.resetAfter * 1000.0);
            if (b.resetAt == 0 || now >= b.resetAt || resetAt > b.resetAt + 100) {   // a new window
                b.resetAt = resetAt;
                b.remaining = info.remaining;
                if (b.limit > 0 && info.remaining == b.limit - 1) b.windowMs = std::max<int64_t>(1, (int64_t)(info.resetAfter * 1000.0));
            } else {
                b.remaining = std::min(b.remaining, info.remaining);   // answers can arrive out of order: never trust a higher count
            }
        }
    }

    if (buckets_.size() > kPruneAbove || routes_.size() > kPruneAbove) {   // forget what has been idle for a while
        for (auto it = routes_.begin(); it != routes_.end();) {
            const Bucket* bb = nullptr;
            const auto f = buckets_.find(it->second.bucketKey.empty() ? "r:" + it->first : it->second.bucketKey);
            if (f != buckets_.end()) bb = &f->second;
            const bool idle = it->second.queue.empty() && it->second.inflight == 0 && (!bb || (now > bb->resetAt + 60000 && now > bb->blockedUntil));
            if (idle && &it->second != &r) it = routes_.erase(it); else ++it;
        }
        for (auto it = buckets_.begin(); it != buckets_.end();) {
            bool used = false;
            for (const auto& kv : routes_)
                if ((kv.second.bucketKey.empty() ? "r:" + kv.first : kv.second.bucketKey) == it->first) { used = true; break; }
            if (!used) it = buckets_.erase(it); else ++it;
        }
    }
}

RateLimiter::BucketView RateLimiter::bucketFor(const std::string& method, const std::string& path) {
    std::lock_guard<std::mutex> l(mu_);
    const RouteInfo ri = routeOf(method, path);
    BucketView v;
    const auto rt = routes_.find(ri.key);
    if (rt == routes_.end()) return v;
    const std::string bkey = rt->second.bucketKey.empty() ? "r:" + ri.key : rt->second.bucketKey;
    const auto bt = buckets_.find(bkey);
    if (bt == buckets_.end()) return v;
    const int64_t now = clock_.nowMs();
    v.limit = bt->second.limit;
    v.remaining = bt->second.remaining;
    v.inflight = inflightOn(bkey);
    v.resetInMs = std::max<int64_t>(0, bt->second.resetAt - now);
    v.known = !rt->second.bucketKey.empty();
    return v;
}

int64_t RateLimiter::globalBlockMs() {
    std::lock_guard<std::mutex> l(mu_);
    return std::max<int64_t>(0, globalUntil_ - clock_.nowMs());
}

int RateLimiter::invalidCount() {
    std::lock_guard<std::mutex> l(mu_);
    const int64_t now = clock_.nowMs();
    while (!invalid_.empty() && now - invalid_.front() > cfg_.invalidWindowMs) invalid_.pop_front();
    return (int)invalid_.size();
}

size_t RateLimiter::queued() {
    std::lock_guard<std::mutex> l(mu_);
    return waiting_;
}

RateLimiter& rateLimiter() {
    static RateLimiter limiter;
    return limiter;
}

} // namespace discord
