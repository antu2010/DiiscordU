// Receiving video: SPS parsing, RTP (RFC 6184) -> whole frames with real x264 streams, loss / reordering handling, NV12 -> RGBA,
// and the Receiver (decode thread, backlog, keyframe requests) with a fake decoder.
#include <chrono>
#include <thread>
#include "check.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "net/net_time.h"
#include "voice/video.h"

#include "video_test_a.inc"   // baseline 640x360, 8 frames, one keyframe, SPS/PPS repeated
#include "video_test_b.inc"   // High 854x480 (cropped from 864x480), 3 frames

using namespace video;

typedef std::vector<uint8_t> Bytes;
struct Nal { Bytes b; };

static std::vector<Bytes> nalsOf(const uint8_t* d, size_t n) {
    std::vector<Bytes> v;
    forEachNal(d, n, [&](const uint8_t* p, size_t k) { v.push_back(Bytes(p, p + k)); });
    return v;
}

// Access units of a stream: everything up to and including each slice NAL.
static std::vector<std::vector<Bytes>> accessUnits(const uint8_t* d, size_t n) {
    std::vector<std::vector<Bytes>> aus;
    std::vector<Bytes> cur;
    for (Bytes& nal : nalsOf(d, n)) {
        const int t = nal[0] & 0x1F;
        cur.push_back(nal);
        if (t == 1 || t == 5) { aus.push_back(cur); cur.clear(); }
    }
    return aus;
}

struct Pkt { uint16_t seq; uint32_t ts; bool marker; Bytes payload; int type; };

// What a WebRTC sender does: SPS+PPS together in a STAP-A, big NALs as FU-A, the rest as single NAL packets, marker on the last.
static std::vector<Pkt> packetize(const std::vector<std::vector<Bytes>>& aus, uint16_t& seq, uint32_t& ts, size_t mtu, bool stap = true) {
    std::vector<Pkt> out;
    for (const auto& au : aus) {
        std::vector<Pkt> pk;
        for (size_t i = 0; i < au.size(); i++) {
            const Bytes& nal = au[i];
            const int t = nal[0] & 0x1F;
            if (stap && t == 7 && i + 1 < au.size() && (au[i + 1][0] & 0x1F) == 8 && nal.size() + au[i + 1].size() + 5 <= mtu) {
                Bytes p = {(uint8_t)(24 | (nal[0] & 0xE0))};
                for (const Bytes* x : {&nal, &au[i + 1]}) { p.push_back((uint8_t)(x->size() >> 8)); p.push_back((uint8_t)x->size()); p.insert(p.end(), x->begin(), x->end()); }
                pk.push_back({0, 0, false, p, 24});
                i++;
            } else if (nal.size() <= mtu) {
                pk.push_back({0, 0, false, nal, t});
            } else {
                size_t off = 1;
                while (off < nal.size()) {
                    const size_t take = std::min(mtu - 2, nal.size() - off);
                    Bytes p = {(uint8_t)(28 | (nal[0] & 0xE0)), (uint8_t)((off == 1 ? 0x80 : 0) | (off + take == nal.size() ? 0x40 : 0) | t)};
                    p.insert(p.end(), nal.begin() + (long)off, nal.begin() + (long)(off + take));
                    pk.push_back({0, 0, false, p, 28});
                    off += take;
                }
            }
        }
        for (size_t i = 0; i < pk.size(); i++) { pk[i].seq = seq++; pk[i].ts = ts; pk[i].marker = i + 1 == pk.size(); }
        ts += 6000;
        out.insert(out.end(), pk.begin(), pk.end());
    }
    return out;
}

static int64_t g_now = 1000;   // the test clock: every packet arrives 10 ms after the one before
static size_t feed(H264Depacketizer& d, const std::vector<Pkt>& pk, std::vector<H264Depacketizer::Frame>& frames) {
    size_t n = 0;
    for (const Pkt& p : pk) { g_now += 10; n += d.push(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size(), g_now, frames); }
    return n;
}

static bool sameNals(const std::vector<Bytes>& want, const Bytes& annexb) {
    const auto got = nalsOf(annexb.data(), annexb.size());
    return got == want;
}

