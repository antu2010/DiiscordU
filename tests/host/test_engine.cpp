// The audio engine with real Opus: mic -> frames, frames -> speakers, jitter/loss, mute/deafen, no growth in memory use.
#include "check.h"

#include <cmath>
#include <cstring>
#include <malloc.h>
#include <vector>

#include <opus.h>

#include "voice/engine.h"

using namespace voice;

static std::vector<int16_t> tone(double hz, double rate, size_t n, double amp = 12000, size_t offset = 0) {
    std::vector<int16_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = (int16_t)(amp * sin(2 * M_PI * hz * (double)(i + offset) / rate));
    return v;
}
static int peakOf(const int16_t* p, size_t n) { int m = 0; for (size_t i = 0; i < n; i++) m = std::max(m, (int)std::abs(p[i])); return m; }

// Feeds `seconds` of mic audio in 10 ms pieces (like the mic thread) and collects every frame the engine wants sent.
static std::vector<std::vector<uint8_t>> feedMic(Engine& e, const std::vector<int16_t>& pcm, double rate) {
    std::vector<std::vector<uint8_t>> frames;
    const size_t piece = (size_t)(rate / 100);
    for (size_t off = 0; off + piece <= pcm.size(); off += piece) {
        e.micRing().write(pcm.data() + off, piece);
        uint8_t buf[400];
        size_t len = 0;
        Engine::Capture c;
        while ((c = e.nextCapture(buf, sizeof(buf), &len)) != Engine::Capture::None)
            if (c == Engine::Capture::Voice) frames.emplace_back(buf, buf + len);
    }
    return frames;
}

