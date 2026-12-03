// The resolver's memory: which way of resolving works here, and the cache. Fake resolvers, a fake clock.
#include "check.h"
#include "net/resolver.h"

using net::Resolver;

struct Rig {
    Resolver r;
    int publicCalls = 0, systemCalls = 0;
    bool publicWorks = true, systemWorks = true;
    int64_t now = 1000;
    std::vector<bool> prefChanges;
    Rig() {
        r.publicDns = [this](const std::string& h, std::string& ip, std::string& err) {
            publicCalls++;
            if (!publicWorks) { err = "no answer from 1.1.1.1, 8.8.8.8, 9.9.9.9"; return false; }
            ip = "10.0.0." + std::to_string(h.size());
            return true;
        };
        r.systemDns = [this](const std::string& h, std::string& ip) {
            systemCalls++;
            if (!systemWorks) return false;
            ip = "10.1.0." + std::to_string(h.size());
            return true;
        };
        r.nowMs = [this] { return now; };
        r.onPreferenceChanged = [this](bool p) { prefChanges.push_back(p); };
    }
};

int main() {
    std::string ip, err;
    {   // a literal address needs nothing
        Rig g;
        CHECK(g.r.resolve("162.159.134.234", ip, err) && ip == "162.159.134.234");
        CHECK_EQ(g.publicCalls + g.systemCalls, 0);
    }
    {   // public DNS works (Cemu): used, cached, and refreshed only after the TTL
        Rig g;
        CHECK(g.r.resolve("discord.com", ip, err) && ip == "10.0.0.11");
        CHECK_EQ(g.publicCalls, 1);
        CHECK(g.r.resolve("discord.com", ip, err) && ip == "10.0.0.11");
        CHECK_EQ(g.publicCalls, 1);                           // cached
        g.now += 9 * 60 * 1000;
        g.r.resolve("discord.com", ip, err);
        CHECK_EQ(g.publicCalls, 1);                           // still inside ten minutes
        g.now += 2 * 60 * 1000;
        g.r.resolve("discord.com", ip, err);
        CHECK_EQ(g.publicCalls, 2);                           // expired: asked again
        CHECK_EQ(g.systemCalls, 0);
        CHECK(g.prefChanges.empty() && !g.r.preferSystem());
    }
    {   // the console's network drops public DNS: pay for it once, then system first (the 6-second wait of the real log)
        Rig g;
        g.publicWorks = false;
        CHECK(g.r.resolve("gateway.discord.gg", ip, err) && ip == "10.1.0.18");
        CHECK_EQ(g.publicCalls, 1);
        CHECK_EQ(g.systemCalls, 1);
        CHECK(g.r.preferSystem());
        CHECK(g.prefChanges.size() == 1 && g.prefChanges[0] == true);
        CHECK(g.r.resolve("cdn.discordapp.com", ip, err) && ip == "10.1.0.18");
        CHECK(g.r.resolve("media.discordapp.net", ip, err));
        CHECK_EQ(g.publicCalls, 1);                           // never asked again
        CHECK_EQ(g.systemCalls, 3);
        CHECK_EQ(g.prefChanges.size(), (size_t)1);            // told the app only once
    }
    {   // a saved hint starts system-first; if the system resolver then fails but public works, it flips back
        Rig g;
        g.r.setPreferSystem(true);
        g.systemWorks = false;
        CHECK(g.r.resolve("discord.com", ip, err) && ip == "10.0.0.11");
        CHECK_EQ(g.systemCalls, 1);
        CHECK_EQ(g.publicCalls, 1);
        CHECK(!g.r.preferSystem());
        CHECK(g.prefChanges.size() == 1 && g.prefChanges[0] == false);
    }
    {   // both fail: an error naming the host and the reason, nothing cached, nothing learned, tried again next time
        Rig g;
        g.publicWorks = g.systemWorks = false;
        CHECK(!g.r.resolve("discord.com", ip, err));
        CHECK(err.find("discord.com") != std::string::npos && err.find("1.1.1.1") != std::string::npos);
        CHECK(g.prefChanges.empty() && !g.r.preferSystem());
        g.publicWorks = true;
        CHECK(g.r.resolve("discord.com", ip, err));            // the network came back
        CHECK_EQ(g.publicCalls, 2);
    }
    {   // clearing the cache forces a new lookup
        Rig g;
        g.r.resolve("discord.com", ip, err);
        g.r.clearCache();
        g.r.resolve("discord.com", ip, err);
        CHECK_EQ(g.publicCalls, 2);
    }
    return check::finish("test_resolver");
}