// A decoder that "decodes" to a flat picture of the size it was opened with.
struct FakeDecoder : IDecoder {
    int w = 0, h = 0;
    int* opens; int* decodes; int delayMs; bool failOpen; bool failDecode;
    std::vector<uint8_t> y, uv;
    FakeDecoder(int* o, int* d, int delay, bool fo, bool fd) : opens(o), decodes(d), delayMs(delay), failOpen(fo), failDecode(fd) {}
    bool open(int width, int height, std::string* err) override {
        (*opens)++;
        if (failOpen) { if (err) *err = "decoder busy"; return false; }
        w = width; h = height;
        y.assign((size_t)w * h, 180);
        uv.assign((size_t)w * h / 2, 128);
        return true;
    }
    bool decode(const uint8_t* annexb, size_t n, Nv12& out) override {
        (*decodes)++;
        if (delayMs) nettime::sleepMs(delayMs);
        if (failDecode || n < 8) return false;
        out.y = y.data(); out.uv = uv.data(); out.yPitch = w; out.uvPitch = w; out.width = w; out.height = h;
        return true;
    }
};

static bool waitFor(const std::function<bool()>& f, int ms = 3000) {
    const int64_t end = nettime::nowMs() + ms;
    while (nettime::nowMs() < end) { if (f()) return true; nettime::sleepMs(5); }
    return f();
}