int main() {
    Engine& e = Engine::instance();
    CHECK(e.begin());
    printf("opus state sizes: encoder %d of %zu, decoder %d of %zu bytes reserved\n", opus_encoder_get_size(1), kOpusEncoderBytes,
           opus_decoder_get_size(1), kOpusDecoderBytes);

    // ---- mic at the Wii U's rate -> 20 ms Opus frames, only while muted is off and the gate is open
    e.setMicRate(32000);
    e.begin();
    e.setEchoCancel(false);
    auto voice = tone(440, 32000, 32000);               // one second, loud
    e.setMuted(true);
    CHECK(feedMic(e, voice, 32000).empty());           // muted: nothing is sent
    e.setMuted(false);
    auto frames = feedMic(e, voice, 32000);
    CHECK(frames.size() >= 45 && frames.size() <= 51);  // ~50 frames per second of talking
    size_t total = 0;
    for (auto& f : frames) { CHECK(f.size() > 3 && f.size() < 300); total += f.size(); }
    printf("mic: %zu frames, %zu bytes (%.1f kbps)\n", frames.size(), total, total * 8.0 / 1000.0);
    CHECK(e.micLevel() > 20);
    CHECK(e.micRawLevel() > 20);  // pre-AEC meter remains useful when testing a real hardware mic
    auto quiet = tone(440, 32000, 32000, 200);          // far below the gate
    CHECK(feedMic(e, quiet, 32000).size() <= 10);      // just the hold-over of the loud tone
    CHECK(!e.transmitting());

    // ---- those frames, received from "another person", come out of the speakers as the same tone
    e.begin();
    e.setEchoCancel(false);
    e.setMuted(false);
    auto src = feedMic(e, tone(440, 32000, 16000), 32000);
    CHECK(src.size() > 20);
    uint16_t seq = 1000;
    std::vector<int16_t> heard;
    uint32_t now = 0;
    for (size_t i = 0; i < src.size(); i++) {
        e.pushPacket(0xAAAA, seq++, src[i].data(), src[i].size(), now);
        e.playbackTick(now);
        int16_t out[kPlayFrame * 2];
        e.pullPlayback(out, kPlayFrame);
        heard.insert(heard.end(), out, out + kPlayFrame * 2);
        now += 20;
    }
    CHECK(peakOf(heard.data() + heard.size() / 2, heard.size() / 2) > 6000);        // audible
    CHECK(e.isSpeaking(0xAAAA, now - 20));
    CHECK(!e.isSpeaking(0xBBBB, now));
    // stereo: both channels carry the same signal
    CHECK_EQ(heard[heard.size() / 2], heard[heard.size() / 2 + 1]);
    // estimate the tone's frequency from zero crossings of the left channel
    {
        int zc = 0;
        size_t from = heard.size() / 4, to = heard.size() - 2;
        for (size_t i = from + 2; i < to; i += 2) if ((heard[i - 2] < 0) != (heard[i] < 0)) zc++;
        const double secs = (to - from) / 2.0 / 48000.0;
        const double hz = zc / 2.0 / secs;
        printf("heard tone: %.0f Hz (sent 440)\n", hz);
        CHECK(hz > 400 && hz < 480);
    }

    // ---- packet loss: a dropped frame is concealed (still audio), not a hole
    e.begin();
    e.setEchoCancel(false);
    seq = 1;
    now = 0;
    int concealed = 0;
    for (size_t i = 0; i < src.size(); i++) {
        if (i % 7 != 3) e.pushPacket(0xAAAA, seq, src[i].data(), src[i].size(), now);
        seq++;
        e.playbackTick(now);
        int16_t out[kPlayFrame * 2];
        e.pullPlayback(out, kPlayFrame);
        if (i % 7 == 3 && i > 10 && peakOf(out, kPlayFrame * 2) > 500) concealed++;
        now += 20;
    }
    CHECK(concealed >= 1);
    CHECK(e.stats().lost >= 1);
    CHECK_EQ(e.stats().decodeErrors, 0u);

    // ---- reordering and duplicates don't break anything
    e.begin();
    e.setEchoCancel(false);
    for (size_t i = 0; i + 1 < 20; i += 2) {
        e.pushPacket(1, (uint16_t)(50 + i + 1), src[i + 1].data(), src[i + 1].size(), 0);
        e.pushPacket(1, (uint16_t)(50 + i), src[i].data(), src[i].size(), 0);
        e.pushPacket(1, (uint16_t)(50 + i), src[i].data(), src[i].size(), 0);
        e.playbackTick(0);
        e.playbackTick(20);
    }
    CHECK_EQ(e.stats().decodeErrors, 0u);

    // ---- deafened: nothing reaches the speakers, and nothing is sent either
    e.begin();
    e.setEchoCancel(false);
    e.setMuted(false);
    e.setDeafened(true);
    for (size_t i = 0; i < 10; i++) { e.pushPacket(7, (uint16_t)i, src[i].data(), src[i].size(), 0); e.playbackTick(0); }
    int16_t out[kPlayFrame * 2];
    CHECK_EQ(e.pullPlayback(out, kPlayFrame), (size_t)0);
    CHECK_EQ(peakOf(out, kPlayFrame * 2), 0);
    CHECK(feedMic(e, voice, 32000).empty());

    // ---- more speakers than slots: the engine keeps working with the first kMaxSpeakers
    e.begin();
    e.setEchoCancel(false);
    for (int s = 0; s < kMaxSpeakers + 3; s++)
        for (int i = 0; i < 4; i++) e.pushPacket(100 + s, (uint16_t)i, src[i].data(), src[i].size(), 0);
    e.playbackTick(0);
    e.playbackTick(20);
    CHECK_EQ(e.stats().decodeErrors, 0u);

    // ---- the echo canceller: with the far end played and the mic hearing it, the sent signal is quieter than without
    {
        // speech-like far end: band-limited noise (a pure tone is the hardest case for an echo canceller, not the realistic one)
        std::vector<int16_t> nz(32000 * 2);
        { uint32_t r = 12345; double lp = 0; for (auto& s : nz) { r = r * 1664525u + 1013904223u; lp = lp * 0.7 + ((int)(r >> 16) - 32768) * 0.3; s = (int16_t)(lp * 0.5); } }
        e.begin();
        e.setEchoCancel(false);
        e.setMuted(false);
        auto noiseFrames = feedMic(e, nz, 32000);
        CHECK(noiseFrames.size() >= 90);
        auto run = [&](bool aec) {
            e.begin();
            e.setMuted(false);
            e.setEchoCancel(aec);
            e.setDeviceLatencyMs(0);               // the simulated "device" has no latency of its own
            double sent = 0;
            uint16_t sq = 1;
            std::vector<int16_t> mic;
            uint32_t t = 0;
            long energy = 0;
            int n = 0;
            for (int i = 0; i < 500; i++) {            // 10 seconds
                const auto& fr = noiseFrames[i % noiseFrames.size()];
                e.pushPacket(9, sq++, fr.data(), fr.size(), t);
                e.playbackTick(t);
                int16_t o[kPlayFrame * 2];
                e.pullPlayback(o, kPlayFrame);
                // the mic hears the speaker (left channel, 48k -> 32k by picking 2 of 3 samples)
                int16_t m[640];
                for (int k = 0; k < 640; k++) m[k] = (int16_t)(o[2 * ((k * 3) / 2)] / 2);
                e.micRing().write(m, 640);
                uint8_t buf[400];
                size_t len = 0;
                while (e.nextCapture(buf, sizeof(buf), &len) != Engine::Capture::None) {}
                if (i > 300) { energy += e.micLevel(); n++; }
                t += 20;
            }
            (void)sent;
            return n ? (double)energy / n : 0.0;
        };
        const double without = run(false), with = run(true);
        printf("mic level with the speakers audible: %.1f without echo cancel, %.1f with\n", without, with);
        // (the speaker cushion adds one tick between what the canceller is given and what the mic hears in this idealised loop: it
        // still has to take a good part of it out)
        CHECK(with < without * 0.75);
    }

    // ---- memory: a long call must not grow the heap. Run 5 simulated minutes and compare heap usage before/after.
    {
        e.begin();
        e.setMuted(false);
        e.setEchoCancel(true);
        auto talk = tone(300, 32000, 3200);
        auto warm = [&](int n) {
            uint16_t sq = 1;
            uint32_t t = 0;
            for (int i = 0; i < n; i++) {
                const auto& fr = src[i % src.size()];
                e.pushPacket(3, sq++, fr.data(), fr.size(), t);
                e.pushPacket(4, sq, fr.data(), fr.size(), t);
                e.playbackTick(t);
                int16_t o[kPlayFrame * 2];
                e.pullPlayback(o, kPlayFrame);
                e.micRing().write(talk.data(), 640);
                uint8_t buf[400];
                size_t len = 0;
                while (e.nextCapture(buf, sizeof(buf), &len) != Engine::Capture::None) {}
                t += 20;
            }
        };
        warm(500);
        const struct mallinfo2 before = mallinfo2();
        warm(15000);   // 5 minutes
        const struct mallinfo2 after = mallinfo2();
        printf("heap in use: %zu -> %zu bytes over 5 simulated minutes\n", (size_t)before.uordblks, (size_t)after.uordblks);
        CHECK(after.uordblks <= before.uordblks + 256);
    }
    // ---- sound from another connection (a watched Go Live stream) is mixed in, and can be dropped
    e.begin();
    e.setEchoCancel(false);
    e.setMuted(false);
    e.setDeafened(false);
    {
        std::vector<int16_t> ext;
        uint32_t t = 0;
        for (size_t i = 0; i < src.size(); i++) {
            e.pushExternal(0x5151, (uint16_t)(300 + i), src[i].data(), src[i].size());
            e.playbackTick(t);
            int16_t o[kPlayFrame * 2];
            e.pullPlayback(o, kPlayFrame);
            ext.insert(ext.end(), o, o + kPlayFrame * 2);
            t += 20;
        }
        CHECK(peakOf(ext.data() + ext.size() / 2, ext.size() / 2) > 6000);
        e.dropExternal(0x5151);
        for (int i = 0; i < 30; i++) { e.playbackTick(t); int16_t o[kPlayFrame * 2]; e.pullPlayback(o, kPlayFrame); t += 20; }
        int16_t o[kPlayFrame * 2];
        e.playbackTick(t);
        e.pullPlayback(o, kPlayFrame);
        CHECK_EQ(peakOf(o, kPlayFrame * 2), 0);
        // a flood between ticks stays bounded and does not crash
        for (int i = 0; i < 500; i++) e.pushExternal(0x5152, (uint16_t)i, src[0].data(), src[0].size());
        e.playbackTick(t + 20);
        e.dropExternal(0x5152);
    }
    e.end();
    // an inactive engine ignores outside sound
    e.pushExternal(1, 1, src[0].data(), src[0].size());
    CHECK(!e.active());

    return check::finish("test_engine");
}
