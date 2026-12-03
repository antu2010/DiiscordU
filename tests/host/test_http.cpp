// Pure parts of the HTTP client: URL splitting, request building, response parsing (Content-Length, chunked,
// close-delimited, truncated), header lookup.
#include "check.h"
#include "net/http.h"

using namespace net;

int main() {
    std::string host, path;
    int port = 0;
    CHECK(splitHttpsUrl("https://discord.com/api/v10/users/@me", host, port, path));
    CHECK_STR(host, "discord.com");
    CHECK_EQ(port, 443);
    CHECK_STR(path, "/api/v10/users/@me");
    CHECK(splitHttpsUrl("https://cdn.discordapp.com:8443/a?size=64", host, port, path));
    CHECK_STR(host, "cdn.discordapp.com");
    CHECK_EQ(port, 8443);
    CHECK_STR(path, "/a?size=64");
    CHECK(splitHttpsUrl("https://gateway.discord.gg?v=10", host, port, path));
    CHECK_STR(path, "/?v=10");
    CHECK(!splitHttpsUrl("http://discord.com/", host, port, path));
    CHECK(!splitHttpsUrl("https:///x", host, port, path));
    CHECK(!splitHttpsUrl("https://x:99999/", host, port, path));

    // Request building: our own framing headers win, the caller's are kept.
    {
        HttpRequest r;
        r.method = "POST";
        r.url = "https://discord.com/api/v10/channels/1/messages";
        r.headers = {{"Authorization", "tok"}, {"Content-Type", "application/json"}, {"Connection", "keep-alive"}, {"Content-Length", "99"}};
        r.body = "{\"content\":\"hi\"}";
        const std::string w = buildRequest(r, "discord.com", 443, "/api/v10/channels/1/messages");
        CHECK(w.find("POST /api/v10/channels/1/messages HTTP/1.1\r\nHost: discord.com\r\n") == 0);
        CHECK(w.find("Authorization: tok\r\n") != std::string::npos);
        CHECK(w.find("Connection: keep-alive") == std::string::npos);
        CHECK(w.find("Connection: close\r\n") != std::string::npos);
        CHECK(w.find("Content-Length: 16\r\n") != std::string::npos);
        CHECK(w.find("Content-Length: 99") == std::string::npos);
        CHECK(w.size() >= 16 && w.substr(w.size() - 16) == "{\"content\":\"hi\"}");
    }
    // keep-alive is asked for explicitly
    {
        HttpRequest r;
        r.url = "https://x.test/";
        const std::string w = buildRequest(r, "x.test", 443, "/", true);
        CHECK(w.find("Connection: keep-alive\r\n") != std::string::npos && w.find("Connection: close") == std::string::npos);
    }
    // GET without a body sends no Content-Length.
    {
        HttpRequest r;
        r.url = "https://x.test/";
        CHECK(buildRequest(r, "x.test", 443, "/").find("Content-Length") == std::string::npos);
    }
    // Content-Length body.
    {
        HttpResponse r;
        const std::string raw = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nRetry-After: 2\r\nContent-Length: 5\r\n\r\nhello";
        CHECK(parseResponse(raw, r));
        CHECK(r.ok && r.status == 200 && r.body == "hello");
        CHECK_STR(r.header("content-type"), "application/json");
        CHECK_STR(r.header("retry-after"), "2");
        // Incomplete: needs more.
        CHECK(!parseResponse(raw.substr(0, raw.size() - 2), r));
        CHECK(!parseResponse("HTTP/1.1 200 OK\r\nContent-Le", r));
        // ...and an error once the connection is known to be closed.
        CHECK(parseResponse(raw.substr(0, raw.size() - 2), r, true) && !r.ok);
    }
    // Chunked.
    {
        HttpResponse r;
        const std::string raw = "HTTP/1.1 429 Too Many Requests\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\n\r\n";
        CHECK(parseResponse(raw, r));
        CHECK(r.ok && r.status == 429 && r.body == "hello world");
        CHECK(!parseResponse(raw.substr(0, raw.size() - 5), r)); // final chunk missing: more needed
        CHECK(parseResponse("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nxx\r\n", r) && !r.ok); // malformed
    }
    // Close-delimited body, and no-body statuses.
    {
        HttpResponse r;
        const std::string raw = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nuntil the end";
        CHECK(!parseResponse(raw, r));
        CHECK(parseResponse(raw, r, true) && r.ok && r.body == "until the end");
        CHECK(parseResponse("HTTP/1.1 204 No Content\r\n\r\n", r) && r.ok && r.status == 204 && r.body.empty());
    }
    // Garbage.
    {
        HttpResponse r;
        CHECK(parseResponse("SSH-2.0-OpenSSH\r\n\r\n", r) && !r.ok);
        CHECK(parseResponse("HTTP/1.1 999 What\r\n\r\n", r) && !r.ok);
    }
    return check::finish("test_http");
}
