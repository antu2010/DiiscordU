#include "resolver.h"

#include "dns_client.h"
#include "net_time.h"
#include "../util/log.h"

#include <arpa/inet.h>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

namespace net {

namespace {

bool realSystemDns(const std::string& host, std::string& ipv4) {
    // gethostbyname returns a shared static buffer: one call at a time.
    static std::mutex m;
    std::lock_guard<std::mutex> lock(m);
    hostent* he = gethostbyname(host.c_str());
    if (!he || !he->h_addr_list || !he->h_addr_list[0] || he->h_addrtype != AF_INET) return false;
    in_addr a;
    memcpy(&a, he->h_addr_list[0], sizeof(a));
    char buf[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &a, buf, sizeof(buf))) return false;
    ipv4 = buf;
    return true;
}

} // namespace

void Resolver::setPreferSystem(bool on) {
    std::lock_guard<std::mutex> l(mu_);
    preferSystem_ = on;
}

void Resolver::clearCache() {
    std::lock_guard<std::mutex> l(mu_);
    cache_.clear();
}

bool Resolver::resolve(const std::string& host, std::string& ipv4, std::string& error) {
    in_addr probe;
    if (inet_pton(AF_INET, host.c_str(), &probe) == 1) { ipv4 = host; return true; } // already an address
    const int64_t now = nowMs ? nowMs() : nettime::nowMs();
    bool systemFirst;
    {
        std::lock_guard<std::mutex> l(mu_);
        auto it = cache_.find(host);
        if (it != cache_.end() && now < it->second.second) { ipv4 = it->second.first; return true; }
        systemFirst = preferSystem_;
    }

    auto viaPublic = [&](std::string& ip, std::string& err) { return publicDns && publicDns(host, ip, err); };
    auto viaSystem = [&](std::string& ip) { return systemDns && systemDns(host, ip); };

    dcu::logf("dns: resolving %s (%s first)", host.c_str(), systemFirst ? "system resolver" : "public DNS");
    std::string ip, err1, err2;
    bool ok = false;
    bool flip = false, newPref = systemFirst;
    const int64_t t0 = nowMs ? nowMs() : nettime::nowMs();
    const char* how = "";
    if (systemFirst) {
        if (viaSystem(ip)) { ok = true; how = "system"; }
        else if (viaPublic(ip, err1)) { ok = true; how = "public DNS (system resolver failed)"; flip = true; newPref = false; }
    } else {
        if (viaPublic(ip, err1)) { ok = true; how = "public DNS"; }
        else if (viaSystem(ip)) { ok = true; how = "system resolver (public DNS did not answer)"; flip = true; newPref = true; }
    }
    dcu::logf("dns: %s -> %s via %s in %lld ms", host.c_str(), ok ? ip.c_str() : "(failed)", ok ? how : "both ways",
              (long long)((nowMs ? nowMs() : nettime::nowMs()) - t0));
    if (!ok) {
        error = err1.empty() ? "could not resolve " + host : "could not resolve " + host + " (" + err1 + ")";
        return false;
    }
    {
        std::lock_guard<std::mutex> l(mu_);
        cache_[host] = std::make_pair(ip, (nowMs ? nowMs() : nettime::nowMs()) + cacheTtlMs);
        if (flip) preferSystem_ = newPref;
    }
    if (flip) {
        dcu::logf("dns: from now on the %s goes first", newPref ? "system resolver" : "public DNS");
        if (onPreferenceChanged) onPreferenceChanged(newPref);
    }
    ipv4 = ip;
    return true;
}

Resolver& defaultResolver() {
    static Resolver* r = [] {
        Resolver* x = new Resolver;
        x->publicDns = [](const std::string& host, std::string& ip, std::string& err) { return dns::resolveA(host, dns::defaultOptions(), ip, err); };
        x->systemDns = realSystemDns;
        return x;
    }();
    return *r;
}

} // namespace net
