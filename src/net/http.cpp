#include "http.h"

#include "net_time.h"
#include "secure_conn.h"
#include "../util/log.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace net {

namespace {

void (*g_trace)(const char*) = nullptr;
void trace(const char* m) { if (g_trace) g_trace(m); }

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// Decodes a chunked body. Returns 1 when complete, 0 when more data is needed, -1 when malformed.
int dechunk(const std::string& in, std::string& out) {
    size_t pos = 0;
    out.clear();
    for (;;) {
        const size_t eol = in.find("\r\n", pos);
        if (eol == std::string::npos) return 0;
        std::string sizeLine = in.substr(pos, eol - pos);
        const size_t semi = sizeLine.find(';');
        if (semi != std::string::npos) sizeLine.resize(semi);
        if (sizeLine.empty()) return -1;
        char* end = nullptr;
        const unsigned long size = strtoul(sizeLine.c_str(), &end, 16);
        if (end == sizeLine.c_str() || *end != '\0') return -1;
        pos = eol + 2;
        if (size == 0) {
            // trailers, then the blank line that ends the message
            return in.find("\r\n", pos) != std::string::npos ? 1 : 0;
        }
        if (pos + size + 2 > in.size()) return 0;
        out.append(in, pos, size);
        pos += size;
        if (in.compare(pos, 2, "\r\n") != 0) return -1;
        pos += 2;
    }
}

} // namespace

std::string HttpResponse::header(const std::string& lowerName) const {
    for (const auto& h : headers)
        if (h.first == lowerName) return h.second;
    return "";
}

bool splitHttpsUrl(const std::string& url, std::string& host, int& port, std::string& path) {
    static const char kScheme[] = "https://";
    if (url.compare(0, sizeof(kScheme) - 1, kScheme) != 0) return false;
    const size_t start = sizeof(kScheme) - 1;
    const size_t slash = url.find_first_of("/?", start);
    std::string authority = url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
    if (slash == std::string::npos) path = "/";
    else if (url[slash] == '?') path = "/" + url.substr(slash);
    else path = url.substr(slash);
    port = 443;
    const size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
        port = atoi(authority.c_str() + colon + 1);
        authority.resize(colon);
        if (port <= 0 || port > 65535) return false;
    }
    if (authority.empty()) return false;
    host = authority;
    return true;
}

std::string buildRequest(const HttpRequest& req, const std::string& host, int port, const std::string& path, bool keepAlive) {
    std::string r = req.method + " " + path + " HTTP/1.1\r\nHost: " + host;
    if (port != 443) r += ":" + std::to_string(port);
    r += "\r\n";
    for (const auto& h : req.headers) {
        const std::string n = lower(h.first);
        if (n == "host" || n == "content-length" || n == "connection" || n == "accept-encoding") continue;
        r += h.first + ": " + h.second + "\r\n";
    }
    r += keepAlive ? "Accept-Encoding: identity\r\nConnection: keep-alive\r\n" : "Accept-Encoding: identity\r\nConnection: close\r\n";
    if (!req.body.empty() || req.method == "POST" || req.method == "PUT" || req.method == "PATCH")
        r += "Content-Length: " + std::to_string(req.body.size()) + "\r\n";
    r += "\r\n";
    r += req.body;
    return r;
}

bool parseResponse(const std::string& raw, HttpResponse& out, bool atEof) {
    out = HttpResponse();
    const size_t headEnd = raw.find("\r\n\r\n");
    if (headEnd == std::string::npos) return false; // need more
    const std::string head = raw.substr(0, headEnd);
    if (head.compare(0, 5, "HTTP/") != 0) {
        out.error = "not an HTTP response";
        return true;
    }
    const size_t sp = head.find(' ');
    out.status = sp == std::string::npos ? 0 : atoi(head.c_str() + sp + 1);
    if (out.status < 100 || out.status > 599) {
        out.error = "bad status line";
        return true;
    }
    bool chunked = false;
    long long contentLength = -1;
    size_t lineStart = head.find("\r\n");
    while (lineStart != std::string::npos) {
        lineStart += 2;
        const size_t lineEnd = head.find("\r\n", lineStart);
        const std::string line = head.substr(lineStart, lineEnd == std::string::npos ? std::string::npos : lineEnd - lineStart);
        const size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string name = lower(line.substr(0, colon));
            size_t v = colon + 1;
            while (v < line.size() && (line[v] == ' ' || line[v] == '\t')) v++;
            const std::string value = line.substr(v);
            out.headers.emplace_back(name, value);
            if (name == "transfer-encoding" && lower(value).find("chunked") != std::string::npos) chunked = true;
            else if (name == "content-length") contentLength = atoll(value.c_str());
        }
        lineStart = lineEnd;
    }
    const std::string body = raw.substr(headEnd + 4);
    if (out.status == 204 || out.status == 304 || (out.status >= 100 && out.status < 200)) {
        out.ok = true;
        return true;
    }
    if (chunked) {
        const int r = dechunk(body, out.body);
        if (r == 0) {
            out.body.clear();
            if (!atEof) return false;
            out.error = "response body ended early (chunked)";
            return true;
        }
        if (r < 0) { out.body.clear(); out.error = "malformed chunked body"; return true; }
    } else if (contentLength >= 0) {
        if ((long long)body.size() < contentLength) {
            if (!atEof) return false;
            out.error = "response body ended early";
            return true;
        }
        out.body = body.substr(0, (size_t)contentLength);
    } else {
        if (!atEof) return false; // the body runs until the server closes
        out.body = body;
    }
    out.ok = true;
    return true;
}

