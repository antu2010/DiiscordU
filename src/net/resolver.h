// Host name -> IPv4, with a memory. Two ways to resolve exist and neither works everywhere:
//   public DNS   our own UDP client asking 1.1.1.1 / 8.8.8.8 / 9.9.9.9: the only thing that works on Cemu (the system
//                resolver crashes it), but some home networks drop those queries: the console then waits 6 s for nothing
//   system       the console's own resolver: instant on a real console, unusable on Cemu
// So: try the way that worked last time first, and when the first way fails but the other works, remember that (and tell
// the app so it can keep the hint on the SD card). Answers are cached for ten minutes: a new connection to the same host
// (every picture, every REST call after an idle spell) must not pay for DNS again.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace net {

class Resolver {
public:
    // Replaceable for tests; the defaults are wired to dns::resolveA and gethostbyname.
    std::function<bool(const std::string& host, std::string& ipv4, std::string& error)> publicDns;
    std::function<bool(const std::string& host, std::string& ipv4)> systemDns;
    std::function<int64_t()> nowMs;
    // Called when the learned preference flips (true = the system resolver goes first from now on).
    std::function<void(bool preferSystem)> onPreferenceChanged;

    int cacheTtlMs = 10 * 60 * 1000;

    bool resolve(const std::string& host, std::string& ipv4, std::string& error);

    void setPreferSystem(bool on);
    bool preferSystem() const { return preferSystem_; }
    void clearCache();

private:
    std::mutex mu_;
    std::map<std::string, std::pair<std::string, int64_t>> cache_; // host -> (ip, expires)
    bool preferSystem_ = false;
};

// The one the app uses.
Resolver& defaultResolver();

} // namespace net
