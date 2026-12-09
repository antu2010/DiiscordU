// Receiving video: H.264 over RTP (RFC 6184) -> whole frames -> (DAVE decrypt) -> the console's decoder -> RGBA pictures.
//
// Everything here is plain code with no platform calls: the only platform piece is the IDecoder (platform/video_wiiu.cpp wraps the
// console's h264.rpl the way Ufin's patched h264_wiiu does), so the host tests drive the same code with a fake decoder.
//
// Threads: onRtp() / wantsKeyframe() belong to the call's media thread (the only one that touches the UDP socket and the RTP
// crypto). Decoding happens on the receiver's own thread, because a decode takes milliseconds. takePicture() is for the UI thread.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../util/thread.h"

namespace video {

// ---- H.264 bits ----------------------------------------------------------------------------------------------------------

constexpr int kNalSlice = 1, kNalIdr = 5, kNalSps = 7, kNalPps = 8, kNalStapA = 24, kNalFuA = 28;

struct SpsInfo {
    bool ok = false;
    int width = 0, height = 0;      // the picture to show (after cropping)
    int profile = 0, level = 0;
    bool frameMbsOnly = true;
};
// `nal` starts with the NAL header byte (type 7). Handles every profile's extras (scaling lists, cropping, POC types).
bool parseSps(const uint8_t* nal, size_t n, SpsInfo& out);

// Walks an Annex-B buffer (start codes 00 00 01 / 00 00 00 01) and calls fn(nalStart, nalSize) for each NAL.
void forEachNal(const uint8_t* annexb, size_t n, const std::function<void(const uint8_t*, size_t)>& fn);
bool containsNalType(const uint8_t* annexb, size_t n, int type);

// The console's decoder (h264.rpl) is sized for level 4.2 at most (Ufin's h264_wiiu allocates "the memory requirement for the maximum
// supported level (level 42)"). Discord's senders announce level 5.2 even for a 720p picture, which is far more than the stream needs.
// This rewrites level_idc in every SPS of the access unit down to `maxLevel` when it is higher (the field is one plain byte, so the rest
// of the bitstream is untouched). Returns the level it replaced, or 0 when nothing was changed.
int clampSpsLevel(uint8_t* annexb, size_t n, int maxLevel);

// ---- RTP payloads -> access units --------------------------------------------------------------------------------------------

class H264Depacketizer {
public:
    struct Frame {
        std::vector<uint8_t> annexb;   // start-code framed NALs; a keyframe always begins with SPS + PPS
        uint32_t timestamp = 0;
        bool key = false;
    };
    struct Stats {
        uint64_t packets = 0, frames = 0, keyframes = 0, lostPackets = 0, droppedFrames = 0, reordered = 0, late = 0, ignored = 0;
        uint64_t nacked = 0, recovered = 0;   // sequence numbers asked for again / that then arrived
    };
    static constexpr size_t kMaxPending = 512;      // packets held back behind a gap
    static constexpr int kGapTimeoutMs = 300;       // how long a gap may stay open (a retransmission needs a round trip) before it is lost
    static constexpr int kNackRetryMs = 40;         // ask again for a missing packet this often ...
    static constexpr int kNackTries = 5;            // ... this many times

    // One RTP packet's payload (after the RTP header, transport-decrypted). Completed frames are appended to `out`; returns how many.
    // `nowMs` drives the gap timeout and the retransmission requests (0 = time stands still, the gap is then given up on after
    // kMaxPending packets).
    size_t push(uint16_t seq, uint32_t timestamp, bool marker, const uint8_t* payload, size_t n, int64_t nowMs, std::vector<Frame>& out);
    size_t push(uint16_t seq, uint32_t timestamp, bool marker, const uint8_t* payload, size_t n, std::vector<Frame>& out) { return push(seq, timestamp, marker, payload, n, 0, out); }
    // Gives up on a gap that has been open too long even though nothing new arrived. Call now and then.
    size_t poll(int64_t nowMs, std::vector<Frame>& out);
    // The sequence numbers that are missing right now and are due to be asked for (again).
    void collectNacks(int64_t nowMs, std::vector<uint16_t>& out);
    // True until a keyframe has come through, and again after any loss: the caller should ask the sender for one.
    bool wantsKeyframe() const { return needKey_; }
    void reset();
    const Stats& stats() const { return stats_; }

private:
    struct Pending { uint32_t ts; bool marker; std::vector<uint8_t> payload; };
    struct Missing { int64_t lastAskMs = -1000000; int tries = 0; };
    void process(uint16_t seq, uint32_t ts, bool marker, const uint8_t* p, size_t n, std::vector<Frame>& out);
    void addNal(const uint8_t* nal, size_t n);
    void finishFrame(std::vector<Frame>& out);
    void dropCurrent();
    void giveUpOnGap(std::vector<Frame>& out);
    void drainPending(std::vector<Frame>& out);

