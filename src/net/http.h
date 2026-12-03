// A small HTTPS client for Discord's REST API and CDN: any method, a body, headers, chunked and Content-Length
// bodies, a few redirects, a size cap, a deadline and cancel. One connection per request ("Connection: close"):
// simple, and robust against half-dead keep-alive sockets on a console.
//
// The parsing and request building are pure and host-tested (tests/host/test_http.cpp).
#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace net {

using Headers = std::vector<std::pair<std::string, std::string>>;

struct HttpRequest {
    std::string method = "GET";
    std::string url;           // https://host[:port]/path?query
    Headers headers;           // sent as given (Host / Content-Length / Connection are added)
    std::string body;
    int timeoutSeconds = 20;   // the whole request, connect included
    size_t maxBytes = 8u * 1024u * 1024u;
    int maxRedirects = 3;
    std::function<bool()> cancelled;
};

struct HttpResponse {
    bool ok = false;           // a complete response arrived (any status)
    int status = 0;
    std::string body;
    std::string error;         // when !ok
    Headers headers;           // names lower-cased
    std::string header(const std::string& lowerName) const;
};

// ---- pure ------------------------------------------------------------------------------------------------------

// "https://host[:port]/path" -> pieces. false for anything else.
bool splitHttpsUrl(const std::string& url, std::string& host, int& port, std::string& path);
// The request text (head + body). `keepAlive` asks the server to keep the connection open for the next request.
std::string buildRequest(const HttpRequest& req, const std::string& host, int port, const std::string& path, bool keepAlive = false);
// What the server has sent so far. true when a complete response is in `raw` (then `out` is filled); false when more
// is needed. A malformed response sets out.error and returns true with out.ok == false. `atEof`: the server has
// closed the connection, so nothing more will come: a body without a length ends here, and a short one is an error.
bool parseResponse(const std::string& raw, HttpResponse& out, bool atEof = false);

// ---- the request -----------------------------------------------------------------------------------------------

// Optional trace of the stages ("DNS", "TLS handshake" ...). Unset = silent.
void setHttpTrace(void (*hook)(const char* message));

HttpResponse httpRequest(const HttpRequest& req);

// Requests that share connections: one is kept per host (up to three, the least recently used is dropped), so alternating
// between, say, Discord's CDN and an emoji host does not pay a handshake every time. Requests to the same host share one: the TLS handshake (a second or more on the
// console) is paid once instead of per request. A connection that has idled too long, or that the server has closed, is
// replaced before use; a GET that still fails on a reused connection is retried once on a fresh one. Anything other than
// GET is never retried (it might have reached the server).  Not thread-safe: one session per thread.
class SecureConn;

// A hook around every request of one HttpSession (see HttpSession::setGate). discord::RateLimiter is the user: it parses the
// rate-limit headers of each answer and holds requests back before they would hit a limit.
class HttpGate {
public:
    virtual ~HttpGate() {}
    // Called before the request is sent; may block (that is the point). `path` is the request path with its query.
    // false = do not send it: the session answers with !ok and `error` (nothing went on the wire).
    virtual bool beforeRequest(const HttpRequest& req, const std::string& path, std::string& error) = 0;
    // Called exactly once for every request beforeRequest() let through, with the answer (or the failure: !resp.ok).
    virtual void afterResponse(const HttpRequest& req, const std::string& path, const HttpResponse& resp) = 0;
};

class HttpSession {
public:
    HttpSession();
    ~HttpSession();
    HttpSession(const HttpSession&) = delete;
    HttpSession& operator=(const HttpSession&) = delete;

    HttpResponse request(const HttpRequest& req);
    // The gate sees every request() of this session (redirects included in the one request). It must outlive the session.
    void setGate(HttpGate* gate) { gate_ = gate; }
    void close();
    int connectionsOpened() const { return opened_; }   // for tests and the log
    static const size_t kMaxConnections = 3;

private:
    HttpResponse send(const HttpRequest& req);   // the request itself, without the gate
    HttpGate* gate_ = nullptr;
    struct Slot {
        SecureConn* conn;
        std::string host;
        int port = 0;
        long long lastUsedMs = 0;
    };
    Slot* slotFor(const std::string& host, int port);   // an existing one, or a fresh one (the least recently used goes if all are taken)
    std::vector<Slot> slots_;
    int opened_ = 0;
};

} // namespace net
