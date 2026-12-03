// Sending video: the GamePad's camera -> a software H.264 encoder -> (DAVE encrypt) -> RTP packets for the media thread.
//
// Like video.h this is plain code with no platform calls. The two platform pieces are interfaces: ICamera (platform/camera_wiiu.cpp,
// the console's camera.rpl) and IEncoder (platform/encoder_x264.cpp, x264 built for the console). The host tests drive the same code
// with fakes.
//
// Threads: the camera's own thread calls VideoSender::submit() (it only stores the newest picture); the sender's thread encodes,
// encrypts and packetizes; the call's MEDIA thread pops finished packets (pop()), seals them with the transport key and sends them,
// because it is the only thread that may touch the RTP crypto (its nonce counter) and the UDP socket.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../util/thread.h"
#include "video.h"

namespace video {

// ---- the platform pieces ---------------------------------------------------------------------------------------------------

class IEncoder {
public:
    virtual ~IEncoder() = default;
    // Low delay, no B-frames, Annex-B output, SPS + PPS in front of every keyframe.
    virtual bool open(int width, int height, int fps, int bitrateKbps, std::string* error) = 0;
    // One picture in, zero or one access unit out (`out` is cleared first; empty = nothing produced yet).
    virtual bool encode(const Nv12& in, bool forceKey, std::vector<uint8_t>& out, bool& isKey) = 0;
    virtual void setBitrate(int /*kbps*/) {}
};
std::unique_ptr<IEncoder> makePlatformEncoder();     // platform/encoder_x264.cpp; nullptr when the build has no encoder

class ICamera {
public:
    virtual ~ICamera() = default;
    // Starts capturing; `onFrame` runs on the camera's thread for every picture at the camera's own size (NV12; VideoSender scales it).
    // The picture is only valid during the call.
    typedef std::function<void(const Nv12&)> FrameFn;
    virtual bool start(FrameFn onFrame, std::string* error) = 0;
    virtual void stop() = 0;
};
std::unique_ptr<ICamera> makePlatformCamera();       // platform/camera_wiiu.cpp; nullptr on a PC

// Box-filters an NV12 picture down to dstW x dstH (any size up to the source's), into a tightly packed NV12 buffer
// (dstW * dstH luma bytes, then dstW * dstH / 2 chroma bytes). Both dimensions must be even.
void scaleNv12(const Nv12& src, int dstW, int dstH, std::vector<uint8_t>& dst);

// ---- RTP packetization (RFC 6184, packetization-mode 1) -----------------------------------------------------------------------

// Splits an Annex-B access unit into RTP payloads of at most `maxPayload` bytes: SPS + PPS together in one STAP-A, a NAL that fits
// as a single-NAL packet, a bigger one as FU-A fragments. The last payload belongs to a packet with the marker bit set.
void packetizeH264(const uint8_t* annexb, size_t n, size_t maxPayload, std::vector<std::vector<uint8_t>>& out);

// ---- RTCP ----------------------------------------------------------------------------------------------------------------------

struct RtcpFeedback {
    bool pli = false;                // a picture loss indication or a full intra request: send a keyframe
    std::vector<uint16_t> nacks;     // sequence numbers (of OUR video stream) that the receiver is missing
    bool any() const { return pli || !nacks.empty(); }
};
// Reads a decrypted RTCP compound packet and collects the feedback about `mediaSsrc` (our video ssrc).
void parseRtcpFeedback(const uint8_t* rtcp, size_t n, uint32_t mediaSsrc, RtcpFeedback& out);
// A sender report (RFC 3550) without report blocks: 28 bytes.
size_t buildSenderReport(uint32_t ssrc, uint64_t ntpMicros, uint32_t rtpTimestamp, uint32_t packets, uint32_t octets, uint8_t out[28]);

// ---- the sender ----------------------------------------------------------------------------------------------------------------

struct SendPacket {
    uint16_t seq = 0;
    uint32_t timestamp = 0;
    bool marker = false;
    bool rtx = false;                // a retransmission: payload starts with the original sequence number, goes out on the RTX ssrc
    std::vector<uint8_t> payload;
};

// DAVE (or nothing) between the encoder and the packetizer: false = no key yet, the frame is dropped.
typedef std::function<bool(const uint8_t* in, size_t n, std::vector<uint8_t>& out)> EncryptFn;

class VideoSender {
public:
    struct Config {
        std::function<std::unique_ptr<IEncoder>()> encoder;
        EncryptFn encrypt;                 // empty = no end-to-end encryption; runs on the sender's thread
        int width = 320, height = 240, fps = 24, bitrateKbps = 300;
        size_t maxPayload = 1100;          // bytes per RTP payload (DAVE and the transport tag add to it, the MTU is 1500)
        int keyIntervalMs = 5000;          // a keyframe at least this often, so a viewer who joins late does not wait long
        size_t historyPackets = 256;       // what a retransmission request can still be answered from
        std::function<void(const std::string&)> log;
    };
    struct Stats {
        uint64_t framesIn = 0, framesEncoded = 0, framesDropped = 0, keyframes = 0, encodeErrors = 0, encryptFailures = 0;
        uint64_t packets = 0, bytes = 0, retransmitted = 0, nacksUnanswered = 0, queueOverflows = 0;
        int lastEncodeMs = 0, bitrateKbps = 0;
    };

    explicit VideoSender(const Config& cfg);
    ~VideoSender();
    VideoSender(const VideoSender&) = delete;
    VideoSender& operator=(const VideoSender&) = delete;

    bool start(std::string* error);
    void stop();

    // Camera thread: keeps the newest picture only (an encoder that is behind skips pictures instead of falling further back).
    void submit(const Nv12& frame, int64_t nowMs);
    // Any thread: the next frame will be a keyframe (RTCP PLI / FIR, or the viewer set changed).
    void requestKeyframe() { wantKey_ = true; }
    // Media thread: one packet to send, false when there is none.
    bool pop(SendPacket& out);
    // Media thread: the receiver asked for these again; the ones still in the history are queued as RTX packets.
    void onNack(const std::vector<uint16_t>& seqs);
    uint32_t packetCount() const { return packetsSent_.load(); }
    uint32_t octetCount() const { return octetsSent_.load(); }
    uint32_t lastTimestamp() const { return lastTs_.load(); }
    Stats stats() const;

private:
    static void threadMain(void* self);
    void run();
    void produce(std::vector<uint8_t>& annexb, uint32_t ts);

    Config cfg_;
    util::Thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> wantKey_{true};

    std::mutex inMu_;
    std::vector<uint8_t> inFrame_;           // inMu_: the newest picture, tightly packed NV12
    int inW_ = 0, inH_ = 0;
    bool inFresh_ = false;
    int64_t inMs_ = 0;
    int64_t nextAcceptMs_ = 0;               // inMu_: when the next picture is due (the frame-rate throttle)

    mutable std::mutex outMu_;
    std::deque<SendPacket> out_;             // outMu_: finished packets for the media thread
    std::deque<SendPacket> history_;         // outMu_: the last packets sent, for NACKs
    uint16_t nextSeq_ = 0;                   // sender thread
    int64_t startMs_ = 0, lastKeyMs_ = 0;
    uint32_t tsBase_ = 0;
    Stats stats_;                            // outMu_
    std::atomic<uint32_t> packetsSent_{0}, octetsSent_{0}, lastTs_{0};
};

} // namespace video
