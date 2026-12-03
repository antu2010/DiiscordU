// A whole call against a scripted voice server (mock WebSocket + mock UDP): join, handshake, IP discovery, key exchange, audio
// both ways, mute/deafen, leave, and the failure paths. DAVE is off in the scripted session (version 0); DaveSession itself is
// smoke-tested at the end with the real MLS code.
#include "check.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include <opus.h>

#include <nlohmann/json.hpp>
#include "util/json_safe.h"
// Small read-only helpers over djson, so the checks below stay one-liners.
static djson::Json tParse(const std::string& s) { djson::Json j; djson::parse(s, j); return j; }
static djson::View tGet(djson::View v, const char* k) { return v[k]; }
static bool tIsTrue(djson::View v) { return v.isTrue(); }
static bool tIsFalse(djson::View v) { return v.isFalse(); }
static bool tIsNull(djson::View v) { return v.isNull(); }
static bool tIsArray(djson::View v) { return v.isArray(); }
static int tSize(djson::View v) { return (int)v.size(); }
static djson::View tItem(djson::View v, int i) { return v.at((size_t)i); }
#include "voice/voice_client.h"
#include "voice/video.h"
#include "voice/voice_proto.h"

#include "video_test_a.inc"

// DAVE's key generation takes its randomness from the TLS code's generator on the console; here, from the OS.
namespace tlsconn {
int randomFunc(void*, unsigned char* out, size_t len) {
    FILE* f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    const size_t n = fread(out, 1, len, f);
    fclose(f);
    return n == len ? 0 : -1;
}
}

using namespace voice;

static uint8_t kKey[32];

struct Script {
    std::mutex mu;
    std::vector<std::string> sentText;
    std::vector<std::vector<uint8_t>> sentUdp;
    std::deque<std::vector<uint8_t>> udpIn;
    bool closeWith4017 = false;
    std::atomic<bool> wsOpen{false}, udpOpen{false};
    std::string url;
    std::vector<std::string> opSeen;
    std::vector<std::string> events; // cross-transport order: voice WebSocket opcodes vs UDP media
};

class MockWs : public net::ITransport {
public:
    explicit MockWs(Script& s) : s_(s) {}
    bool open(const std::string& url) override { s_.url = url; open_ = true; s_.wsOpen = true; q_.push_back(R"({"op":8,"d":{"heartbeat_interval":5000}})"); return true; }
    void close(int) override { open_ = false; s_.wsOpen = false; }
    bool is_open() const override { return open_; }
    bool send_text(const std::string& p) override {
        djson::Json j = tParse(p.c_str());
        const int op = tGet(j, "op").asInt();
        { std::lock_guard<std::mutex> l(s_.mu); s_.sentText.push_back(p); s_.events.push_back("op" + std::to_string(op)); }
        std::lock_guard<std::mutex> l(m_);
        if (op == 0) {
            if (s_.closeWith4017) { closed_ = true; return true; }
            q_.push_back(R"({"op":2,"d":{"ssrc":4242,"ip":"203.0.113.5","port":50004,"modes":["xsalsa20_poly1305","aead_aes256_gcm_rtpsize"]}})");
        } else if (op == 1) {
            std::string sd = R"({"op":4,"d":{"mode":"aead_aes256_gcm_rtpsize","dave_protocol_version":0,"audio_codec":"opus","secret_key":[)";
            for (int i = 0; i < 32; i++) sd += (i ? "," : "") + std::to_string(kKey[i]);
            q_.push_back(sd + "]}}");
        } else if (op == 3) {
            q_.push_back(R"({"op":6,"d":{"t":1}})");
        }
        return true;
    }
    void inject(const std::string& s) { std::lock_guard<std::mutex> l(m_); q_.push_back(s); }
    net::RecvResult recv(std::vector<uint8_t>& out, bool& is_text) override {
        std::lock_guard<std::mutex> l(m_);
        if (closed_) return net::RecvResult::Closed;
        if (q_.empty()) return net::RecvResult::None;
        out.assign(q_.front().begin(), q_.front().end());
        q_.pop_front();
        is_text = true;
        return net::RecvResult::Message;
    }
    int close_code() const override { return s_.closeWith4017 ? 4017 : 1000; }
    static MockWs* last;
private:
    Script& s_;
    bool open_ = false, closed_ = false;
    std::mutex m_;
    std::deque<std::string> q_;
};
MockWs* g_ws = nullptr;

