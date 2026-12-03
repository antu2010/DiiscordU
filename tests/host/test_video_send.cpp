// Sending video: packetizer <-> the receiving depacketizer on a real x264 stream, scaling, RTCP feedback, the sender (fake encoder) with
// its frame-rate throttle, keyframe requests and NACK retransmissions, and the transport crypto for RTCP.
#include "check.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "net/net_time.h"
#include "voice/rtp.h"
#include "voice/video.h"
#include "voice/video_send.h"

#include "video_test_a.inc"

using namespace video;
typedef std::vector<uint8_t> Bytes;

static std::vector<Bytes> nalsOf(const uint8_t* d, size_t n) {
    std::vector<Bytes> v;
    forEachNal(d, n, [&](const uint8_t* p, size_t k) { v.push_back(Bytes(p, p + k)); });
    return v;
}

static bool waitFor(const std::function<bool()>& f, int ms = 2000) {
    for (int i = 0; i < ms / 2; i++) { if (f()) return true; nettime::sleepMs(2); }
    return f();
}

// Fake encoder: a "frame" is an SPS + PPS + IDR (or just a slice) whose size we choose, so packet counts are predictable.
struct FakeEncoder : IEncoder {
    int opened = 0, encoded = 0, keys = 0;
    size_t sliceBytes = 3000;
    bool open(int, int, int, int, std::string*) override { opened++; return true; }
    bool encode(const Nv12& in, bool forceKey, std::vector<uint8_t>& out, bool& isKey) override {
        encoded++;
        out.clear();
        isKey = forceKey || encoded == 1;
        auto start = [&] { out.insert(out.end(), {0, 0, 0, 1}); };
        if (isKey) {
            keys++;
            start(); out.insert(out.end(), {0x67, 0x42, 0xC0, 0x1F, 0xAA, 0xBB});
            start(); out.insert(out.end(), {0x68, 0xCE, 0x3C, 0x80});
            start(); out.push_back(0x65);
        } else { start(); out.push_back(0x41); }
        for (size_t i = 0; i < sliceBytes; i++) out.push_back((uint8_t)(1 + (i * 7 + encoded) % 250));   // never 0: no start code inside
        return true;
    }
};

static Nv12 blank(std::vector<uint8_t>& buf, int w, int h, uint8_t luma) {
    buf.assign((size_t)w * h * 3 / 2, 128);
    std::fill(buf.begin(), buf.begin() + (size_t)w * h, luma);
    Nv12 f;
    f.y = buf.data(); f.uv = buf.data() + (size_t)w * h;
    f.yPitch = f.uvPitch = w; f.width = w; f.height = h;
    return f;
}

