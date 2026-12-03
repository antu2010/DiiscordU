// A bounded TCP connect for the whole app. The name is resolved with our own DNS client first (dns_client.h: the
// system resolver crashes Cemu and has no timeout), then the system resolver as a fallback; the connect itself is
// non-blocking with a deadline, because a plain connect() never returns on a dropped SYN.
#pragma once
#include <string>

namespace net {

// A connected blocking-mode socket (the caller closes it, or hands it to tlsconn::connect which does), or -1 with
// `error` set.
int tcpConnect(const std::string& host, int port, int timeoutSeconds, std::string& error);

} // namespace net
