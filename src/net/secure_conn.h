// One TLS client connection (TCP + the vendored Mbed TLS session of tls_conn.h), used by both the HTTP client and the
// WebSocket client. The server certificate must chain to one of our roots and match the host name.
#pragma once
#include <memory>
#include <string>

#include "tls_conn.h"

namespace net {

class SecureConn {
public:
    SecureConn() = default;
    SecureConn(const SecureConn&) = delete;
    SecureConn& operator=(const SecureConn&) = delete;
    ~SecureConn() { close(); }

    bool open(const std::string& host, int port, int timeoutSeconds, std::string& error);
    void close();
    bool isOpen() const { return (bool)tls_; }

    // >0 bytes, 0 the peer closed, -1 error, -2 nothing yet (the socket is non-blocking).
    int read(void* buf, int len);
    bool write(const void* buf, int len);
    // Waits up to `ms` for data (also true when decrypted bytes are already buffered).
    bool waitReadable(int ms);

private:
    std::shared_ptr<tlsconn::Session> tls_;
};

} // namespace net