int main() {
    // ---- packetizer -> depacketizer on a real x264 stream (baseline 640x360, one keyframe)
    for (size_t maxPayload : {1100u, 400u, 1400u}) {
        std::vector<Bytes> payloads;
        std::vector<H264Depacketizer::Frame> frames;
        H264Depacketizer dp;
        uint16_t seq = 100;
        uint32_t ts = 1000;
        std::vector<std::vector<Bytes>> sent;      // the NALs per access unit, as the encoder made them
        {
            std::vector<Bytes> cur;
            for (const Bytes& n : nalsOf(kVideoA, sizeof(kVideoA))) {
                cur.push_back(n);
                const int t = n[0] & 0x1F;
                if (t == kNalSlice || t == kNalIdr) { sent.push_back(cur); cur.clear(); }
            }
        }
        CHECK(sent.size() >= 4);
        for (const auto& au : sent) {
            Bytes annexb;
            for (const Bytes& n : au) { annexb.insert(annexb.end(), {0, 0, 0, 1}); annexb.insert(annexb.end(), n.begin(), n.end()); }
            std::vector<std::vector<uint8_t>> pl;
            packetizeH264(annexb.data(), annexb.size(), maxPayload, pl);
            CHECK(!pl.empty());
            for (const auto& p : pl) CHECK(p.size() <= maxPayload);
            for (size_t i = 0; i < pl.size(); i++) dp.push(seq++, ts, i + 1 == pl.size(), pl[i].data(), pl[i].size(), frames);
            ts += 3750;
        }
        CHECK_EQ(frames.size(), sent.size());
        CHECK(!frames.empty() && frames[0].key);
        for (size_t i = 0; i < frames.size() && i < sent.size(); i++) {
            const std::vector<Bytes> got = nalsOf(frames[i].annexb.data(), frames[i].annexb.size());
            CHECK(got == sent[i]);                    // every NAL came back byte for byte
        }
        CHECK_EQ(dp.stats().lostPackets, 0u);
    }
    {   // SPS + PPS share one STAP-A; a small NAL is one single-NAL packet; a large one is FU-A with S and E marked
        Bytes au = {0, 0, 0, 1, 0x67, 1, 2, 3, 0, 0, 0, 1, 0x68, 4, 5, 0, 0, 0, 1, 0x65};
        for (int i = 0; i < 2500; i++) au.push_back((uint8_t)(1 + i % 200));
        std::vector<std::vector<uint8_t>> pl;
        packetizeH264(au.data(), au.size(), 1000, pl);
        CHECK_EQ(pl.size(), 4u);                      // STAP-A + 3 fragments
        CHECK_EQ(pl[0][0] & 0x1F, kNalStapA);
        CHECK_EQ(pl[0].size(), (size_t)(1 + 2 + 4 + 2 + 3));
        CHECK_EQ(pl[1][0] & 0x1F, kNalFuA);
        CHECK_EQ(pl[1][1], 0x85);                     // start, type 5
        CHECK_EQ(pl[2][1], 0x05);
        CHECK_EQ(pl[3][1], 0x45);                     // end, type 5
        CHECK_EQ(pl[1][0] & 0x60, 0x60 & 0x65);       // the NRI of the IDR NAL is kept
    }

    // ---- scaling
    {
        Bytes b;
        Nv12 f = blank(b, 640, 480, 200);
        Bytes dst;
        scaleNv12(f, 320, 240, dst);
        CHECK_EQ(dst.size(), (size_t)320 * 240 * 3 / 2);
        CHECK_EQ(dst[0], 200); CHECK_EQ(dst[320 * 240 - 1], 200);
        CHECK_EQ(dst[320 * 240], 128);                // chroma untouched by the luma value
        // a pitch wider than the picture (the camera's 768) and a pattern: left half 0, right half 255 -> still split down the middle
        Bytes wide((size_t)768 * 480 * 3 / 2, 128);
        for (int y = 0; y < 480; y++) for (int x = 0; x < 640; x++) wide[(size_t)y * 768 + x] = x < 320 ? 0 : 255;
        Nv12 g; g.y = wide.data(); g.uv = wide.data() + (size_t)768 * 480; g.yPitch = g.uvPitch = 768; g.width = 640; g.height = 480;
        scaleNv12(g, 160, 120, dst);
        CHECK_EQ(dst[0], 0); CHECK_EQ(dst[79], 0); CHECK_EQ(dst[80], 255); CHECK_EQ(dst[159], 255);
    }

    // ---- RTCP
    {
        auto put = [](Bytes& b, uint32_t v) { for (int i = 3; i >= 0; i--) b.push_back((uint8_t)(v >> (8 * i))); };
        Bytes pkt;
        // receiver report (no blocks), then a PLI about our video ssrc 7001, then a NACK about 7001 for 500 and 502, 517 (blp bit 0 = 501...)
        pkt.insert(pkt.end(), {0x80, 201, 0, 1}); put(pkt, 99);
        pkt.insert(pkt.end(), {0x81, 206, 0, 2}); put(pkt, 99); put(pkt, 7001);
        pkt.insert(pkt.end(), {0x81, 205, 0, 3}); put(pkt, 99); put(pkt, 7001);
        pkt.push_back(500 >> 8); pkt.push_back(500 & 255); pkt.push_back(0); pkt.push_back(0x02);   // pid 500, blp bit 1 -> 502
        RtcpFeedback fb;
        parseRtcpFeedback(pkt.data(), pkt.size(), 7001, fb);
        CHECK(fb.pli);
        CHECK_EQ(fb.nacks.size(), 2u);
        CHECK(fb.nacks.size() == 2 && fb.nacks[0] == 500 && fb.nacks[1] == 502);
        RtcpFeedback other;
        parseRtcpFeedback(pkt.data(), pkt.size(), 1234, other);   // about somebody else's stream
        CHECK(!other.any());
        RtcpFeedback junk;
        parseRtcpFeedback(pkt.data(), 5, 7001, junk);
        CHECK(!junk.any());

        uint8_t sr[28];
        CHECK_EQ(buildSenderReport(0x01020304, 1500000, 90000, 10, 5000, sr), 28u);
        CHECK_EQ(sr[0], 0x80); CHECK_EQ(sr[1], 200); CHECK_EQ(sr[3], 6);
        CHECK_EQ(sr[4], 1); CHECK_EQ(sr[7], 4);
        CHECK_EQ(sr[16], 0); CHECK_EQ(sr[18], 0x5F); CHECK_EQ(sr[19], 0x90);     // 90000 = 0x15F90
    }

    // ---- RTCP over the transport crypto: what sealRtcp makes, openRtcp reads (and refuses once a byte is changed)
    {
        voice::RtpCrypto c;
        uint8_t key[32];
        for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
        CHECK(c.setKey(key));
        uint8_t sr[28], sealed[128], plain[128];
        buildSenderReport(42, 123456, 777, 3, 99, sr);
        const size_t n = c.sealRtcp(sr, sizeof(sr), sealed, sizeof(sealed));
        CHECK_EQ(n, (size_t)(28 + 16 + 4));
        CHECK_EQ(c.openRtcp(sealed, n, plain), (size_t)28);
        CHECK(memcmp(plain, sr, 28) == 0);
        sealed[20] ^= 1;
        CHECK_EQ(c.openRtcp(sealed, n, plain), 0u);
        CHECK_EQ(c.openRtcp(sealed, 10, plain), 0u);
    }

    // ---- the sender
    {
        FakeEncoder* fe = nullptr;
        VideoSender::Config cfg;
        cfg.width = 320; cfg.height = 240; cfg.fps = 24;
        cfg.maxPayload = 1000;
        cfg.encoder = [&] { auto e = std::unique_ptr<FakeEncoder>(new FakeEncoder()); fe = e.get(); return std::unique_ptr<IEncoder>(std::move(e)); };
        int encrypted = 0;
        cfg.encrypt = [&](const uint8_t* in, size_t n, std::vector<uint8_t>& out) { encrypted++; out.assign(in, in + n); return true; };
        VideoSender vs(cfg);
        std::string err;
        CHECK(vs.start(&err));
        Bytes buf;
        Nv12 f = blank(buf, 640, 480, 90);          // bigger than the target: the sender scales it

        // 30 pictures a second in, 24 out (the throttle), over one second
        int64_t t = 1000;
        for (int i = 0; i < 30; i++, t += 33) { vs.submit(f, t); nettime::sleepMs(3); }
        CHECK(waitFor([&] { return vs.stats().framesEncoded >= 20; }));
        const auto st = vs.stats();
        CHECK(st.framesEncoded >= 20 && st.framesEncoded <= 25);
        CHECK(st.keyframes >= 1);
        CHECK_EQ(st.encodeErrors, 0u);

        // packets: sequence numbers count up without gaps, the marker closes each frame, the first frame starts with a STAP-A
        SendPacket p, prev;
        int markers = 0, got = 0;
        bool first = true, contiguous = true;
        while (vs.pop(p)) {
            if (first) { CHECK_EQ(p.payload[0] & 0x1F, kNalStapA); first = false; }
            if (got > 0 && p.seq != (uint16_t)(prev.seq + 1)) contiguous = false;
            if (got > 0 && p.timestamp < prev.timestamp) contiguous = false;
            if (p.marker) markers++;
            prev = p;
            got++;
        }
        CHECK(contiguous);
        CHECK_EQ((uint64_t)markers, st.framesEncoded);
        CHECK_EQ((uint64_t)got, st.packets);
        CHECK(encrypted == (int)st.framesEncoded);

        // a keyframe request makes the next frame an IDR
        const int keysBefore = fe->keys;
        vs.requestKeyframe();
        t += 100;
        vs.submit(f, t);
        CHECK(waitFor([&] { return fe->keys > keysBefore; }));
        while (vs.pop(p)) {}

        // a NACK for a packet still in the history comes back as an RTX packet: original sequence number first, then the same payload
        const uint16_t want = prev.seq;               // the last packet sent
        vs.onNack({want});
        CHECK(vs.pop(p));
        CHECK(p.rtx);
        CHECK_EQ(p.payload.size(), prev.payload.size() + 2);
        CHECK_EQ((p.payload[0] << 8) | p.payload[1], (int)want);
        CHECK(memcmp(p.payload.data() + 2, prev.payload.data(), prev.payload.size()) == 0);
        CHECK_EQ(p.timestamp, prev.timestamp);
        CHECK_EQ(vs.stats().retransmitted, 1u);
        // one that is no longer in the history cannot be answered: counted, and a keyframe is wanted instead
        vs.onNack({(uint16_t)(want + 5000)});
        CHECK(!vs.pop(p));
        CHECK_EQ(vs.stats().nacksUnanswered, 1u);
        vs.stop();
    }
    {   // no key yet (DAVE not ready): frames are dropped, nothing is sent, and it asks for a keyframe once it can
        VideoSender::Config cfg;
        cfg.fps = 24;
        cfg.encoder = [] { return std::unique_ptr<IEncoder>(new FakeEncoder()); };
        bool ready = false;
        cfg.encrypt = [&](const uint8_t* in, size_t n, std::vector<uint8_t>& out) { if (!ready) return false; out.assign(in, in + n); return true; };
        VideoSender vs(cfg);
        CHECK(vs.start(nullptr));
        Bytes buf;
        Nv12 f = blank(buf, 320, 240, 50);
        vs.submit(f, 5000);
        CHECK(waitFor([&] { return vs.stats().encryptFailures >= 1; }));
        SendPacket p;
        CHECK(!vs.pop(p));
        ready = true;
        vs.submit(f, 5100);
        CHECK(waitFor([&] { return vs.stats().packets > 0; }));
        CHECK(vs.pop(p));
        CHECK_EQ(p.payload[0] & 0x1F, kNalStapA);     // and it is a keyframe again, SPS first
        vs.stop();
    }
    {   // an encoder that will not open: start() succeeds (it opens on its thread) but nothing is ever produced, and it says so
        VideoSender::Config cfg;
        std::string logged;
        struct Bad : IEncoder {
            bool open(int, int, int, int, std::string* e) override { if (e) *e = "no memory"; return false; }
            bool encode(const Nv12&, bool, std::vector<uint8_t>&, bool&) override { return false; }
        };
        cfg.encoder = [] { return std::unique_ptr<IEncoder>(new Bad()); };
        cfg.log = [&](const std::string& s) { logged = s; };
        VideoSender vs(cfg);
        CHECK(vs.start(nullptr));
        CHECK(waitFor([&] { return logged.find("no memory") != std::string::npos; }));
        vs.stop();
        VideoSender none{VideoSender::Config()};
        std::string e;
        CHECK(!none.start(&e));
    }
    return check::finish("test_video_send");
}
