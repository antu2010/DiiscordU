// OPTIONAL end-to-end check of the camera send path with the REAL encoder (not part of run_tests.sh: needs libx264-dev, and ffmpeg to
// look at the result): synthetic 640x480 camera pictures -> VideoSender (scale to 320x240, x264 through encoder_x264.cpp) ->
// packets -> the receiving depacketizer -> an Annex-B file that ffmpeg should decode.
//   g++ -std=c++17 -O2 -pthread -Isrc -Itests/host -DDCU_HAVE_X264 tests/host/e2e_x264.cpp src/platform/encoder_x264.cpp \
//       src/voice/video_send.cpp src/voice/video.cpp src/util/log.cpp -lx264 -o e2e && ./e2e out.h264 && ffprobe out.h264
#include <cstdio>
#include <cstring>
#include <vector>

#include "net/net_time.h"
#include "voice/video_send.h"

using namespace video;

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "out.h264";
    VideoSender::Config cfg;
    cfg.width = 320; cfg.height = 240; cfg.fps = 24; cfg.bitrateKbps = 300;
    cfg.encoder = [] { return makePlatformEncoder(); };
    cfg.log = [](const std::string& s) { printf("%s\n", s.c_str()); };
    VideoSender vs(cfg);
    std::string err;
    if (!vs.start(&err)) { printf("start: %s\n", err.c_str()); return 1; }
    const int W = 640, H = 480, P = 768;
    std::vector<uint8_t> buf((size_t)P * H * 3 / 2);
    H264Depacketizer dp;
    std::vector<H264Depacketizer::Frame> frames;
    FILE* f = fopen(path, "wb");
    int64_t t = 1000;
    size_t bytes = 0, pkts = 0, maxPkt = 0;
    for (int i = 0; i < 120; i++, t += 33) {                  // 4 seconds at the camera's 30 pictures a second
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) buf[(size_t)y * P + x] = (uint8_t)(((x + i * 4) / 40 + y / 40) % 2 ? 200 : 60);
        for (int y = 0; y < H / 2; y++) for (int x = 0; x < W; x += 2) { buf[(size_t)P * H + (size_t)y * P + x] = (uint8_t)(100 + y % 50); buf[(size_t)P * H + (size_t)y * P + x + 1] = (uint8_t)(140 - x % 60); }
        Nv12 pic; pic.y = buf.data(); pic.uv = buf.data() + (size_t)P * H; pic.yPitch = pic.uvPitch = P; pic.width = W; pic.height = H;
        vs.submit(pic, t);
        nettime::sleepMs(33);
        SendPacket p;
        while (vs.pop(p)) {
            pkts++; bytes += p.payload.size(); if (p.payload.size() > maxPkt) maxPkt = p.payload.size();
            dp.push(p.seq, p.timestamp, p.marker, p.payload.data(), p.payload.size(), frames);
        }
    }
    nettime::sleepMs(200);
    SendPacket p;
    while (vs.pop(p)) { pkts++; bytes += p.payload.size(); dp.push(p.seq, p.timestamp, p.marker, p.payload.data(), p.payload.size(), frames); }
    int keys = 0;
    for (auto& fr : frames) { fwrite(fr.annexb.data(), 1, fr.annexb.size(), f); keys += fr.key; }
    fclose(f);
    const auto s = vs.stats();
    printf("in=%llu encoded=%llu frames_received=%zu keyframes=%d packets=%zu bytes=%zu (%.0f kbit/s) biggest_payload=%zu last_encode_ms=%d\n",
           (unsigned long long)s.framesIn, (unsigned long long)s.framesEncoded, frames.size(), keys, pkts, bytes, bytes * 8.0 / 4.0 / 1000.0, maxPkt, s.lastEncodeMs);
    vs.stop();
    return 0;
}