int main() {
    // ---- SPS
    {
        SpsInfo s;
        const auto na = nalsOf(kVideoA, sizeof(kVideoA));
        CHECK((na[0][0] & 0x1F) == 7);
        CHECK(parseSps(na[0].data(), na[0].size(), s));
        CHECK_EQ(s.width, 640);
        CHECK_EQ(s.height, 360);                    // 368 coded, cropped
        CHECK_EQ(s.profile, 66);
        CHECK(s.frameMbsOnly);
        const auto nb = nalsOf(kVideoB, sizeof(kVideoB));
        CHECK(parseSps(nb[0].data(), nb[0].size(), s));
        CHECK_EQ(s.width, 854);                     // 864 coded, cropped
        CHECK_EQ(s.height, 480);
        CHECK_EQ(s.profile, 100);
        const uint8_t junk[] = {0x67, 0x42};
        CHECK(!parseSps(junk, sizeof(junk), s));
        const uint8_t notSps[] = {0x68, 0xCE, 0x3C, 0x80, 0, 0, 0};
        CHECK(!parseSps(notSps, sizeof(notSps), s));
        Bytes cut(na[0].begin(), na[0].begin() + 6);                  // cut off inside the fields
        CHECK(!parseSps(cut.data(), cut.size(), s) || s.ok);          // must not crash; either answer is fine
    }
    // ---- level clamp: Discord announces level 5.2, the console's decoder is sized for 4.2
    {
        Bytes au = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x34, 0xac, 0x2b, 0x20, 0x0a, 0x00, 0xb7, 0x60, 0x22, 0x00, 0x00, 0x07, 0xd0,
                    0, 0, 0, 1, 0x68, 0xee, 0x3c, 0x80, 0, 0, 0, 1, 0x65, 0x88, 0x84, 0x00};
        const Bytes orig = au;
        CHECK_EQ(clampSpsLevel(au.data(), au.size(), 0), 0);               // 0 = leave alone
        CHECK(au == orig);
        CHECK_EQ(clampSpsLevel(au.data(), au.size(), 42), 52);
        CHECK_EQ(au[7], 42);
        for (size_t i = 0; i < au.size(); i++) if (i != 7) CHECK_EQ(au[i], orig[i]);   // nothing but the level byte moved
        CHECK_EQ(clampSpsLevel(au.data(), au.size(), 42), 0);              // already fine
        SpsInfo s;
        const auto ns = nalsOf(au.data(), au.size());
        CHECK(parseSps(ns[0].data(), ns[0].size(), s));
        CHECK_EQ(s.level, 42);
        CHECK_EQ(s.width, 1280);
        CHECK_EQ(s.height, 720);
        const auto nb = nalsOf(kVideoB, sizeof(kVideoB));                  // a real stream below the limit is untouched
        Bytes b(kVideoB, kVideoB + sizeof(kVideoB));
        CHECK_EQ(clampSpsLevel(b.data(), b.size(), 52), 0);
        (void)nb;
    }
    // ---- NAL walking
    {
        const auto na = nalsOf(kVideoA, sizeof(kVideoA));
        CHECK(na.size() >= 10);
        CHECK(containsNalType(kVideoA, sizeof(kVideoA), 5));
        CHECK(containsNalType(kVideoA, sizeof(kVideoA), 1));
        CHECK(!containsNalType(kVideoA, sizeof(kVideoA), 12));
        const uint8_t mixed[] = {0, 0, 1, 0x67, 1, 2, 0, 0, 0, 1, 0x68, 3, 0, 0, 0, 0, 1, 0x65, 9};
        const auto m = nalsOf(mixed, sizeof(mixed));
        CHECK_EQ(m.size(), (size_t)3);
        CHECK_EQ(m[0].size(), (size_t)3);
        CHECK_EQ(m[1].size(), (size_t)2);              // the zero bytes before the next start code are not part of it
        CHECK_EQ(m[2][0], 0x65);
        CHECK_EQ(nalsOf(mixed, 0).size(), (size_t)0);
    }
    // ---- depacketizer: a real stream through every kind of packet
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        CHECK(aus.size() >= 6);
        uint16_t seq = 1000;
        uint32_t ts = 90000;
        const auto pk = packetize(aus, seq, ts, 1200);
        bool sawStap = false, sawFu = false, sawSingle = false;
        for (const Pkt& p : pk) { sawStap |= p.type == 24; sawFu |= p.type == 28; sawSingle |= p.type < 24; }
        CHECK(sawStap && sawFu && sawSingle);
        H264Depacketizer d;
        CHECK(d.wantsKeyframe());
        std::vector<H264Depacketizer::Frame> frames;
        CHECK_EQ(feed(d, pk, frames), aus.size());
        CHECK(!d.wantsKeyframe());
        for (size_t i = 0; i < aus.size(); i++) {
            CHECK(sameNals(aus[i], frames[i].annexb));
            CHECK_EQ(frames[i].key, i == 0);
            CHECK_EQ(frames[i].timestamp, (uint32_t)(90000 + 6000 * i));
        }
        CHECK_EQ(d.stats().lostPackets, (uint64_t)0);
        CHECK_EQ(d.stats().droppedFrames, (uint64_t)0);
        CHECK_EQ(d.stats().keyframes, (uint64_t)1);
        // every frame starts with a start code, and the keyframe begins with the parameter sets
        CHECK_EQ(frames[0].annexb[3], 1);
        CHECK_EQ(frames[0].annexb[4] & 0x1F, 7);

        // small MTU: many more FU-A fragments, the same frames
        seq = 65500;                                   // and the sequence number wraps around in the middle
        ts = 0;
        const auto pk2 = packetize(aus, seq, ts, 300);
        CHECK(pk2.size() > pk.size() * 3);
        H264Depacketizer d2;
        std::vector<H264Depacketizer::Frame> f2;
        CHECK_EQ(feed(d2, pk2, f2), aus.size());
        for (size_t i = 0; i < aus.size(); i++) CHECK(sameNals(aus[i], f2[i].annexb));
        // no STAP-A: SPS and PPS as single NAL packets
        seq = 0; ts = 0;
        const auto pk3 = packetize(aus, seq, ts, 1200, false);
        H264Depacketizer d3;
        std::vector<H264Depacketizer::Frame> f3;
        CHECK_EQ(feed(d3, pk3, f3), aus.size());
        CHECK(sameNals(aus[0], f3[0].annexb));
    }
    // ---- reordering and duplicates
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 500;
        uint32_t ts = 0;
        auto pk = packetize(aus, seq, ts, 400);
        std::swap(pk[4], pk[5]);                       // two packets of the keyframe swapped
        std::swap(pk[20], pk[22]);
        pk.insert(pk.begin() + 30, pk[29]);            // a duplicate
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        CHECK_EQ(feed(d, pk, frames), aus.size());
        for (size_t i = 0; i < aus.size(); i++) CHECK(sameNals(aus[i], frames[i].annexb));
        CHECK(d.stats().reordered >= 2);
        CHECK(d.stats().late >= 1);
        CHECK_EQ(d.stats().lostPackets, (uint64_t)0);
        CHECK_EQ(d.stats().droppedFrames, (uint64_t)0);
    }
    // ---- loss: a missing fragment costs that frame, everything after waits for the next keyframe
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 10;
        uint32_t ts = 0;
        auto pk = packetize(aus, seq, ts, 300);
        pk.erase(pk.begin() + 6);                      // a fragment from inside the keyframe
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        feed(d, pk, frames);
        CHECK_EQ(frames.size(), (size_t)0);            // the keyframe is lost and delta frames are held back
        CHECK(d.wantsKeyframe());
        CHECK(d.stats().lostPackets >= 1);
        CHECK(d.stats().droppedFrames >= 1);
        // the sender answers with a keyframe: the same stream again, from its start
        uint32_t ts2 = 500000;
        const auto again = packetize(aus, seq, ts2, 300);
        feed(d, again, frames);
        CHECK(frames.size() >= aus.size() - 1);
        CHECK(frames[0].key);
        CHECK(!d.wantsKeyframe());
    }
    // ---- a frame whose marker packet never came
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 0;
        uint32_t ts = 0;
        auto pk = packetize(aus, seq, ts, 1200);
        size_t at = 0;
        for (size_t i = 0; i < pk.size(); i++) if (pk[i].marker && pk[i].ts == 6000) at = i;   // the second frame's last packet
        pk[at].marker = false;
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        feed(d, pk, frames);
        CHECK(d.stats().droppedFrames >= 1);
        CHECK(d.wantsKeyframe());
    }
    // ---- a keyframe that comes without its SPS / PPS gets the remembered ones put in front
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 0;
        uint32_t ts = 0;
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        feed(d, packetize({aus[0]}, seq, ts, 1200), frames);
        CHECK_EQ(frames.size(), (size_t)1);
        std::vector<Bytes> bare;
        for (const Bytes& n : aus[0]) if ((n[0] & 0x1F) == 5) bare.push_back(n);
        CHECK_EQ(bare.size(), (size_t)1);
        feed(d, packetize({bare}, seq, ts, 1200), frames);
        CHECK_EQ(frames.size(), (size_t)2);
        CHECK(frames[1].key);
        const auto got = nalsOf(frames[1].annexb.data(), frames[1].annexb.size());
        CHECK_EQ(got.size(), (size_t)3);
        CHECK_EQ(got[0][0] & 0x1F, 7);
        CHECK_EQ(got[1][0] & 0x1F, 8);
        CHECK_EQ(got[2][0] & 0x1F, 5);
    }
    // ---- junk packets never crash it
    {
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        const uint8_t one[] = {0x1C};                  // FU-A header cut short
        d.push(1, 0, true, one, 1, frames);
        const uint8_t stap[] = {0x18, 0xFF, 0xFF, 1};  // STAP-A claiming 65535 bytes
        d.push(2, 0, true, stap, sizeof(stap), frames);
        const uint8_t weird[] = {0x1A, 1, 2, 3};       // MTAP / unsupported type
        d.push(3, 0, true, weird, sizeof(weird), frames);
        d.push(4, 0, true, nullptr, 0, frames);
        CHECK_EQ(frames.size(), (size_t)0);
        CHECK(d.stats().ignored >= 2);
    }

    // ---- loss recovery: NACKs, retransmissions, giving up
    {
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 3000;
        uint32_t ts = 0;
        auto pk = packetize(aus, seq, ts, 300);
        const Pkt gone = pk[6];                                  // one fragment of the keyframe goes missing
        pk.erase(pk.begin() + 6);
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        int64_t now = 5000;
        for (size_t i = 0; i < pk.size() && i < 12; i++) { now += 5; d.push(pk[i].seq, pk[i].ts, pk[i].marker, pk[i].payload.data(), pk[i].payload.size(), now, frames); }
        std::vector<uint16_t> nk;
        d.collectNacks(now, nk);
        CHECK_EQ(nk.size(), (size_t)1);                          // exactly the missing one
        CHECK_EQ(nk[0], gone.seq);
        nk.clear();
        d.collectNacks(now + 10, nk);
        CHECK(nk.empty());                                       // not again at once
        d.collectNacks(now + 60, nk);
        CHECK_EQ(nk.size(), (size_t)1);                          // but after the retry interval, yes
        // the retransmission arrives (as RTX would deliver it): the frame completes, nothing was lost
        now += 80;
        d.push(gone.seq, gone.ts, gone.marker, gone.payload.data(), gone.payload.size(), now, frames);
        for (size_t i = 12; i < pk.size(); i++) { now += 5; d.push(pk[i].seq, pk[i].ts, pk[i].marker, pk[i].payload.data(), pk[i].payload.size(), now, frames); }
        CHECK_EQ(frames.size(), aus.size());
        CHECK(sameNals(aus[0], frames[0].annexb));
        CHECK_EQ(d.stats().lostPackets, (uint64_t)0);
        CHECK_EQ(d.stats().droppedFrames, (uint64_t)0);
        CHECK_EQ(d.stats().recovered, (uint64_t)1);
        CHECK(!d.wantsKeyframe());
        nk.clear();
        d.collectNacks(now + 1000, nk);
        CHECK(nk.empty());                                       // nothing missing any more
    }
    {   // a gap that is never filled is given up on after the timeout, even if nothing new arrives
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        uint16_t seq = 10;
        uint32_t ts = 0;
        auto pk = packetize(aus, seq, ts, 300);
        pk.erase(pk.begin() + 6);
        H264Depacketizer d;
        std::vector<H264Depacketizer::Frame> frames;
        int64_t now = 100;
        for (size_t i = 0; i < 12; i++) { now += 5; d.push(pk[i].seq, pk[i].ts, pk[i].marker, pk[i].payload.data(), pk[i].payload.size(), now, frames); }
        CHECK_EQ(d.stats().lostPackets, (uint64_t)0);            // still waiting
        d.poll(now + 100, frames);
        CHECK_EQ(d.stats().lostPackets, (uint64_t)0);
        d.poll(now + 400, frames);                               // 300 ms have passed
        CHECK(d.stats().lostPackets >= 1);
        CHECK(d.wantsKeyframe());
        std::vector<uint16_t> nk;
        d.collectNacks(now + 500, nk);
        CHECK(nk.empty());                                       // no more asking for what was given up
        CHECK_EQ(frames.size(), (size_t)0);
        // five tries and no more
        H264Depacketizer d2;
        int64_t t2 = 100;
        for (size_t i = 0; i < 12; i++) { t2 += 5; d2.push(pk[i].seq, pk[i].ts, pk[i].marker, pk[i].payload.data(), pk[i].payload.size(), t2, frames); }
        int asked = 0;
        for (int k = 0; k < 20; k++) { std::vector<uint16_t> n2; d2.collectNacks(t2 + k * 45, n2); asked += (int)n2.size(); }
        CHECK_EQ(asked, H264Depacketizer::kNackTries);
    }
    {   // the Receiver: the missing packet comes back as an RTX packet (payload = original sequence number + original payload)
        const auto aus = accessUnits(kVideoA, sizeof(kVideoA));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, false, false)); };
        Receiver rx(cfg);
        rx.start();
        uint16_t seq = 500;
        uint32_t ts = 0;
        auto pk = packetize({aus[0]}, seq, ts, 300);
        const Pkt gone = pk[5];
        pk.erase(pk.begin() + 5);
        for (const Pkt& p : pk) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        std::vector<uint16_t> asked;
        CHECK(waitFor([&] { rx.takeNacks(asked); return !asked.empty(); }));
        CHECK_EQ(asked[0], gone.seq);
        CHECK_EQ(rx.stats().decoded, (uint64_t)0);               // the keyframe is incomplete
        Bytes rtx = {(uint8_t)(gone.seq >> 8), (uint8_t)gone.seq};
        rtx.insert(rtx.end(), gone.payload.begin(), gone.payload.end());
        rx.onRtx(gone.ts, gone.marker, rtx.data(), rtx.size());
        CHECK(waitFor([&] { return rx.stats().decoded >= 1; }));
        CHECK_EQ(rx.stats().rtxPackets, (uint64_t)1);
        CHECK_EQ(rx.stats().rtp.recovered, (uint64_t)1);
        rx.onRtx(0, true, rtx.data(), 2);                        // junk RTX packets are ignored
        rx.stop();
    }

    // ---- NV12 -> RGBA
    {
        Picture pic;
        // 4x4: Y plane then UV plane; every picture here is tiny but exercises indexing
        std::vector<uint8_t> y(16), uv(8);
        for (int i = 0; i < 16; i++) y[(size_t)i] = (uint8_t)(16 + i * 10);
        for (int i = 0; i < 4; i++) { uv[(size_t)i * 2] = 128; uv[(size_t)i * 2 + 1] = 128; }
        Nv12 in;
        in.y = y.data(); in.uv = uv.data(); in.yPitch = 4; in.uvPitch = 4; in.width = 4; in.height = 4;
        nv12ToRgba(in, 1, pic);
        CHECK_EQ(pic.width, 4);
        CHECK_EQ(pic.height, 4);
        CHECK_EQ(pic.rgba.size(), (size_t)64);
        CHECK_EQ(pic.rgba[0], 0);                                // Y = 16 -> black
        CHECK_EQ(pic.rgba[3], 255);
        CHECK_EQ(pic.rgba[0], pic.rgba[1]);                      // grey: R = G = B
        CHECK_EQ(pic.rgba[1], pic.rgba[2]);
        CHECK(pic.rgba[4 * 15] > pic.rgba[4 * 14]);              // brighter as Y grows
        nv12ToRgba(in, 2, pic);                                  // every second pixel: (0,0) (2,0) (0,2) (2,2)
        CHECK_EQ(pic.width, 2);
        CHECK_EQ(pic.height, 2);
        CHECK_NEAR(pic.rgba[4], (16 + 2 * 10 - 16) * 298 / 256, 3);
        CHECK_NEAR(pic.rgba[4 * 3], (16 + 10 * 10 - 16) * 298 / 256, 3);

        // colours: white, and red in BT.601 (SD) and BT.709 (HD)
        std::vector<uint8_t> yw(4, 235), uvw = {128, 128};
        Nv12 w; w.y = yw.data(); w.uv = uvw.data(); w.yPitch = 2; w.uvPitch = 2; w.width = 2; w.height = 2;
        nv12ToRgba(w, 1, pic);
        CHECK_NEAR(pic.rgba[0], 255, 1); CHECK_NEAR(pic.rgba[1], 255, 1); CHECK_NEAR(pic.rgba[2], 255, 1);
        std::vector<uint8_t> yr(4, 81), uvr = {90, 240};
        Nv12 r; r.y = yr.data(); r.uv = uvr.data(); r.yPitch = 2; r.uvPitch = 2; r.width = 2; r.height = 2;
        nv12ToRgba(r, 1, pic);
        CHECK(pic.rgba[0] > 245 && pic.rgba[1] < 12 && pic.rgba[2] < 12);
        CHECK_EQ(chooseScale(640, 640), 1);
        CHECK_EQ(chooseScale(1280, 640), 2);
        CHECK_EQ(chooseScale(1920, 640), 3);
        CHECK_EQ(chooseScale(854, 640), 2);
        CHECK_EQ(chooseScale(100, 0), 1);

        // a pitch wider than the picture (the console's decoder pads to 256) must be honoured
        std::vector<uint8_t> yp(256 * 16, 16), uvp(256 * 8, 128);
        for (int row = 0; row < 16; row++) for (int col = 0; col < 10; col++) yp[(size_t)row * 256 + col] = 235;
        Nv12 p; p.y = yp.data(); p.uv = uvp.data(); p.yPitch = 256; p.uvPitch = 256; p.width = 10; p.height = 16;
        nv12ToRgba(p, 1, pic);
        CHECK_EQ(pic.width, 10);
        CHECK_NEAR(pic.rgba[(size_t)(5 * 10 + 9) * 4], 255, 1);   // all of the 10 columns are the bright part
    }
    // ---- Receiver: decode thread, scaling, keyframe requests, backlog, failures
    {
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        const auto ausB = accessUnits(kVideoB, sizeof(kVideoB));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, false, false)); };
        int decrypted = 0;
        cfg.decrypt = [&](const uint8_t* in, size_t n, std::vector<uint8_t>& out) { decrypted++; out.assign(in, in + n); return true; };
        Receiver rx(cfg);
        CHECK(rx.start());
        CHECK(rx.wantsKeyframe(1000));                           // nothing has arrived: ask for one
        CHECK(!rx.wantsKeyframe(1500));                          // ... but not again at once
        CHECK(rx.wantsKeyframe(3500));
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize(ausA, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx.stats().decoded >= ausA.size(); }));
        CHECK_EQ(opens, 1);
        CHECK_EQ(decrypted, (int)ausA.size());
        Picture pic;
        CHECK(rx.takePicture(pic));
        CHECK_EQ(pic.width, 640);                                // max width 640: not shrunk
        CHECK_EQ(pic.height, 360);
        CHECK_EQ(pic.rgba.size(), (size_t)640 * 360 * 4);
        CHECK(pic.rgba[0] > 150);                                // Y = 180 -> light grey
        CHECK(!rx.takePicture(pic));                             // nothing newer
        CHECK(!rx.wantsKeyframe(10000));                         // it has a picture now
        CHECK_EQ(rx.status(), std::string());
        CHECK_EQ(rx.stats().width, 640);
        // a bigger picture from the sender (it switched layer): the decoder is reopened, the picture shrunk by 2
        for (const Pkt& p : packetize(ausB, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx.stats().decoded >= ausA.size() + ausB.size(); }));
        CHECK_EQ(opens, 2);
        CHECK(rx.takePicture(pic));
        CHECK_EQ(pic.width, 427);
        CHECK_EQ(pic.height, 240);
        rx.stop();
        rx.stop();                                               // twice is fine
    }
    {   // more packets than the receiver thread can take in one go: the backlog is dropped and the stream restarts at a keyframe
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, false, false)); };
        cfg.maxPackets = 40;
        Receiver rx(cfg);
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize(ausA, seq, ts, 300)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());   // before the thread runs: the queue fills up
        rx.start();
        CHECK(waitFor([&] { return rx.stats().droppedBacklog >= 1; }));
        CHECK(rx.wantsKeyframe(100000));                         // so the sender is asked for a fresh start
        nettime::sleepMs(100);
        const uint64_t before = rx.stats().decoded;
        for (const Pkt& p : packetize(ausA, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx.stats().decoded > before; }));
        rx.stop();
    }
    {   // playout: frames that arrive in one burst are held for the cushion, then decoded; switching it off releases them at once
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, false, false)); };
        cfg.playoutMs = 400;
        Receiver rx(cfg);
        CHECK(rx.start());
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize(ausA, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK_EQ(rx.stats().decoded, (uint64_t)0);                    // still held
        CHECK(waitFor([&] { return rx.stats().decoded >= ausA.size(); }));   // played out after the cushion
        rx.stop();
        Receiver::Config c2 = cfg;
        c2.playoutMs = 5000;
        Receiver r2(c2);
        CHECK(r2.start());
        seq = 0; ts = 0;
        for (const Pkt& p : packetize(ausA, seq, ts, 1200)) r2.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK_EQ(r2.stats().decoded, (uint64_t)0);
        r2.setPlayoutMs(0);                                           // the bad connection mode was turned off: nothing waits any more
        CHECK(waitFor([&] { return r2.stats().decoded >= ausA.size(); }));
        r2.stop();
    }
    {   // no decoder on this platform
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        Receiver::Config cfg;
        Receiver rx(cfg);
        rx.start();
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize({ausA[0]}, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return !rx.status().empty(); }));
        CHECK(rx.status().find("no video decoder") != std::string::npos);
        Picture pic;
        CHECK(!rx.takePicture(pic));
        rx.stop();
    }
    {   // a decoder that will not open, and one that fails to decode: a status, a keyframe request, no pictures, no crash
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, true, false)); };
        Receiver rx(cfg);
        rx.start();
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize({ausA[0]}, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx.status() == "decoder busy"; }));
        CHECK(rx.wantsKeyframe(100000));
        rx.stop();
        int o2 = 0, d2 = 0;
        Receiver::Config c2;
        c2.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&o2, &d2, 0, false, true)); };
        Receiver rx2(c2);
        rx2.start();
        for (const Pkt& p : packetize({ausA[0]}, seq, ts, 1200)) rx2.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx2.stats().decodeErrors >= 1; }));
        Picture pic;
        CHECK(!rx2.takePicture(pic));
        CHECK(rx2.wantsKeyframe(100000));
        rx2.stop();
    }
    {   // frames that cannot be decrypted are dropped and a keyframe is requested
        const auto ausA = accessUnits(kVideoA, sizeof(kVideoA));
        int opens = 0, decodes = 0;
        Receiver::Config cfg;
        cfg.decoder = [&] { return std::unique_ptr<IDecoder>(new FakeDecoder(&opens, &decodes, 0, false, false)); };
        cfg.decrypt = [&](const uint8_t*, size_t, std::vector<uint8_t>&) { return false; };
        Receiver rx(cfg);
        rx.start();
        uint16_t seq = 0;
        uint32_t ts = 0;
        for (const Pkt& p : packetize(ausA, seq, ts, 1200)) rx.onRtp(p.seq, p.ts, p.marker, p.payload.data(), p.payload.size());
        CHECK(waitFor([&] { return rx.stats().decryptFailures >= ausA.size(); }));
        CHECK_EQ(decodes, 0);
        CHECK(rx.wantsKeyframe(100000));
        rx.stop();
    }
    return check::finish("test_video");
}
