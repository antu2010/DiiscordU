#include "secure_conn.h"

#include "tcp.h"
#include "../util/log.h"
#include "net_time.h"

#include <sys/select.h>
#include <sys/time.h>

namespace net {

bool SecureConn::open(const std::string& host, int port, int timeoutSeconds, std::string& error) {
    close();
    const int fd = tcpConnect(host, port, timeoutSeconds, error);
    if (fd < 0) return false;
    // The session takes the socket (and closes it, also when the handshake fails).
    dcu::logf("tls: handshake with %s starting", host.c_str());
    const int64_t t0 = nettime::nowMs();
    tls_ = tlsconn::connect(fd, host, tlsconn::Policy(), timeoutSeconds, nullptr, error);
    if (tls_) dcu::logf("tls: handshake with %s ok (%lld ms)", host.c_str(), (long long)(nettime::nowMs() - t0));
    else dcu::logf("tls: handshake with %s FAILED after %lld ms: %s", host.c_str(), (long long)(nettime::nowMs() - t0), error.c_str());
    return (bool)tls_;
}

void SecureConn::close() {
    if (!tls_) return;
    tls_->close(); // close_notify, best effort; the socket goes with the session
    tls_.reset();
}

int SecureConn::read(void* buf, int len) { return tls_ ? tls_->read(buf, len) : -1; }

bool SecureConn::write(const void* buf, int len) { return tls_ && tls_->write(buf, len); }

bool SecureConn::waitReadable(int ms) {
    if (!tls_) return false;
    if (tls_->pending() > 0) return true;
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(tls_->fd(), &rs);
    timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return select(tls_->fd() + 1, &rs, nullptr, nullptr, &tv) > 0;
}

} // namespace net
