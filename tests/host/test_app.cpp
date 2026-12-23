// The whole App (threads, sign-in flows, gateway session, REST jobs) against tls_ws_server.py over real TLS.
// Usage: test_app <workdir with ca.pem and port>
#include "check.h"
#include "app/app.h"
#include "app/settings.h"
#include "auth/rsa_oaep.h"
#include "tjson.h"
#include "net/http.h"
#include "auth/token_store.h"
#include "net/dns_client.h"
#include "net/net_time.h"
#include "net/tls_conn.h"

#include <csignal>
#include <sys/stat.h>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

static std::string slurp(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static bool waitFor(const std::function<bool()>& cond, int ms = 15000) {
    const int64_t end = nettime::nowMs() + ms;
    while (nettime::nowMs() < end) {
        if (cond()) return true;
        nettime::sleepMs(10);
    }
    return cond();
}

static bool fakeOtp(uint8_t* out) {
    for (size_t i = 0; i < auth::kOtpBytes; i++) out[i] = (uint8_t)(i * 7 + 3);
    return true;
}

static app::App::Config configFor(int port, const std::string& dir) {
    app::App::Config c;
    c.updateCheck = false;   // no real request to GitHub from a test
    c.apiBase = "https://gateway.test:" + std::to_string(port) + "/api/v10";
    c.gatewayUrl = "wss://gateway.test:" + std::to_string(port) + "/?v=10&encoding=json&compress=zlib-stream";
    c.remoteAuthUrl = "wss://gateway.test:" + std::to_string(port) + "/ra?v=2";
    c.dataDir = dir;
    // The login is sealed with a key from the console OTP: a fixed fake one here, and the "SD card" is a temp folder.
    c.tokenSdRoot = dir;
    c.tokenDir = "diiscordu";
    c.otpReader = fakeOtp;
    return c;
}

// What the app stored: the sealed file, read back with the same fake OTP.
static bool loadSealed(const std::string& dir, auth::Accounts& out) {
    auth::StorageConfig sc;
    sc.sdRoot = dir;
    sc.dir = "diiscordu";
    sc.readOtp = fakeOtp;
    auth::TokenStorage ts(sc);
    return ts.load(out) == auth::LoadStatus::Loaded;
}

// What the fake server has seen (reactions, edits, deletes, typing, presence), via its /stats route.
static djson::Json serverStats(int port) {
    net::HttpRequest r;
    r.url = "https://gateway.test:" + std::to_string(port) + "/stats";
    return tj(net::httpRequest(r).body);
}

int main(int argc, char** argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) return 2;
    const std::string work = argv[1];
    const int port = atoi(slurp(work + "/port").c_str());
    tlsconn::setExtraRootsForTests(slurp(work + "/ca.pem"));
    dns::setHostOverride("gateway.test", "127.0.0.1");
    const std::string dir = work + "/appdata";
    system(("rm -rf " + dir).c_str());

    // ---- first run: nobody signed in ----
    {
        app::App a(configFor(port, dir));
        a.start();
        CHECK(a.conn().kind == ui::ConnInfo::SignedOut);

        // a bad token is refused with a readable message, nothing is saved
        a.loginWithToken("this-token-is-long-enough-but-wrong-xxxxxxxx");
        CHECK(waitFor([&] { return !a.loginBusy(); }));
        CHECK(a.loginStatus().rfind("Discord refused that token [HTTP ", 0) == 0);
        CHECK(a.conn().kind == ui::ConnInfo::SignedOut);
        a.loginWithToken("short");
        CHECK(a.loginStatus() == "That does not look like a token");

        // wrong password
        a.loginWithPassword("a@b.c", "bad");
        CHECK(waitFor([&] { return !a.loginBusy(); }));
        CHECK(a.loginStatus().rfind("Login or password is invalid. [HTTP ", 0) == 0);

        // two-factor
        a.loginWithPassword("mfa@x", "pw");
        CHECK(waitFor([&] { return a.loginNeedsMfa(); }));
        a.submitMfa("000000");
        CHECK(waitFor([&] { return !a.loginBusy(); }));
        CHECK(a.loginNeedsMfa() && a.loginStatus().rfind("Invalid two-factor code [HTTP ", 0) == 0);
        a.submitMfa("123456");
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));
        CHECK(!a.loginNeedsMfa());
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK(a.state().ready());
            CHECK_STR(a.state().me().id, "42");
            CHECK_EQ(a.state().guilds().size(), (size_t)1500); // the big READY made it through
        }
        // the DM list was not in READY: it arrives through REST
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> l(a.state().mutex());
            return a.state().dms().size() == 1;
        }));
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK_STR(a.state().dms()[0].displayName(), "Ann");
        }
        // the account was saved
        auth::Accounts saved;
        CHECK(loadSealed(dir, saved));
        CHECK(saved.list.size() == 1 && saved.list[0].token == "user-token-abc-0123456789" && saved.list[0].name == "Test Alt");

        // open a channel: loading flag, then the messages (oldest first)
        a.openChannel("9");
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> l(a.state().mutex());
            const auto* m = a.state().messages("9");
            return m && m->size() == 2;
        }));
        CHECK(waitFor([&] { return !a.channelLoading("9"); }));
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK_STR((*a.state().messages("9"))[0].id, "1001");
        }
        // an error comes back as a toast text
        a.openChannel("403");
        CHECK(waitFor([&] { return !a.channelLoading("403"); }));
        CHECK(a.takeError() == "Could not load messages: Missing Access");
        CHECK(a.takeError().empty());
        // send
        a.sendMessage("9", "hello from the wii u", "");
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> l(a.state().mutex());
            return a.state().messages("9")->size() == 3;
        }));
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK_STR(a.state().messages("9")->back().text, "hello from the wii u");
        }
        a.stop();
    }
    // ---- second run: the saved account signs in by itself ----
    {
        app::App a(configFor(port, dir));
        a.start();
        CHECK(a.conn().kind == ui::ConnInfo::Connecting);
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));
        a.logout();
        CHECK(a.conn().kind == ui::ConnInfo::SignedOut);
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK(!a.state().ready());
        }
        auth::Accounts after;
        CHECK(!loadSealed(dir, after)); // signed out: nothing left on the card
        a.stop();
    }
    // ---- token.txt import ----
    {
        FILE* f = fopen(auth::tokenFilePath(dir).c_str(), "wb");
        fputs("user-token-abc-0123456789\n", f);
        fclose(f);
        app::App a(configFor(port, dir));
        a.start();
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));
        CHECK(!slurp(auth::tokenFilePath(dir)).size()); // consumed and deleted
        auth::Accounts imported;
        CHECK(loadSealed(dir, imported) && imported.list.size() == 1);
        a.stop();
    }
    // ---- reactions, edit, delete, typing, presence, recent emoji ----
    {
        system(("rm -rf " + dir).c_str());
        {   // a saved account so the app signs in by itself
            auth::Accounts acc;
            auth::addAccount(acc, "tester", "user-token-abc-0123456789");
            system(("mkdir -p " + dir).c_str());
            CHECK(auth::save(auth::accountsPath(dir), acc));
        }
        app::App a(configFor(port, dir));
        a.start();
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));
        {   // the old plain-text accounts.json was moved into the sealed file and wiped
            struct stat st;
            CHECK(stat(auth::accountsPath(dir).c_str(), &st) != 0);
            const std::string sealed = slurp(dir + "/diiscordu/auth.dat");
            CHECK(sealed.compare(0, 4, "WUDC") == 0);
            CHECK(sealed.find("user-token-abc-0123456789") == std::string::npos);
            auth::Accounts migrated;
            CHECK(loadSealed(dir, migrated) && migrated.list.size() == 1 && migrated.list[0].name == "tester");
        }
        a.openChannel("9");
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(a.state().mutex()); const auto* m = a.state().messages("9"); return m && m->size() == 2; }));
        {   // IDENTIFY says we are DiiscordU on a Wii U by default and carries NO activity: no "Playing ..." line, just the icon
            const djson::Json st = serverStats(port);
            const djson::View ids = djson::View(st)["presence"]["identifies"];
            CHECK(ids.size() >= 1);   // (earlier sessions of this run are in the list too: the newest is ours)
            const djson::View first = ids.at(ids.size() - 1), props = first["properties"];
            CHECK(props.valid());
            CHECK_STR(props.str("browser"), "DiiscordU");
            CHECK_STR(props.str("os"), "Nintendo Wii U");
            CHECK_STR(props.str("device"), "DiiscordU");
            const djson::View acts = first["presence"]["activities"];
            CHECK(acts.isArray() && acts.size() == 0);
        }
        discord::Emoji up; up.name = "👍";
        a.react("9", "1002", up, true);                                              // shown at once...
        {
            std::lock_guard<std::mutex> l(a.state().mutex());
            const auto& rs = (*a.state().messages("9"))[1].reactions;
            CHECK(rs.size() == 1 && rs[0].me && rs[0].count == 1);
        }
        CHECK(waitFor([&] {                                                           // ...and sent to the server
            const djson::Json st = serverStats(port);
            const djson::View r = djson::View(st)["reactions"];
            return r.size() == 1 && r.at(0).at(2).asString() == "👍" && r.at(0).at(0).asString() == "PUT";
        }));
        a.react("9", "1002", up, true);                                              // already ours: no second request
        discord::Emoji custom; custom.id = "777"; custom.name = "wut";
        a.react("9", "1002", custom, true);
        a.react("9", "1002", up, false);                                             // taking it back
        CHECK(waitFor([&] {
            const djson::Json st = serverStats(port);
            const djson::View r = djson::View(st)["reactions"];
            return r.size() == 3 && r.at(1).at(2).asString() == "wut:777" && r.at(2).at(0).asString() == "DELETE";
        }));
        {   // the server refuses (no access): the reaction is taken back and the user is told
            discord::Message m;
            m.id = "5"; m.channelId = "403"; m.author.id = "4"; m.author.username = "bob"; m.text = m.content = "locked";
            a.state().setMessages("403", {m});
            a.react("403", "5", up, true);
            { std::lock_guard<std::mutex> l(a.state().mutex()); CHECK(!(*a.state().messages("403"))[0].reactions.empty()); }   // optimistic first
            CHECK(waitFor([&] { std::lock_guard<std::mutex> l(a.state().mutex()); return (*a.state().messages("403"))[0].reactions.empty(); }));
            CHECK(waitFor([&] { return a.takeError() == "Could not react: Missing Access"; }));
        }
        // edit: the answer replaces the message; delete: it goes
        a.editMessage("9", "1002", "second, edited");
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(a.state().mutex()); return (*a.state().messages("9"))[1].text == "second, edited" && (*a.state().messages("9"))[1].edited; }));
        a.deleteMessage("9", "1001");
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(a.state().mutex()); return a.state().messages("9")->size() == 1; }));
        {   // a delete the server refuses leaves the message where it is, with a message for the user
            discord::Message m;
            m.id = "666"; m.channelId = "9"; m.author.id = "4"; m.author.username = "bob"; m.text = m.content = "not yours";
            a.state().addLocalMessage(m);
            a.deleteMessage("9", "666");
            CHECK(waitFor([&] { return a.takeError() == "Could not delete: Missing Permissions"; }));
            std::lock_guard<std::mutex> l(a.state().mutex());
            CHECK_EQ(a.state().messages("9")->size(), (size_t)2);
        }
        // typing: asked for twice in a row, sent once
        a.sendTyping("9");
        a.sendTyping("9");
        CHECK(waitFor([&] { const djson::Json st = serverStats(port); return djson::View(st).integer("typing") == 1; }));
        nettime::sleepMs(300);
        { const djson::Json st = serverStats(port); CHECK_EQ(djson::View(st).integer("typing"), 1); }
        // the console icon: switching it off connects again WITHOUT the console identity, and survives a restart
        CHECK(!a.presenceEnabled());             // off unless asked for
        a.setPresenceEnabled(true);
        a.setPresenceEnabled(false);
        CHECK(waitFor([&] {
            const djson::Json st = serverStats(port);
            const djson::View ids = djson::View(st)["presence"]["identifies"];
            bool ok = false;
            if (ids.size() >= 2) {
                const djson::View br = ids.at(ids.size() - 1)["properties"]["browser"];
                ok = br.isString() && br.asString() != "Discord Embedded";
            }
            return ok;
        }));
        // recent emoji are remembered, newest first
        a.useEmoji("👍"); a.useEmoji("🔥");
        CHECK(a.recentEmoji().size() == 2 && a.recentEmoji()[0] == "🔥");
        a.stop();
        app::Settings saved;
        CHECK(app::loadSettings(dir + "/settings.json", saved));
        CHECK(!saved.showPresence && saved.recentEmoji.size() == 2);
        app::App b(configFor(port, dir));
        b.start();
        CHECK(!b.presenceEnabled() && b.recentEmoji()[0] == "🔥");
        b.stop();
    }
    // ---- QR sign-in, all the way: key, QR code, scan, ticket, token, session ----
    {
        system(("rm -rf " + dir).c_str());
        app::App a(configFor(port, dir));
        a.start();
        CHECK(a.conn().kind == ui::ConnInfo::SignedOut);
        CHECK(a.qr().kind == ui::QrInfo::Idle);
        a.startQr();
        CHECK(a.qr().kind == ui::QrInfo::Preparing);
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Showing; }));
        {   // the link carries the fingerprint of the key the app uses (the built-in one here)
            auth::RsaKey builtin;
            std::string kerr;
            CHECK(auth::loadDefaultQrKey(builtin, kerr));
            CHECK_STR(a.qr().url, "https://discord.com/ra/" + builtin.publicKeyFingerprint());
        }
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Scanned; }));
        CHECK_STR(a.qr().user, "Test Alt");
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));   // the ticket became a working session
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Idle; }));
        auth::Accounts saved;
        CHECK(loadSealed(dir, saved) && saved.list.size() == 1 && saved.list[0].token == "user-token-abc-0123456789");
        { struct stat st; CHECK(stat((dir + "/qr_key.der").c_str(), &st) != 0); }   // nothing was generated or written: the built-in key is used
        // the REST client works with that token straight away (the 401 bug)
        a.openChannel("9");
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> l(a.state().mutex());
            const auto* m = a.state().messages("9");
            return m && m->size() == 2;
        }));
        CHECK(a.takeError().empty());
        a.stop();
    }
    {   // nobody scans: after the second expired code it stops and waits for the user
        auto c = configFor(port, dir + "_qrexpire");
        c.remoteAuthUrl += "&mode=expire";
        app::App a(c);
        a.start();
        a.startQr();
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Failed; }, 30000));
        CHECK_STR(a.qr().error, "The QR code expired. Press A for a new one.");
        a.startQr();                                  // A starts over
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Showing; }));
        a.cancelQr();
        a.stop();
    }
    {   // cancelling a QR sign-in, then asking again reuses the saved key (no new generation)
        app::App a(configFor(port, dir));
        a.start();                                   // signs in with the account saved above
        CHECK(waitFor([&] { return a.conn().kind == ui::ConnInfo::Online; }));
        // the 401 regression, exactly as it happened: a SAVED account, then REST
        a.openChannel("9");
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> l(a.state().mutex());
            const auto* m = a.state().messages("9");
            return m && m->size() == 2;
        }));
        CHECK(a.takeError().empty());
        a.logout();
        a.startQr();
        CHECK(waitFor([&] { return a.qr().kind == ui::QrInfo::Showing; }));
        a.cancelQr();
        CHECK(a.qr().kind == ui::QrInfo::Idle);
        a.setLogging(false);
        {
            struct stat st;
            CHECK(!a.logging() && stat((dir + "/nolog").c_str(), &st) == 0); // the marker file the next start looks for
        }
        a.setLogging(true);
        {
            struct stat st;
            CHECK(a.logging() && stat((dir + "/nolog").c_str(), &st) != 0);
        }
        a.stop();
    }
    return check::finish("test_app");
}