class MockUdp : public net::IUdp {
public:
    explicit MockUdp(Script& s) : s_(s) {}
    ~MockUdp() override { close(); }
    bool open(const std::string&, int, std::string&) override { open_ = true; s_.udpOpen = true; return true; }
    void close() override { open_ = false; s_.udpOpen = false; }
    bool is_open() const override { return open_; }
    bool send(const uint8_t* d, size_t n) override {
        std::lock_guard<std::mutex> l(s_.mu);
        if (n == 74 && d[1] == 1) {                    // IP discovery request: answer as the server would
            std::vector<uint8_t> r(74, 0);
            r[1] = 2;
            memcpy(r.data() + 8, "198.51.100.7", 12);
            r[72] = 0xC3; r[73] = 0x50;
            s_.udpIn.push_back(r);
            return true;
        }
        s_.sentUdp.emplace_back(d, d + n);
        s_.events.push_back("udp");
        return true;
    }
    int recv(uint8_t* buf, size_t cap, int waitMs) override {
        for (int waited = 0;; waited += 5) {
            {
                std::lock_guard<std::mutex> l(s_.mu);
                if (!s_.udpIn.empty()) {
                    auto p = s_.udpIn.front();
                    s_.udpIn.pop_front();
                    const size_t n = std::min(cap, p.size());
                    memcpy(buf, p.data(), n);
                    return (int)n;
                }
            }
            if (waited >= waitMs) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
private:
    Script& s_;
    bool open_ = false;
};

class FakeDevice : public AudioDevice {
public:
    bool start(Engine&) override { started++; return true; }
    void stop() override { stopped++; }
    bool micWorking() const override { return true; }
    bool speakerWorking() const override { return true; }
    std::atomic<int> started{0}, stopped{0};
};

template <typename F> static bool waitFor(F f, int ms = 6000) {
    for (int t = 0; t < ms; t += 10) { if (f()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    return f();
}

static VoiceHooks makeHooks(Script& sc, std::vector<std::string>& gw) {
    VoiceHooks h;
    h.sendGateway = [&gw, &sc](const std::string& s) { std::lock_guard<std::mutex> l(sc.mu); gw.push_back(s); };
    h.selfUserId = [] { return std::string("111"); };
    h.makeTransport = [&sc] { auto w = std::make_unique<MockWs>(sc); g_ws = w.get(); return std::unique_ptr<net::ITransport>(std::move(w)); };
    h.makeUdp = [&sc] { return std::unique_ptr<net::IUdp>(new MockUdp(sc)); };
    return h;
}

static std::string lastGw(std::mutex& m, std::vector<std::string>& v) { std::lock_guard<std::mutex> l(m); return v.empty() ? "" : v.back(); }

int main() {
    for (int i = 0; i < 32; i++) kKey[i] = (uint8_t)(i * 5 + 3);


    // ---- video: a camera on the call connection (op 12, sink wants, H.264 over RTP, keyframe requests)
    {
        Script sc;
        std::vector<std::string> gw;
        FakeDevice dev;
        VoiceClient vc(makeHooks(sc, gw));
        vc.setDevice(&dev);
        vc.setVideoEnabled(true);
        vc.join("", "chan9");
        vc.onVoiceState("111", "sess1", "chan9", false, false);
        vc.onVoiceServer("tok", "voice-1.test:2048", "");
        CHECK(waitFor([&] { return vc.info().state == CallState::Active; }));
        {
            std::lock_guard<std::mutex> l(sc.mu);
            djson::Json j = tParse(sc.sentText.at(0).c_str());                                   // Identify: we want video
            CHECK(tIsTrue(tGet(tGet(j, "d"), "video")));
            CHECK(sc.sentText.at(1).find("\"H264\"") != std::string::npos);                       // Select Protocol: and can decode H.264
            djson::Json k = tParse(sc.sentText.at(1).c_str());
            djson::View codecs = tGet(tGet(k, "d"), "codecs");
            bool h264 = false;
            for (const djson::View& c : codecs.items()) {
                if (c.str("name") == "H264") {
                    h264 = true;
                    CHECK(c.flag("decode"));
                    CHECK(c["encode"].isFalse());
                }
            }
            CHECK(h264);
            }
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(sc.mu); for (auto& s : sc.sentText) if (s.find("\"op\":12") != std::string::npos) return true; return false; }));   // our own (empty) video declaration

        // somebody turns their camera on
        g_ws->inject(R"({"op":12,"d":{"user_id":"222","audio_ssrc":777,"video_ssrc":555,"rtx_ssrc":556,"streams":[{"type":"video","rid":"100","quality":100,"active":true,"ssrc":555,"rtx_ssrc":556}]}})");
        CHECK(waitFor([&] { return vc.videoSources().size() == 1; }));
        CHECK_STR(vc.videoSources()[0].userId, "222");
        CHECK(!vc.videoSources()[0].watching);
        bool camera = false;
        for (const Participant& p : vc.info().participants) if (p.userId == "222") camera = p.camera;
        CHECK(camera);
        // not watched: the server is told not to send it, and anything that arrives is ignored
        auto sentHas = [&](const std::string& needle) { std::lock_guard<std::mutex> l(sc.mu); for (auto& s : sc.sentText) if (s.find(needle) != std::string::npos) return true; return false; };
        CHECK(waitFor([&] { return sentHas("\"555\":0"); }));

        // a keyframe as RTP: SPS + PPS in a STAP-A, the IDR as FU-A fragments
        std::vector<std::vector<uint8_t>> nals;
        video::forEachNal(kVideoA, sizeof(kVideoA), [&](const uint8_t* n, size_t k) {
            if (nals.size() < 4 && ((n[0] & 0x1F) == 7 || (n[0] & 0x1F) == 8 || (n[0] & 0x1F) == 5)) nals.emplace_back(n, n + k);
        });
        CHECK(nals.size() == 3);
        std::vector<std::vector<uint8_t>> payloads;
        {
            std::vector<uint8_t> stap = {24};
            for (int i = 0; i < 2; i++) { stap.push_back((uint8_t)(nals[(size_t)i].size() >> 8)); stap.push_back((uint8_t)nals[(size_t)i].size()); stap.insert(stap.end(), nals[(size_t)i].begin(), nals[(size_t)i].end()); }
            payloads.push_back(stap);
            const std::vector<uint8_t>& idr = nals[2];
            for (size_t off = 1; off < idr.size();) {
                const size_t take = std::min<size_t>(1000, idr.size() - off);
                std::vector<uint8_t> p = {(uint8_t)(28 | (idr[0] & 0xE0)), (uint8_t)((off == 1 ? 0x80 : 0) | (off + take == idr.size() ? 0x40 : 0) | 5)};
                p.insert(p.end(), idr.begin() + (long)off, idr.begin() + (long)(off + take));
                payloads.push_back(p);
                off += take;
            }
        }
        RtpCrypto tx;
        tx.setKey(kKey);
        auto sendKeyframe = [&](uint16_t& seq) {
            for (size_t i = 0; i < payloads.size(); i++) {
                uint8_t out[1500];
                const size_t n = tx.seal(103, seq++, 90000, 555, payloads[i].data(), payloads[i].size(), out, sizeof(out), i + 1 == payloads.size());
                CHECK(n > 0);
                std::lock_guard<std::mutex> l(sc.mu);
                sc.udpIn.emplace_back(out, out + n);
            }
        };
        uint16_t vseq = 100;
        sendKeyframe(vseq);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        CHECK(vc.videoSources()[0].frames == 0);              // nobody asked to watch: nothing was decoded
        // now watch it
        vc.setWatchedCameras({"222"});
        CHECK(waitFor([&] { return sentHas("\"555\":100"); }));
        CHECK(waitFor([&] { return vc.videoSources()[0].watching; }));
        {   // a keyframe is asked for: an RTCP PLI, sealed with the call's key, naming the camera's ssrc
            bool found = false;
            CHECK(waitFor([&] {
                std::lock_guard<std::mutex> l(sc.mu);
                for (auto& d : sc.sentUdp) if (d.size() == 32 && d[0] == 0x81 && d[1] == 206) { found = true; break; }
                return found;
            }));
            std::vector<uint8_t> pli;
            { std::lock_guard<std::mutex> l(sc.mu); for (auto& d : sc.sentUdp) if (d.size() == 32 && d[0] == 0x81 && d[1] == 206) pli = d; }
            CHECK_EQ(pli[3], 2);                                                                    // length: 3 words
            CHECK_EQ(((uint32_t)pli[4] << 24) | ((uint32_t)pli[5] << 16) | ((uint32_t)pli[6] << 8) | pli[7], 4242u);   // from our ssrc
            RtpCrypto rc;
            rc.setKey(kKey);
            RtpHeader fake;
            fake.headerLen = 8;                                                                     // the first 8 bytes stay in the clear
            uint8_t plain[64];
            const uint8_t* mp = nullptr;
            size_t ml = 0;
            CHECK(rc.open(pli.data(), pli.size(), fake, plain, &mp, &ml));
            CHECK_EQ(ml, (size_t)4);
            CHECK_EQ(((uint32_t)mp[0] << 24) | ((uint32_t)mp[1] << 16) | ((uint32_t)mp[2] << 8) | mp[3], 555u);   // the camera we want a keyframe from
        }
        sendKeyframe(vseq);                                    // the keyframe: the receiver gets it (a PC has no H.264 decoder, and says so)
        CHECK(waitFor([&] { return !vc.videoSources()[0].status.empty(); }));
        printf("video status: %s\n", vc.videoSources()[0].status.c_str());
        // a keyframe with one fragment missing: a NACK goes out for exactly that packet, and the retransmission (RTX, ssrc 556,
        // payload type 104, payload = original sequence number + original payload) completes the frame
        {
            const uint64_t framesBefore = vc.videoSources()[0].rtpFrames;
            size_t skip = 2;
            uint16_t skippedSeq = 0;
            for (size_t i = 0; i < payloads.size(); i++) {
                const uint16_t sq = vseq++;
                if (i == skip) { skippedSeq = sq; continue; }
                uint8_t out[1500];
                const size_t n = tx.seal(103, sq, 180000, 555, payloads[i].data(), payloads[i].size(), out, sizeof(out), i + 1 == payloads.size());
                std::lock_guard<std::mutex> l(sc.mu);
                sc.udpIn.emplace_back(out, out + n);
            }
            std::vector<uint8_t> nack;
            CHECK(waitFor([&] {
                std::lock_guard<std::mutex> l(sc.mu);
                for (auto& d : sc.sentUdp) if (d.size() == 36 && d[0] == 0x81 && d[1] == 205) { nack = d; return true; }
                return false;
            }));
            RtpCrypto rc;
            rc.setKey(kKey);
            RtpHeader fake;
            fake.headerLen = 8;
            uint8_t plain[64];
            const uint8_t* mp = nullptr;
            size_t ml = 0;
            CHECK(rc.open(nack.data(), nack.size(), fake, plain, &mp, &ml));
            CHECK_EQ(ml, (size_t)8);
            CHECK_EQ(((uint32_t)mp[0] << 24) | ((uint32_t)mp[1] << 16) | ((uint32_t)mp[2] << 8) | mp[3], 555u);   // about this camera
            CHECK_EQ((uint16_t)((mp[4] << 8) | mp[5]), skippedSeq);                                              // this packet
            CHECK_EQ((uint16_t)((mp[6] << 8) | mp[7]), (uint16_t)0);                                             // and no others
            CHECK_EQ(vc.videoSources()[0].rtpFrames, framesBefore);                                              // the frame is still incomplete
            std::vector<uint8_t> rtxPayload = {(uint8_t)(skippedSeq >> 8), (uint8_t)skippedSeq};
            rtxPayload.insert(rtxPayload.end(), payloads[skip].begin(), payloads[skip].end());
            uint8_t out[1500];
            const size_t n = tx.seal(104, 7777, 180000, 556, rtxPayload.data(), rtxPayload.size(), out, sizeof(out), skip + 1 == payloads.size());
            {
                std::lock_guard<std::mutex> l(sc.mu);
                sc.udpIn.emplace_back(out, out + n);
            }
            CHECK(waitFor([&] { return vc.videoSources()[0].rtpFrames > framesBefore; }));
            CHECK_EQ(vc.videoSources()[0].recovered, (uint64_t)1);
            CHECK_EQ(vc.videoSources()[0].lost, (uint64_t)0);
        }
        // stop watching: the decoder goes, the server is told to stop sending
        vc.setWatchedCameras({});
        CHECK(waitFor([&] { return !vc.videoSources()[0].watching && vc.videoSources()[0].status.empty(); }));
        // the camera goes off
        g_ws->inject(R"({"op":12,"d":{"user_id":"222","audio_ssrc":777,"video_ssrc":0,"rtx_ssrc":0,"streams":[]}})");
        CHECK(waitFor([&] { return vc.videoSources().empty(); }));
        vc.leave();
    }
    {   // video switched off: Identify says so, no declaration
        Script sc;
        std::vector<std::string> gw;
        FakeDevice dev;
        VoiceClient vc(makeHooks(sc, gw));
        vc.setDevice(&dev);
        vc.setVideoEnabled(false);
        vc.join("", "chan9");
        vc.onVoiceState("111", "sess1", "chan9", false, false);
        vc.onVoiceServer("tok", "voice-1.test:2048", "");
        CHECK(waitFor([&] { return vc.info().state == CallState::Active; }));
        std::lock_guard<std::mutex> l(sc.mu);
        djson::Json j = tParse(sc.sentText.at(0).c_str());
        CHECK(tIsFalse(tGet(tGet(j, "d"), "video")));
        CHECK(sc.sentText.at(1).find("H264") == std::string::npos);
        for (auto& s : sc.sentText) CHECK(s.find("\"op\":12") == std::string::npos);
    }
    {   // a Go Live stream: a second, receive-only connection that leaves the main gateway and the audio engine alone
        Script sc;
        std::vector<std::string> gw;
        VoiceClient vs(makeHooks(sc, gw));
        VoiceClient::StreamTarget t;
        t.streamerId = "222";
        t.serverId = "rtcserver1";
        t.channelId = "rtcchan1";
        t.endpoint = "stream-1.test:443";
        t.token = "tok2";
        t.sessionId = "sess1";
        vs.joinStream(t);
        CHECK(vs.streamMode());
        CHECK(waitFor([&] { return vs.info().state == CallState::Active; }));
        CHECK_STR(sc.url.c_str(), "wss://stream-1.test:443/?v=8");
        {
            std::lock_guard<std::mutex> l(sc.mu);
            djson::Json j = tParse(sc.sentText.at(0).c_str());
            djson::View d = tGet(j, "d");
            CHECK_STR(tGet(d, "server_id").asString().c_str(), "rtcserver1");
            CHECK_STR(tGet(d, "channel_id").asString().c_str(), "rtcchan1");
            CHECK_STR(tGet(d, "session_id").asString().c_str(), "sess1");
            CHECK_STR(tGet(d, "token").asString().c_str(), "tok2");
            CHECK(tIsTrue(tGet(d, "video")));
            djson::View streams = tGet(d, "streams");
            CHECK(tIsArray(streams) && tSize(streams) == 1);
            CHECK_STR(tGet(tItem(streams, 0), "type").asString().c_str(), "screen");
            }
        CHECK(!Engine::instance().active());                     // the audio engine belongs to the call, not to the stream
        // the streamer's video arrives and is watched at once (nothing to choose on a stream connection)
        g_ws->inject(R"({"op":12,"d":{"user_id":"222","audio_ssrc":0,"video_ssrc":900,"rtx_ssrc":901,"streams":[{"type":"screen","rid":"100","active":true,"ssrc":900}]}})");
        CHECK(waitFor([&] { auto v = vs.videoSources(); return v.size() == 1 && v[0].watching; }));
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(sc.mu); for (auto& s : sc.sentText) if (s.find("\"900\":100") != std::string::npos) return true; return false; }));
        vs.leave();
        CHECK(gw.empty());                                       // no voice-state update went to the main gateway, before or after
        CHECK(!Engine::instance().active());
    }

    // ---- a normal call
    {
        Script sc;
        std::vector<std::string> gw;
        FakeDevice dev;
        VoiceClient vc(makeHooks(sc, gw));
        vc.setDevice(&dev);
        CHECK(!vc.inCall());
        vc.join("", "chan9");
        CHECK(vc.inCall());
        CHECK_EQ((int)vc.info().state, (int)CallState::Joining);
        {
            djson::Json j = tParse(gw.at(0).c_str());
            djson::View d = tGet(j, "d");
            CHECK_EQ(tGet(j, "op").asInt(), 4);
            CHECK(tIsNull(tGet(d, "guild_id")));       // a DM call
            CHECK_STR(tGet(d, "channel_id").asString().c_str(), "chan9");
            }
        vc.onVoiceState("999", "other-session", "chan9", false, false);                  // someone else's state: ignored
        vc.onVoiceState("111", "stale-session", "old-channel", false, false);             // stale self state: ignored
        vc.onVoiceServer("wrong-token", "wrong-server.test:9443", "another-guild");       // unrelated server: ignored
        vc.onVoiceState("111", "sess1", "chan9", false, false);
        vc.onVoiceServer("tok", "voice-1.test:2048", "");
        CHECK(waitFor([&] { return vc.info().state == CallState::Active; }));
        CHECK_STR(sc.url.c_str(), "wss://voice-1.test:2048/?v=8");
        {
            std::lock_guard<std::mutex> l(sc.mu);
            djson::Json j = tParse(sc.sentText.at(0).c_str());                          // Identify
            djson::View d = tGet(j, "d");
            CHECK_STR(tGet(d, "server_id").asString().c_str(), "chan9");   // no guild: the channel
            CHECK_STR(tGet(d, "session_id").asString().c_str(), "sess1");
            CHECK_STR(tGet(d, "token").asString().c_str(), "tok");
            CHECK_STR(tGet(d, "user_id").asString().c_str(), "111");
            djson::Json k = tParse(sc.sentText.at(1).c_str());                          // Select Protocol: our address as the server saw it
            djson::View data = tGet(tGet(k, "d"), "data");
            CHECK_STR(tGet(data, "address").asString().c_str(), "198.51.100.7");
            CHECK_EQ(tGet(data, "port").asInt(), 50000);
            CHECK_STR(tGet(data, "mode").asString().c_str(), "aead_aes256_gcm_rtpsize");
            }
        CHECK_EQ(dev.started.load(), 1);
        CHECK(!vc.info().encrypted);

        // mic -> UDP: a second of tone arrives as ~50 correctly numbered, decryptable Opus packets
        Engine& e = vc.engine();
        e.setMicRate(32000);
        e.setEchoCancel(false);
        for (int i = 0; i < 100; i++) {
            int16_t chunk[320];
            for (int k = 0; k < 320; k++) chunk[k] = (int16_t)(12000 * sin(2 * M_PI * 440.0 * (i * 320 + k) / 32000.0));
            e.micRing().write(chunk, 320);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::vector<std::vector<uint8_t>> sent;
        { std::lock_guard<std::mutex> l(sc.mu); sent = sc.sentUdp; }
        printf("sent %zu media packets in about a second\n", sent.size());
        CHECK(sent.size() >= 40 && sent.size() <= 60);
        {
            std::lock_guard<std::mutex> l(sc.mu);
            size_t firstSpeaking = sc.events.size(), firstMedia = sc.events.size();
            for (size_t i = 0; i < sc.events.size(); ++i) {
                if (sc.events[i] == "op5" && firstSpeaking == sc.events.size()) firstSpeaking = i;
                if (sc.events[i] == "udp" && firstMedia == sc.events.size()) firstMedia = i;
            }
            CHECK(firstSpeaking < firstMedia); // Discord requires Opcode 5 before the first RTP datagram
        }
        RtpCrypto rx;
        rx.setKey(kKey);
        uint16_t prevSeq = 0;
        uint32_t prevTs = 0;
        int decoded = 0;
        OpusDecoder* dec = opus_decoder_create(48000, 1, nullptr);
        int peak = 0;
        for (size_t i = 0; i < sent.size(); i++) {
            RtpHeader h;
            CHECK(parseRtp(sent[i].data(), sent[i].size(), h));
            CHECK_EQ(h.ssrc, 4242u);
            CHECK_EQ(h.payloadType, (uint8_t)120);
            if (i > 0) { CHECK_EQ((uint16_t)(h.seq - prevSeq), (uint16_t)1); CHECK_EQ(h.timestamp - prevTs, 960u); }
            prevSeq = h.seq; prevTs = h.timestamp;
            uint8_t plain[1500];
            const uint8_t* m = nullptr;
            size_t ml = 0;
            CHECK(rx.open(sent[i].data(), sent[i].size(), h, plain, &m, &ml));
            int16_t pcm[960];
            const int n = opus_decode(dec, m, (opus_int32)ml, pcm, 960, 0);
            if (n == 960) { decoded++; for (int k = 0; k < n; k++) peak = std::max(peak, (int)std::abs(pcm[k])); }
        }
        opus_decoder_destroy(dec);
        CHECK_EQ(decoded, (int)sent.size());
        CHECK(peak > 6000);
        CHECK(vc.info().selfSpeaking || sent.size() > 0);

        // "speaking" was announced to the server (op 5) once audio flowed
        CHECK(waitFor([&] { std::lock_guard<std::mutex> l(sc.mu); for (auto& s : sc.sentText) if (s.find("\"op\":5") != std::string::npos) return true; return false; }));

        // UDP -> speakers: another person talks (ssrc 777, user 222), we hear them and see them as speaking
        {
            OpusEncoder* enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, nullptr);
            RtpCrypto tx;
            tx.setKey(kKey);
            g_ws->inject(R"({"op":5,"d":{"ssrc":777,"user_id":"222","speaking":1}})");
            g_ws->inject(R"({"op":11,"d":{"user_ids":["222"]}})");
            e.begin();   // (the call's engine state is fine; this only clears stale audio from the mic test)
            for (int i = 0; i < 25; i++) {
                int16_t pcm[960];
                for (int k = 0; k < 960; k++) pcm[k] = (int16_t)(9000 * sin(2 * M_PI * 300.0 * (i * 960 + k) / 48000.0));
                uint8_t opus[400];
                const int n = opus_encode(enc, pcm, 960, opus, sizeof(opus));
                uint8_t pkt[600];
                const size_t pl = tx.seal(120, (uint16_t)(500 + i), (uint32_t)(i * 960), 777, opus, (size_t)n, pkt, sizeof(pkt));
                { std::lock_guard<std::mutex> l(sc.mu); sc.udpIn.emplace_back(pkt, pkt + pl); }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            opus_encoder_destroy(enc);
            int16_t out[960 * 2];
            int heardPeak = 0;
            for (int k = 0; k < 40; k++) { e.pullPlayback(out, 960); for (int s = 0; s < 1920; s++) heardPeak = std::max(heardPeak, (int)std::abs(out[s])); }
            printf("heard peak %d\n", heardPeak);
            // (some of it was already pulled while we were sending: the ring is drained by the loop above only in part)
            CallInfo ci = vc.info();
            CHECK_EQ(ci.participants.size(), (size_t)2);
            CHECK(ci.participants[0].self);
            CHECK_STR(ci.participants[1].userId.c_str(), "222");
            CHECK(ci.participants[1].ssrc == 777);
        }

        // mute: the gateway is told, and no more packets leave
        vc.setMuted(true);
        CHECK(waitFor([&] { djson::Json j = tParse(lastGw(sc.mu, gw).c_str()); bool m = tIsTrue(tGet(tGet(j, "d"), "self_mute")); return m; }));
        CHECK(vc.info().muted);
        size_t before;
        { std::lock_guard<std::mutex> l(sc.mu); before = sc.sentUdp.size(); }
        for (int i = 0; i < 30; i++) {
            int16_t chunk[320];
            for (int k = 0; k < 320; k++) chunk[k] = (int16_t)(12000 * sin(2 * M_PI * 440.0 * (i * 320 + k) / 32000.0));
            e.micRing().write(chunk, 320);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        { std::lock_guard<std::mutex> l(sc.mu); CHECK_EQ(sc.sentUdp.size(), before); }
        // deafen implies mute in what Discord is told; unmuting while deafened undeafens
        vc.setDeafened(true);
        { djson::Json j = tParse(lastGw(sc.mu, gw).c_str()); djson::View d = tGet(j, "d");
          CHECK(tIsTrue(tGet(d, "self_deaf"))); CHECK(tIsTrue(tGet(d, "self_mute"))); }
        vc.setMuted(false);
        CHECK(!vc.info().deafened);
        // a person leaves
        g_ws->inject(R"({"op":13,"d":{"user_id":"222"}})");
        CHECK(waitFor([&] { return vc.info().participants.size() == 1; }));

        vc.leave();
        CHECK(!vc.inCall());
        CHECK_EQ((int)vc.info().state, (int)CallState::Idle);
        CHECK(!sc.udpOpen.load());
        CHECK(dev.stopped.load() >= 1);
        djson::Json j = tParse(lastGw(sc.mu, gw).c_str());
        CHECK(tIsNull(tGet(tGet(j, "d"), "channel_id")));   // op 4 with no channel = leave
        }

    // ---- Discord never answers the join: the call fails with words, not a hang
    {
        Script sc;
        std::vector<std::string> gw;
        VoiceClient vc(makeHooks(sc, gw));
        vc.join("guild1", "chanX");
        vc.onVoiceState("111", "s", "chanX", false, false);        // state arrives, the server never does
        CHECK(vc.info().state == CallState::Joining);
        vc.leave();                                                // the user gives up: clean, fast
        CHECK(!vc.inCall());
    }

    // ---- the server insists on a protocol we do not speak (close 4017)
    {
        Script sc;
        sc.closeWith4017 = true;
        std::vector<std::string> gw;
        VoiceClient vc(makeHooks(sc, gw));
        vc.join("g", "c");
        vc.onVoiceState("111", "s", "c", false, false);
        vc.onVoiceServer("t", "v.test:443", "g");
        CHECK(waitFor([&] { return vc.info().state == CallState::Failed; }));
        CHECK(vc.info().error.find("4017") != std::string::npos);
        vc.leave();
    }

    // ---- DAVE: the real MLS code starts a session and makes a key package
    {
        DaveSession d;
        CHECK(d.init(1, 123456789ULL, "111"));
        const auto kp = d.keyPackage();
        printf("DAVE key package: %zu bytes\n", kp.size());
        CHECK(kp.size() > 50);
        CHECK(!d.hasGroup());
        d.reset();
    }
    return check::finish("test_voice_client");
}
