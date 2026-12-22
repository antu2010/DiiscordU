// The voice engine's pure parts: rings, sample-rate conversion, RTP + AES-GCM, the jitter buffer, the voice protocol messages.
#include "check.h"

#include <cmath>
#include <cstring>
#include <vector>

#include <nlohmann/json.hpp>
#include "util/json_safe.h"
// Small read-only helpers over djson, so the checks below stay one-liners.
static djson::Json tParse(const std::string& s) { djson::Json j; djson::parse(s, j); return j; }
static djson::View tGet(djson::View v, const char* k) { return v[k]; }
static bool tIsTrue(djson::View v) { return v.isTrue(); }
static bool tIsFalse(djson::View v) { return v.isFalse(); }
static bool tIsNull(djson::View v) { return v.isNull(); }
static int tSize(djson::View v) { return (int)v.size(); }
static djson::View tItem(djson::View v, int i) { return v.at((size_t)i); }
#include "voice/jitter.h"
#include "voice/rate_converter.h"
#include "voice/ring.h"
#include "voice/rtp.h"
#include "voice/voice_proto.h"

using namespace voice;

int main() {
    // ---- ring: order, wrap-around, full, skip
    {
        SpscRing<int16_t, 8> r;
        int16_t in[6] = {1, 2, 3, 4, 5, 6}, out[8];
        CHECK_EQ(r.write(in, 6), (size_t)6);
        CHECK_EQ(r.read(out, 4), (size_t)4);
        CHECK_EQ(out[3], 4);
        CHECK_EQ(r.write(in, 6), (size_t)6);           // wraps
        CHECK_EQ(r.write(in, 6), (size_t)0);           // full (8 slots, 8 held)
        CHECK_EQ(r.size(), (size_t)8);
        CHECK_EQ(r.skip(2), (size_t)2);
        CHECK_EQ(r.read(out, 8), (size_t)6);
        CHECK_EQ(out[0], 1);                            // the second write, after the skipped 5,6
        CHECK_EQ(r.size(), (size_t)0);
    }

    // ---- rate converter: counts, a tone survives, input can be fed in pieces
    {
        RateConverter rc;
        rc.configure(32000, 16000);
        std::vector<int16_t> in(3200), out(3200);
        for (size_t i = 0; i < in.size(); i++) in[i] = (int16_t)(12000 * sin(2 * M_PI * 440.0 * i / 32000.0));
        size_t used = 0;
        size_t n = rc.process(in.data(), in.size(), &used, out.data(), out.size());
        CHECK_EQ(used, in.size());
        CHECK(n >= 1597 && n <= 1601);                  // half as many samples out
        // the 440 Hz tone is still there (peak level kept, within the low-pass's loss)
        int peak = 0;
        for (size_t i = 100; i < n; i++) peak = std::max(peak, (int)std::abs(out[i]));
        CHECK(peak > 10500 && peak <= 12500);
        // 3:2 up (32k -> 48k) and in two pieces gives the same count as in one
        RateConverter up, up2;
        up.configure(32000, 48000);
        up2.configure(32000, 48000);
        std::vector<int16_t> big(4800);
        size_t u1 = 0;
        size_t a = up.process(in.data(), 3200, &u1, big.data(), big.size());
        CHECK(a >= 4797 && a <= 4801);
        size_t c1 = 0, c2 = 0;
        size_t b1 = up2.process(in.data(), 1000, &c1, big.data(), big.size());
        size_t b2 = up2.process(in.data() + 1000, 2200, &c2, big.data() + b1, big.size() - b1);
        CHECK_EQ(c1 + c2, (size_t)3200);
        CHECK_EQ(b1 + b2, a);
        // a measured, odd rate (a mic that really runs at 32768 Hz) still lands on the right output count
        RateConverter odd;
        odd.configure(32768, 16000);
        std::vector<int16_t> ones(32768, 1000), o2(32768);
        size_t uu = 0;
        size_t m = odd.process(ones.data(), ones.size(), &uu, o2.data(), o2.size());
        CHECK(m >= 15998 && m <= 16002);
        CHECK(std::abs(o2[500] - 1000) <= 2);           // DC passes unchanged
    }

    // ---- RTP + AES-256-GCM: seal then open, tamper, wrong key, header parse
    {
        uint8_t key[32];
        for (int i = 0; i < 32; i++) key[i] = (uint8_t)(i * 7 + 1);
        RtpCrypto tx, rx, bad;
        CHECK(tx.setKey(key));
        CHECK(rx.setKey(key));
        key[0] ^= 1;
        CHECK(bad.setKey(key));
        uint8_t frame[60];
        for (int i = 0; i < 60; i++) frame[i] = (uint8_t)(i * 3);
        uint8_t pkt[200], plain[200];
        const size_t n = tx.seal(120, 0xFFFE, 0x01020304, 0xAABBCCDD, frame, sizeof(frame), pkt, sizeof(pkt));
        CHECK_EQ(n, (size_t)(12 + 60 + 16 + 4));
        RtpHeader h;
        CHECK(parseRtp(pkt, n, h));
        CHECK_EQ(h.seq, (uint16_t)0xFFFE);
        CHECK_EQ(h.ssrc, 0xAABBCCDDu);
        CHECK_EQ(h.timestamp, 0x01020304u);
        CHECK_EQ(h.payloadType, (uint8_t)120);
        const uint8_t* media = nullptr;
        size_t mlen = 0;
        CHECK(rx.open(pkt, n, h, plain, &media, &mlen));
        CHECK_EQ(mlen, (size_t)60);
        CHECK(memcmp(media, frame, 60) == 0);
        CHECK(!bad.open(pkt, n, h, plain, &media, &mlen));              // wrong key
        pkt[20] ^= 0x80;
        CHECK(!rx.open(pkt, n, h, plain, &media, &mlen));               // tampered
        pkt[20] ^= 0x80;
        pkt[3] ^= 1;                                                    // the header is authenticated too
        RtpHeader h2;
        CHECK(parseRtp(pkt, n, h2));
        CHECK(!rx.open(pkt, n, h2, plain, &media, &mlen));
        // the nonce counter moves on: two seals of the same frame differ
        uint8_t p2[200], p3[200];
        const size_t n2 = tx.seal(120, 1, 0, 1, frame, 60, p2, sizeof(p2));
        const size_t n3 = tx.seal(120, 1, 0, 1, frame, 60, p3, sizeof(p3));
        CHECK_EQ(n2, n3);
        CHECK(memcmp(p2 + 12, p3 + 12, 60) != 0);
        // not RTP: wrong version, RTCP, too short
        uint8_t junk[64] = {0};
        CHECK(!parseRtp(junk, sizeof(junk), h));
        junk[0] = 0x80; junk[1] = 200 & 0x7F;
        CHECK(!parseRtp(junk, sizeof(junk), h));
        CHECK(!parseRtp(pkt, 10, h));
        // an extension: elements sit at the front of the decrypted body and are skipped
        {
            uint8_t body[16 + 8];                                       // 2 words of extension elements + 8 bytes of frame
            memset(body, 0xEE, 8);
            memset(body + 8, 0x42, 8);
            uint8_t hdr[16] = {0x90, 120, 0, 5, 0, 0, 0, 1, 0, 0, 0, 9, 0xBE, 0xDE, 0, 2};  // X bit, 4-byte preamble: 2 words
            uint8_t iv[12] = {0, 0, 0, 7}, ct[16], tag[16], out[64];
            mbedtls_gcm_context g;
            mbedtls_gcm_init(&g);
            uint8_t k2[32];
            for (int i = 0; i < 32; i++) k2[i] = (uint8_t)(i * 7 + 1);
            k2[0] ^= 0;
            mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k2, 256);
            mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, 16, iv, 12, hdr, 16, body, ct, 16, tag);
            mbedtls_gcm_free(&g);
            memcpy(out, hdr, 16); memcpy(out + 16, ct, 16); memcpy(out + 32, tag, 16); memcpy(out + 48, iv, 4);
            RtpHeader he;
            CHECK(parseRtp(out, 52, he));
            CHECK(he.extension);
            CHECK_EQ(he.headerLen, (size_t)16);
            RtpCrypto r3;
            r3.setKey(k2);
            const uint8_t* m3 = nullptr;
            size_t l3 = 0;
            uint8_t pl[64];
            CHECK(r3.open(out, 52, he, pl, &m3, &l3));
            CHECK_EQ(l3, (size_t)8);
            CHECK_EQ(m3[0], 0x42);
        }
        // Discord camera RTP: one-byte extension elements are encrypted in the body while
        // the fixed header and 4-byte extension preamble remain authenticated cleartext.
        {
            RtpCrypto txExt, rxExt;
            uint8_t k3[32]; for (int i = 0; i < 32; i++) k3[i] = (uint8_t)(i + 9);
            CHECK(txExt.setKey(k3)); CHECK(rxExt.setKey(k3));
            const uint8_t ext[12] = {
                0x51, 0x12, 0x34,             // ID 5: transport-wide sequence (0x1234)
                0x62, 0x00, 0x00, 0x14,       // ID 6: min=0, max=200 ms (10 ms units)
                0xB2, '1', '0', '0', 0        // ID 11: primary RID "100", plus padding
            };
            uint8_t mediaIn[5] = {1, 2, 3, 4, 5}, packet[256], decrypted[256];
            const size_t packetLen = txExt.sealWithExtensions(103, 7, 9000, 0x11223344, ext, sizeof(ext),
                                                               mediaIn, sizeof(mediaIn), packet, sizeof(packet), true);
            CHECK(packetLen > 0);
            RtpHeader eh; CHECK(parseRtp(packet, packetLen, eh));
            CHECK(eh.extension && eh.marker); CHECK_EQ(eh.headerLen, (size_t)16);
            CHECK_EQ(packet[12], 0xBE); CHECK_EQ(packet[13], 0xDE);
            CHECK_EQ(packet[14], 0); CHECK_EQ(packet[15], 3);
            const uint8_t* mediaOut = nullptr; size_t mediaLen = 0;
            CHECK(rxExt.open(packet, packetLen, eh, decrypted, &mediaOut, &mediaLen));
            CHECK_EQ(mediaLen, sizeof(mediaIn));
            CHECK(memcmp(mediaOut, mediaIn, sizeof(mediaIn)) == 0);
            CHECK(memcmp(decrypted, ext, sizeof(ext)) == 0);
        }

        // RTP padding is part of the encrypted body and must be removed before DAVE/Opus.
        {
            const uint8_t body[8] = {0xF8, 0xFF, 0xFE, 0x11, 0x22, 0x00, 0x00, 0x03};
            uint8_t hdr[12] = {0xA0, 120, 0, 9, 0, 0, 0, 1, 0, 0, 0, 10}; // P bit set
            uint8_t iv[12] = {0, 0, 0, 8}, ct[8], tag[16], out[64];
            mbedtls_gcm_context g;
            mbedtls_gcm_init(&g);
            uint8_t k3[32];
            for (int i = 0; i < 32; i++) k3[i] = (uint8_t)(i * 7 + 1);
            CHECK_EQ(mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, k3, 256), 0);
            CHECK_EQ(mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, sizeof(body), iv, 12, hdr, 12,
                                               body, ct, 16, tag), 0);
            mbedtls_gcm_free(&g);
            memcpy(out, hdr, 12); memcpy(out + 12, ct, sizeof(ct));
            memcpy(out + 12 + sizeof(ct), tag, 16); memcpy(out + 12 + sizeof(ct) + 16, iv, 4);
            RtpHeader hp;
            CHECK(parseRtp(out, 12 + sizeof(ct) + 16 + 4, hp));
            CHECK(hp.padding);
            RtpCrypto rp;
            CHECK(rp.setKey(k3));
            const uint8_t* mp = nullptr;
            size_t lp = 0;
            uint8_t pp[64];
            CHECK(rp.open(out, 12 + sizeof(ct) + 16 + 4, hp, pp, &mp, &lp));
            CHECK_EQ(lp, (size_t)5);
            CHECK_EQ(memcmp(mp, body, 5), 0);
        }
    }

    // ---- jitter buffer sized from the measured arrival jitter
    {
        const uint8_t pk[] = {1, 2, 3, 4};
        const uint8_t* d = nullptr; size_t n = 0;
        // steady 20 ms arrivals: the depth stays at the floor
        Jitter a;
        uint32_t t = 1000;
        uint16_t seq = 1;
        for (int i = 0; i < 200; i++) { a.push(seq++, pk, sizeof(pk), t); t += 20; if (i >= 2) a.pop(&d, &n); }
        CHECK_EQ(a.depth(), kJitterPrefill);
        CHECK(a.jitterMs() <= 2);
        // rough network (arrivals 0..60 ms off the rhythm): it deepens by itself, within its limit
        Jitter b;
        t = 1000; seq = 1;
        uint32_t r = 7;
        for (int i = 0; i < 400; i++) {
            r = r * 1664525u + 1013904223u;
            const uint32_t wob = (r >> 16) % 60;
            b.push(seq, pk, sizeof(pk), 1000 + (uint32_t)i * 20 + wob);
            seq++;
            if (i >= 3) b.pop(&d, &n);
        }
        CHECK(b.depth() > kJitterPrefill);
        CHECK(b.depth() <= kJitterAdaptMax);
        const int rough = b.depth();
        // ...and shallower again after a few seconds of calm (the old rule needed 10 s per frame)
        t = 1000 + 400 * 20 + 100;
        for (int i = 0; i < 400; i++) { b.push(seq++, pk, sizeof(pk), t); t += 20; b.pop(&d, &n); }
        CHECK(b.depth() < rough);
        CHECK_EQ(b.depth(), kJitterPrefill);
    }

    // ---- jitter buffer
    {
        Jitter j; j.setLimits(2, kJitterAdaptMax);
        const uint8_t* d = nullptr;
        size_t n = 0;
        uint8_t f[4] = {1, 2, 3, 4};
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Nothing);                  // nothing yet
        j.push(100, f, 4);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Nothing);                  // below the prefill
        f[0] = 2; j.push(101, f, 4);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame);
        CHECK_EQ(d[0], 1);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame);
        CHECK_EQ(d[0], 2);
        // reordering: 104 arrives before 103
        f[0] = 4; j.push(104, f, 4);
        f[0] = 3; j.push(103, f, 4);
        f[0] = 5; j.push(105, f, 4);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Lost);                     // 102 never came: conceal
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame); CHECK_EQ(d[0], 3);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame); CHECK_EQ(d[0], 4);
        j.push(103, f, 4);                                               // late: ignored
        CHECK_EQ(j.late(), 1u);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame); CHECK_EQ(d[0], 5);
        // the speaker stops: a little concealment, then Nothing
        int lost = 0, last = -1;
        for (int i = 0; i < 6; i++) { last = j.pop(&d, &n); if (last == Jitter::Lost) lost++; }
        CHECK_EQ(lost, 3);
        CHECK_EQ(last, (int)Jitter::Nothing);
        CHECK(!j.active());
        // a stream that jumps far ahead is followed, wrapping sequence numbers included
        Jitter w; w.setLimits(2, kJitterAdaptMax);
        w.push(65534, f, 4); w.push(65535, f, 4); w.push(0, f, 4); w.push(1, f, 4);
        int frames = 0;
        for (int i = 0; i < 4; i++) if (w.pop(&d, &n) == Jitter::Frame) frames++;
        CHECK_EQ(frames, 4);
        Jitter k; k.setLimits(2, kJitterAdaptMax);
        k.push(10, f, 4); k.push(11, f, 4);
        k.push(5000, f, 4); k.push(5001, f, 4);
        CHECK_EQ(k.pop(&d, &n), (int)Jitter::Frame);
        CHECK_EQ(k.held(), 1);
    }

    // ---- adaptive depth: a frame that arrives after its turn deepens the buffer; a burst is trimmed; bad connection mode starts deeper
    {
        Jitter j;
        const uint8_t* d = nullptr;
        size_t n = 0;
        uint8_t f[4] = {9, 9, 9, 9};
        CHECK_EQ(j.depth(), kJitterPrefill);
        j.push(1, f, 4); j.push(2, f, 4);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame);                     // 1
        j.push(4, f, 4);
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Frame);                     // 2
        CHECK_EQ(j.pop(&d, &n), (int)Jitter::Lost);                      // 3 has not come
        j.push(3, f, 4);                                                  // ... and now it does: too late
        CHECK_EQ(j.late(), 1u);
        CHECK_EQ(j.depth(), kJitterPrefill + 1);                         // so wait one frame longer next time
        // the next frame after a lost one is available for in-band recovery
        Jitter r;
        r.push(10, f, 4); r.push(12, f, 4); r.push(13, f, 4);
        CHECK_EQ(r.pop(&d, &n), (int)Jitter::Frame);                     // 10
        CHECK_EQ(r.pop(&d, &n), (int)Jitter::Lost);                      // 11
        const uint8_t* nd = nullptr; size_t nl = 0;
        CHECK(r.peekNext(&nd, &nl));                                     // 12 is here
        // a burst deeper than the cushion is trimmed down
        Jitter b;
        for (uint16_t s = 0; s < 12; s++) b.push(s, f, 4);
        CHECK_EQ(b.pop(&d, &n), (int)Jitter::Frame);
        CHECK(b.held() <= kJitterPrefill + 2);
        CHECK(b.skipped() > 0);
        // bad connection mode: the floor is high, so nothing plays until the cushion is there
        Jitter g;
        g.setLimits(kJitterBadMin, kJitterBadMax);
        for (uint16_t s = 0; s < kJitterBadMin - 1; s++) g.push(s, f, 4);
        CHECK_EQ(g.pop(&d, &n), (int)Jitter::Nothing);
        g.push(kJitterBadMin - 1, f, 4);
        CHECK_EQ(g.pop(&d, &n), (int)Jitter::Frame);
        // the depth shrinks again after a long quiet stretch
        Jitter q;
        q.push(0, f, 4); q.push(1, f, 4);
        q.pop(&d, &n); q.pop(&d, &n); q.pop(&d, &n); q.pop(&d, &n); q.push(2, f, 4);   // run dry once (deepens)
        const int deepened = q.depth();
        uint16_t sq = 100;
        for (int i = 0; i < 2000; i++) { q.push(sq++, f, 4); q.push(sq++, f, 4); q.pop(&d, &n); q.pop(&d, &n); }
        CHECK(q.depth() <= deepened);
    }

    // ---- protocol messages
    {
        CHECK_STR(voice::proto::gatewayUrl("voice-1.test:2048").c_str(), "wss://voice-1.test:2048/?v=8");
        CHECK_STR(voice::proto::gatewayUrl("voice-1.test").c_str(), "wss://voice-1.test/?v=8");
        CHECK(voice::proto::gatewayUrl("").empty());
        djson::Json j = tParse(voice::proto::identify("g1", "c1", "u1", "s1", "tok").c_str());
        CHECK_EQ(tGet(j, "op").asInt(), 0);
        djson::View d = tGet(j, "d");
        CHECK_STR(tGet(d, "server_id").asString().c_str(), "g1");
        CHECK_EQ(tGet(d, "max_dave_protocol_version").asInt(), 1);
        j = tParse(voice::proto::voiceStateUpdate("", "c9", true, false).c_str());
        d = tGet(j, "d");
        CHECK(tIsNull(tGet(d, "guild_id")));     // a DM call has no guild
        CHECK_STR(tGet(d, "channel_id").asString().c_str(), "c9");
        CHECK(tIsTrue(tGet(d, "self_mute")));
        CHECK(tIsFalse(tGet(d, "self_video")));
        j = tParse(voice::proto::voiceStateUpdate("", "c9", false, false, true).c_str());
        d = tGet(j, "d");
        CHECK(tIsTrue(tGet(d, "self_video")));
        j = tParse(voice::proto::voiceStateUpdate("g", "", false, false).c_str());
        CHECK(tIsNull(tGet(tGet(j, "d"), "channel_id")));   // leaving
        j = tParse(voice::proto::heartbeat(1234, -1).c_str());
        CHECK(!tGet(tGet(j, "d"), "seq_ack").valid());
        j = tParse(voice::proto::heartbeat(1234, 77).c_str());
        CHECK_EQ(tGet(tGet(j, "d"), "seq_ack").asInt(), 77);
        j = tParse(voice::proto::selectProtocol("1.2.3.4", 5555, voice::proto::kTransportMode).c_str());
        d = tGet(j, "d");
        CHECK_STR(tGet(tGet(d, "data"), "mode").asString().c_str(), "aead_aes256_gcm_rtpsize");
        CHECK_EQ(tSize(tGet(d, "codecs")), 1);
        j = tParse(voice::proto::mediaSinkWants(100).c_str());
        CHECK_EQ(tGet(j, "op").asInt(), voice::proto::op::MediaSinkWants);
        d = tGet(j, "d");
        CHECK_EQ(tGet(d, "any").asInt(), 100);
        voice::proto::Ready rd;
        djson::Json r = tParse(R"({"ssrc":4000000000,"ip":"9.8.7.6","port":50001,"modes":["aead_aes256_gcm_rtpsize","xsalsa20_poly1305"],"streams":[{"type":"video","ssrc":4000000002,"rtx_ssrc":4000000003,"rid":"50","quality":50,"active":false},{"type":"video","ssrc":4000000004,"rtx_ssrc":4000000005,"rid":"100","quality":100,"active":false}]})");
        CHECK(voice::proto::parseReady(r, rd));
        CHECK_EQ(rd.ssrc, 4000000000u);
        CHECK_EQ(rd.modes.size(), (size_t)2);
        CHECK_EQ(rd.streams.size(), (size_t)2);
        CHECK_EQ(rd.streams[0].ssrc, 4000000002u);
        CHECK_EQ(rd.streams[0].rtxSsrc, 4000000003u);
        CHECK_STR(rd.streams[1].rid.c_str(), "100");
        CHECK_EQ(rd.streams[1].ssrc, 4000000004u);
        CHECK_EQ(rd.streams[1].rtxSsrc, 4000000005u);
        r = tParse(R"({"ssrc":4000000000,"ip":"9.8.7.6","port":50001,"modes":["aead_aes256_gcm_rtpsize"],"streams":[{"type":"video","ssrc":4000000006,"rid":"100","quality":100}]})");
        CHECK(voice::proto::parseReady(r, rd));
        CHECK_EQ(rd.streams.size(), (size_t)1);
        CHECK_EQ(rd.streams[0].rtxSsrc, 4000000007u); // documented fallback when RTX SSRC is omitted
        r = tParse(R"({"ip":"9.8.7.6"})");
        CHECK(!voice::proto::parseReady(r, rd));
        std::string sd = R"({"mode":"aead_aes256_gcm_rtpsize","dave_protocol_version":1,"secret_key":[)";
        for (int i = 0; i < 32; i++) sd += (i ? "," : "") + std::to_string(i * 8);
        sd += "]}";
        voice::proto::SessionDescription s;
        r = tParse(sd.c_str());
        CHECK(voice::proto::parseSessionDescription(r, s));
        CHECK_EQ(s.daveVersion, 1);
        CHECK_EQ(s.key[31], 248);
        r = tParse(R"({"mode":"x","secret_key":[1,2,3]})");
        CHECK(!voice::proto::parseSessionDescription(r, s));
        uint8_t req[voice::proto::kIpDiscoverySize];
        voice::proto::buildIpDiscovery(0x01020304, req);
        CHECK_EQ(req[1], 1); CHECK_EQ(req[3], 70); CHECK_EQ(req[4], 1); CHECK_EQ(req[7], 4);
        uint8_t resp[74] = {0};
        resp[1] = 2;
        memcpy(resp + 8, "203.0.113.9", 11);
        resp[72] = 0xC3; resp[73] = 0x50;                                // 50000
        std::string ip;
        int port = 0;
        CHECK(voice::proto::parseIpDiscovery(resp, sizeof(resp), ip, port));
        CHECK_STR(ip.c_str(), "203.0.113.9");
        CHECK_EQ(port, 50000);
        resp[1] = 1;
        CHECK(!voice::proto::parseIpDiscovery(resp, sizeof(resp), ip, port));
        const uint8_t sil[3] = {0xF8, 0xFF, 0xFE};
        CHECK(voice::proto::isOpusSilence(sil, 3));
    }


    // ---- video messages
    {
        using namespace voice;
        djson::Json j = tParse(proto::identify("srv", "chan", "u1", "sess", "tok", true, false).c_str());
        djson::View d = tGet(j, "d");
        CHECK(tIsTrue(tGet(d, "video")));
        {
            djson::View streams = tGet(d, "streams");
            CHECK_EQ(tSize(streams), 1);
            djson::View st = tItem(streams, 0);
            CHECK_STR(tGet(st, "type").asString().c_str(), "video");
            CHECK_STR(tGet(st, "rid").asString().c_str(), "100");
            CHECK_EQ(tGet(st, "quality").asInt(), 100);
        }
        j = tParse(proto::identify("srv", "chan", "u1", "sess", "tok", true, true).c_str());
        d = tGet(j, "d");
        CHECK_STR(tGet(tItem(tGet(d, "streams"), 0), "type").asString().c_str(), "screen");
        j = tParse(proto::identify("srv", "chan", "u1", "sess", "tok").c_str());          // the defaults are what they always were
        CHECK(tIsFalse(tGet(tGet(j, "d"), "video")));
        CHECK(proto::selectProtocol("1.2.3.4", 5, "m", false).find("H264") == std::string::npos);
        CHECK(proto::selectProtocol("1.2.3.4", 5, "m", true).find("H264") != std::string::npos);

        j = tParse(proto::mediaSinkWantsFor(100, {{555, 0}, {900, 100}, {7, 250}}).c_str());
        d = tGet(j, "d");
        CHECK_EQ(tGet(j, "op").asInt(), 15);
        CHECK_EQ(tGet(d, "any").asInt(), 100);
        CHECK_EQ(tGet(d, "555").asInt(), 0);
        CHECK_EQ(tGet(d, "900").asInt(), 100);
        CHECK_EQ(tGet(d, "7").asInt(), 100);                     // clamped
        CHECK(!tGet(d, "pixelCounts").valid());                  // only when asked for
        j = tParse(proto::mediaSinkWantsFor(100, {{900, 100}}, {{900, 230400}}).c_str());
        d = tGet(j, "d");
        CHECK_EQ(tGet(tGet(d, "pixelCounts"), "900").asInt(), 230400);
        j = tParse(proto::videoDeclaration(10, 11, 12).c_str());
        d = tGet(j, "d");
        CHECK_EQ(tGet(j, "op").asInt(), 12);
        CHECK_EQ(tGet(d, "audio_ssrc").asInt(), 10);
        CHECK_EQ(tGet(d, "video_ssrc").asInt(), 11);           // keep assigned SSRC while paused
        CHECK_EQ(tGet(d, "rtx_ssrc").asInt(), 12);
        CHECK(tIsFalse(tGet(tItem(tGet(d, "streams"), 0), "active")));
        // our camera on: the real ssrcs at the top and in the stream, with its size, rate and weight
        j = tParse(proto::videoDeclaration(10, 11, 12, true, 320, 240, 24, 300000).c_str());
        d = tGet(j, "d");
        CHECK_EQ(tGet(d, "video_ssrc").asInt(), 11);
        CHECK_EQ(tGet(d, "rtx_ssrc").asInt(), 12);
        {
            djson::View st = tItem(tGet(d, "streams"), 0);
            CHECK(tIsTrue(tGet(st, "active")));
            CHECK_EQ(tGet(st, "ssrc").asInt(), 11);
            CHECK_EQ(tGet(st, "rtx_ssrc").asInt(), 12);
            CHECK_EQ(tGet(st, "max_bitrate").asInt(), 300000);
            CHECK_EQ(tGet(st, "max_framerate").asInt(), 24);
            djson::View res = tGet(st, "max_resolution");
            CHECK_STR(tGet(res, "type").asString().c_str(), "fixed");
            CHECK_EQ(tGet(res, "width").asInt(), 320);
            CHECK_EQ(tGet(res, "height").asInt(), 240);
        }
        // and the codec line says we can encode only when asked to
        CHECK(proto::selectProtocol("1.2.3.4", 5, "m", true, true).find("\"encode\":true") != std::string::npos);
        CHECK(proto::selectProtocol("1.2.3.4", 5, "m", true, false).find("\"encode\":false") != std::string::npos);

        // what the server says about somebody's video
        proto::VideoSsrcs v;
        j = tParse(R"({"user_id":"22","audio_ssrc":7,"video_ssrc":555,"rtx_ssrc":556,"streams":[{"type":"video","active":true,"ssrc":555}]})");
        CHECK(proto::parseVideo(j, v));
        CHECK(v.ok && v.active);
        CHECK_STR(v.userId, "22");
        CHECK_EQ(v.audioSsrc, 7u); CHECK_EQ(v.videoSsrc, 555u); CHECK_EQ(v.rtxSsrc, 556u);
        j = tParse(R"({"user_id":"22","audio_ssrc":7,"video_ssrc":555,"rtx_ssrc":556,"streams":[{"type":"video","active":false}]})");
        CHECK(proto::parseVideo(j, v));
        CHECK(!v.active);                                                                       // declared, but switched off
        j = tParse(R"({"user_id":"22","audio_ssrc":7,"video_ssrc":0,"rtx_ssrc":0,"streams":[]})");
        CHECK(proto::parseVideo(j, v));
        CHECK(!v.active && v.videoSsrc == 0);                                                   // camera off
        j = tParse(R"({"user_id":"22","audio_ssrc":7,"streams":[{"type":"screen","ssrc":900,"rtx_ssrc":901}]})");
        CHECK(proto::parseVideo(j, v));
        CHECK(v.active && v.videoSsrc == 900 && v.rtxSsrc == 901);                              // the ssrc may only be inside the stream
        j = tParse(R"({"audio_ssrc":7})");
        CHECK(!proto::parseVideo(j, v));
        CHECK(!proto::parseVideo(nullptr, v));

        // main gateway: watching a stream
        CHECK_STR(proto::streamKey("G", "C", "U"), "guild:G:C:U");
        CHECK_STR(proto::streamKey("", "C", "U"), "call:C:U");
        j = tParse(proto::streamWatch("guild:G:C:U").c_str());
        CHECK_EQ(tGet(j, "op").asInt(), 20);
        CHECK_STR(tGet(tGet(j, "d"), "stream_key").asString().c_str(), "guild:G:C:U");
        j = tParse(proto::streamDelete("call:C:U").c_str());
        CHECK_EQ(tGet(j, "op").asInt(), 19);
        }

    return check::finish("test_voice");
}