void setHttpTrace(void (*hook)(const char*)) { g_trace = hook; }

namespace {

// Sends one request on an open connection and reads the response. `reusable` says whether the connection may carry another
// request (keep-alive requested, a length-delimited body, no "Connection: close"). `gotBytes` says whether any byte of the
// response arrived (a retry on a fresh connection is only safe when none did).
HttpResponse exchange(SecureConn& conn, const HttpRequest& req, const std::string& host, int port, const std::string& path,
                      int64_t deadline, bool keepAlive, bool& reusable, bool& gotBytes) {
    HttpResponse fail;
    reusable = false;
    gotBytes = false;
    const int64_t startedAt = nettime::nowMs();
    dcu::logf("http: %s https://%s%s", req.method.c_str(), host.c_str(), path.substr(0, path.find('?')).c_str());
    const std::string wire = buildRequest(req, host, port, path, keepAlive);
    if (!conn.write(wire.data(), (int)wire.size())) {
        fail.error = "could not send the request";
        return fail;
    }
    std::string raw;
    std::vector<char> buf(16384); // heap: this runs on a thread with a modest stack
    bool closed = false;
    HttpResponse parsed;
    for (;;) {
        if (req.cancelled && req.cancelled()) { fail.error = "cancelled"; return fail; }
        if (nettime::nowMs() > deadline) { fail.error = "timed out"; return fail; }
        const int n = conn.read(buf.data(), (int)buf.size());
        if (n > 0) {
            gotBytes = true;
            raw.append(buf.data(), (size_t)n);
            if (raw.size() > req.maxBytes + 32768) { fail.error = "response too large"; return fail; }
            if (parseResponse(raw, parsed)) break;
        } else if (n == -2) {
            conn.waitReadable(50);
        } else {
            closed = true; // 0 = closed cleanly, -1 = dropped: either way, parse what we have
            break;
        }
    }
    if (closed && !parseResponse(raw, parsed, true)) {
        fail.error = "connection closed before the response";
        return fail;
    }
    if (!parsed.ok) { fail.status = parsed.status; fail.error = parsed.error.empty() ? "could not read the response" : parsed.error; return fail; }
    if (parsed.body.size() > req.maxBytes) { fail.error = "response too large"; return fail; }
    reusable = keepAlive && !closed && parsed.header("connection") != "close" &&
               (!parsed.header("content-length").empty() || parsed.header("transfer-encoding") == "chunked" || parsed.status == 204 || parsed.status == 304);
    dcu::logf("http: -> %d, %d bytes, %lld ms%s", parsed.status, (int)parsed.body.size(), (long long)(nettime::nowMs() - startedAt), reusable ? " (connection kept)" : "");
    return parsed;
}

HttpResponse once(const HttpRequest& req, const std::string& host, int port, const std::string& path, int64_t deadline) {
    HttpResponse fail;
    SecureConn conn;
    std::string err;
    trace("connecting");
    const int connectSeconds = req.timeoutSeconds > 0 ? req.timeoutSeconds : 20;
    if (!conn.open(host, port, connectSeconds, err)) {
        fail.error = err.empty() ? "could not connect" : err;
        return fail;
    }
    trace("sending the request");
    bool reusable = false, gotBytes = false;
    return exchange(conn, req, host, port, path, deadline, false, reusable, gotBytes);
}

} // namespace