    bool haveSeq_ = false;
    uint16_t next_ = 0;
    std::map<uint16_t, Pending> pending_;      // packets that arrived ahead of a gap
    std::map<uint16_t, Missing> missing_;      // what is being waited for (keys are sequence numbers between next_ and the newest pending)
    int64_t gapSinceMs_ = 0;                   // when the current gap opened (0 = no gap)
    std::vector<uint8_t> cur_;
    uint32_t curTs_ = 0;
    bool curHas_ = false, curBroken_ = false, curKey_ = false, curHasSps_ = false, fuActive_ = false;
    std::vector<uint8_t> sps_, pps_;           // the latest, to put back in front of a keyframe that arrives without them
    bool needKey_ = true;
    Stats stats_;
};

// ---- decoding ------------------------------------------------------------------------------------------------------------

// One decoded picture in NV12 (a Y plane, then interleaved U/V at half size), not copied: valid until the next decode().
struct Nv12 {
    const uint8_t* y = nullptr;
    const uint8_t* uv = nullptr;
    int yPitch = 0, uvPitch = 0;
    int width = 0, height = 0;
};

class IDecoder {
public:
    virtual ~IDecoder() = default;
    virtual bool open(int width, int height, std::string* error) = 0;          // after the SPS is known; again for a new size
    virtual bool decode(const uint8_t* annexb, size_t n, Nv12& out) = 0;       // one access unit; false = no picture / error
};
typedef std::function<std::unique_ptr<IDecoder>()> DecoderFactory;
std::unique_ptr<IDecoder> makePlatformDecoder();   // platform/video_wiiu.cpp; nullptr on a PC

struct Picture {
    int width = 0, height = 0;
    uint32_t seq = 0;                // counts up with every new picture
    std::vector<uint8_t> rgba;       // width * height * 4
};

// Converts to RGBA, keeping every `scale`-th pixel (1 = full size). BT.709 for HD, BT.601 below 720 lines (limited range).
void nv12ToRgba(const Nv12& in, int scale, Picture& out);
int chooseScale(int srcWidth, int maxWidth);       // the smallest whole number that brings srcWidth to <= maxWidth

// DAVE (or nothing) between the depacketizer and the decoder: false = could not decrypt, the frame is dropped.
typedef std::function<bool(const uint8_t* in, size_t n, std::vector<uint8_t>& out)> DecryptFn;

class Receiver {
public:
    struct Config {
        DecoderFactory decoder;
        DecryptFn decrypt;            // may be empty (no end-to-end encryption); runs on the receiver's thread
        int maxWidth = 640;           // pictures wider than this are shrunk by a whole factor (the CPU converts them)
        size_t maxPackets = 800;      // packets waiting for the receiver thread; more than that and the backlog is dropped
        int maxLevel = 42;            // H.264 level_idc announced to the decoder at most (see clampSpsLevel); 0 = leave the SPS alone
        int playoutMs = 0;            // hold frames this long to play them at the sender's rhythm (0 = decode as they complete)
        int keyframeRetryMs = 2000;   // how often to ask again while no keyframe has arrived
        std::function<void(const std::string&)> log;   // optional: what the decoder is given and what it says
    };
    struct Stats {
        H264Depacketizer::Stats rtp;
        uint64_t decoded = 0, decodeErrors = 0, decryptFailures = 0, droppedBacklog = 0, rtxPackets = 0;
        int width = 0, height = 0;
        int lastDecodeMs = 0;
    };

    explicit Receiver(const Config& cfg);
    ~Receiver();
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    bool start();
    void stop();
    void setPlayoutMs(int ms) { playoutMs_ = ms < 0 ? 0 : ms > 1000 ? 1000 : ms; }   // any thread

    // Media thread: these only queue (a copy of the payload), the work happens on the receiver's thread.
    void onRtp(uint16_t seq, uint32_t ts, bool marker, const uint8_t* payload, size_t n);
    void onRtx(uint32_t ts, bool marker, const uint8_t* payload, size_t n);       // a retransmission (RFC 4588): the payload starts with the original sequence number
    bool wantsKeyframe(int64_t nowMs);                                            // true = send a keyframe request now
    void takeNacks(std::vector<uint16_t>& out);                                   // sequence numbers to ask for again
    bool takePicture(Picture& out);                                               // UI thread: true = out is newer than the last one taken
    Stats stats() const;
    std::string status() const;      // "" when fine, else why no picture (no decoder, decoder busy...)

private:
    struct Raw { uint16_t seq; uint32_t ts; bool marker; std::vector<uint8_t> payload; };
    static void threadMain(void* self);
    void run();
    bool handleFrame(H264Depacketizer::Frame& f, std::unique_ptr<IDecoder>& dec, int& decW, int& decH, Picture& pic, std::vector<uint8_t>& clear);
    void note(const std::string& s) { if (cfg_.log) cfg_.log(s); }

    Config cfg_;
    util::Thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> playoutMs_{0};
    H264Depacketizer depack_;                    // receiver thread only

    mutable std::mutex qmu_;
    std::vector<Raw> queue_;                     // qmu_

    mutable std::mutex pmu_;
    Picture latest_;                             // pmu_
    uint32_t taken_ = 0;                         // pmu_
    Stats stats_;                                // pmu_
    std::string status_;                         // pmu_
    std::vector<uint16_t> nacks_;                // pmu_: waiting for the media thread to send them

    std::atomic<bool> needsKey_{true};           // the depacketizer or the decoder wants a keyframe
    int64_t lastKeyRequestMs_ = -1000000;        // media thread
    int errorsLogged_ = 0;                       // receiver thread
    bool levelNoted_ = false;                    // receiver thread
};

} // namespace video