HttpResponse httpRequest(const HttpRequest& req) {
    std::string host, path;
    int port = 443;
    HttpResponse bad;
    if (!splitHttpsUrl(req.url, host, port, path)) {
        bad.error = "only https:// URLs are supported";
        return bad;
    }
    const int total = req.timeoutSeconds > 0 ? req.timeoutSeconds : 20;
    const int64_t deadline = nettime::nowMs() + (int64_t)total * 1000;
    HttpRequest cur = req;
    for (int hop = 0;; hop++) {
        HttpResponse r = once(cur, host, port, path, deadline);
        const bool redirect = r.ok && (r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308);
        const std::string loc = r.header("location");
        if (!redirect || loc.empty() || cur.method != "GET") return r;
        if (hop >= req.maxRedirects) { bad.error = "too many redirects"; return bad; }
        if (loc[0] == '/') path = loc;
        else if (!splitHttpsUrl(loc, host, port, path)) { bad.error = "redirect to something other than https"; return bad; }
        trace("redirected");
    }
}

} // namespace net

// ---------------------------------------------------------------------------------------------------- HttpSession

namespace net {

HttpSession::HttpSession() {}
HttpSession::~HttpSession() {
    for (Slot& s : slots_) delete s.conn;
}
void HttpSession::close() {
    for (Slot& s : slots_) s.conn->close();
}

HttpSession::Slot* HttpSession::slotFor(const std::string& host, int port) {
    for (Slot& s : slots_)
        if (s.host == host && s.port == port) return &s;
    if (slots_.size() < kMaxConnections) {
        Slot s;
        s.conn = new SecureConn;
        s.host = host;
        s.port = port;
        slots_.push_back(s);
        return &slots_.back();
    }
    Slot* oldest = &slots_[0];
    for (Slot& s : slots_)
        if (s.lastUsedMs < oldest->lastUsedMs) oldest = &s;
    oldest->conn->close();
    oldest->host = host;
    oldest->port = port;
    return oldest;
}

HttpResponse HttpSession::request(const HttpRequest& req) {
    if (!gate_) return send(req);
    std::string host, path;
    int port = 443;
    HttpResponse bad;
    if (!splitHttpsUrl(req.url, host, port, path)) {
        bad.error = "only https:// URLs are supported";
        return bad;
    }
    std::string why;
    if (!gate_->beforeRequest(req, path, why)) {   // may wait here: the deadline of the request starts after it
        bad.error = why.empty() ? "request held back" : why;
        return bad;
    }
    const HttpResponse r = send(req);
    gate_->afterResponse(req, path, r);
    return r;
}

HttpResponse HttpSession::send(const HttpRequest& req) {
    std::string host, path;
    int port = 443;
    HttpResponse bad;
    if (!splitHttpsUrl(req.url, host, port, path)) {
        bad.error = "only https:// URLs are supported";
        return bad;
    }
    const int total = req.timeoutSeconds > 0 ? req.timeoutSeconds : 20;
    const int64_t deadline = nettime::nowMs() + (int64_t)total * 1000;
    HttpRequest cur = req;
    for (int hop = 0;; hop++) {
        HttpResponse r;
        for (int attempt = 0; attempt < 2; attempt++) {
            Slot* slot = slotFor(host, port);
            // A connection is only reused soon after its last use, and while the server has not hung up (an idle keep-alive
            // socket that turns readable is one the peer has closed).
            bool reuse = slot->conn->isOpen() && nettime::nowMs() - slot->lastUsedMs < 15000 && !slot->conn->waitReadable(0);
            if (!reuse) {
                slot->conn->close();
                std::string err;
                if (!slot->conn->open(host, port, total, err)) {
                    r = HttpResponse();
                    r.error = err.empty() ? "could not connect" : err;
                    return r;
                }
                opened_++;
            }
            bool reusable = false, gotBytes = false;
            r = exchange(*slot->conn, cur, host, port, path, deadline, true, reusable, gotBytes);
            slot->lastUsedMs = nettime::nowMs();
            if (!reusable) slot->conn->close();
            if (r.ok) break;
            // A reused connection that died before answering: safe to repeat only if it was a GET and nothing came back.
            if (reuse && !gotBytes && cur.method == "GET" && attempt == 0) { dcu::logf("http: reused connection was dead, retrying on a fresh one"); continue; }
            return r;
        }
        const bool redirect = r.ok && (r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308);
        const std::string loc = r.header("location");
        if (!redirect || loc.empty() || cur.method != "GET") return r;
        if (hop >= req.maxRedirects) { bad.error = "too many redirects"; return bad; }
        if (loc[0] == '/') path = loc;
        else if (!splitHttpsUrl(loc, host, port, path)) { bad.error = "redirect to something other than https"; return bad; }
    }
}

} // namespace net
