// The audio engine of a call: mic -> (rate conversion, echo cancel, gate, Opus) -> frames to send; received Opus frames ->
// (jitter buffer, Opus decode, mix) -> stereo PCM for the speakers. No sockets, no threads, no Discord: the VoiceClient feeds it
// and the platform layer (Wii U mic / speakers, or a fake in the tests) sits on its two rings.
//
// MEMORY: one object, allocated once (use Engine::instance()); inside it, in fixed arrays: the mic and speaker rings, the Opus
// encoder and kMaxSpeakers decoders (caller-supplied state memory, so Opus itself never mallocs), the jitter buffers, every
// scratch buffer. begin()/end() only reset state. Nothing on the audio path allocates, so a call of any length cannot leak.
//
// THREADS: begin/end/set* from the control thread; nextCapture/pushPacket/playbackTick from the ONE media thread; the mic ring's
// producer is the platform mic thread; pullPlayback is the speaker callback. All cross-thread values are 32-bit atomics.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

#include "config.h"
#include "echo_canceller.h"
#include "jitter.h"
#include "rate_converter.h"
#include "ring.h"

struct OpusEncoder;
struct OpusDecoder;

namespace voice {

constexpr size_t kOpusEncoderBytes = 32768;   // checked against opus_encoder_get_size() in begin()
constexpr size_t kOpusDecoderBytes = 24576;   // ... and opus_decoder_get_size()

class Engine {
public:
    static Engine& instance();

    enum class Capture { None, Silent, Voice };

    Engine();
    bool begin();                 // false: Opus state would not fit / init failed
    void end();
    bool active() const { return active_.load(); }

    // ---- platform side
    void setMicRate(double hz);                         // what the mic really delivers (measured by the driver)
    SpscRing<int16_t, kMicRingSamples>& micRing() { return mic_; }
    size_t pullPlayback(int16_t* stereo, size_t frames);   // speaker callback: always fills `frames`, zero where there is no audio

    // Something else to mix into what the speakers play (the ringtone and the notification ding while a call runs, see sfx.h). Skipped
    // while we are deafened. `fn` runs on the speaker callback: it must not block.
    typedef void (*ExtraMixFn)(void* ctx, int16_t* stereo, size_t frames);
    void setExtraMix(ExtraMixFn fn, void* ctx) { extraFn_ = nullptr; extraCtx_ = ctx; extraFn_ = fn; }

    // ---- media thread
    Capture nextCapture(uint8_t* out, size_t cap, size_t* len);
    void pushPacket(uint32_t ssrc, uint16_t seq, const uint8_t* opus, size_t len, uint32_t nowMs);
    void playbackTick(uint32_t nowMs);
    void dropSpeaker(uint32_t ssrc);
    // Sound that arrives on another connection (a Go Live stream we watch) while we are in a call: any thread. The packets wait in a
    // small queue and the call's media thread feeds them to the speakers at its next playbackTick, so the jitter buffers stay
    // single-threaded. `ssrc` must not collide with the call's own (VoiceClient salts it). Dropped when no call is running.
    void pushExternal(uint32_t ssrc, uint16_t seq, const uint8_t* opus, size_t len);
    void dropExternal(uint32_t ssrc);
    // How loud one person is for us (256 = 100 %, 0 = muted for us). Media thread only (it mixes there too); a speaker that does not
    // exist yet is left alone, so the caller sets it again with every packet it pushes.
    void setSpeakerGain(uint32_t ssrc, int gainQ8);

    // ---- controls and meters (any thread)
    // Bad connection mode: deeper receive buffers (steadier sound, more delay) and a smaller, loss-expecting mic stream.
    void setBadNetwork(bool on) { badNet_ = on; }
    bool badNetwork() const { return badNet_.load(); }
    void setMuted(bool m) { muted_ = m; }
    void setDeafened(bool d) { deafened_ = d; }
    bool muted() const { return muted_; }
    bool deafened() const { return deafened_; }
    void setMicGainPercent(int p) { micGain_ = p < 0 ? 0 : p > 400 ? 400 : p; }
    void setMasterVolumePercent(int p) { masterVol_ = p < 0 ? 0 : p > 300 ? 300 : p; }
    void setEchoCancel(bool on) { echoWanted_ = on; aec_.setEnabled(on); }
    // Delay the platform adds between our speaker ring and the air plus the mic buffering (the echo canceller's delay hint). The
    // time audio waits in our own speaker ring is added on top, measured live. The canceller only works when this is about right.
    void setDeviceLatencyMs(int ms) { devLatencyMs_ = ms < 0 ? 0 : ms; }
    int micLevel() const { return micLevel_; }          // 0..100, peak of last frame after AEC and gain
    int micRawLevel() const { return micRawLevel_; }    // 0..100, peak before AEC and gain
    bool transmitting() const { return transmitting_; }
    bool isSpeaking(uint32_t ssrc, uint32_t nowMs) const;
    struct Stats { uint32_t framesSent = 0, micOverruns = 0, spkUnderruns = 0, spkOverflows = 0, packetsIn = 0, decodeErrors = 0, lost = 0; };
    Stats stats() const;

private:
    struct Speaker {
        std::atomic<uint32_t> ssrc{0};
        std::atomic<uint32_t> lastVoiceMs{0};
        bool used = false;
        int gainQ8 = 256;
        OpusDecoder* dec = nullptr;
        Jitter jitter;
        alignas(16) uint8_t mem[kOpusDecoderBytes];
    };
    Speaker* findSpeaker(uint32_t ssrc);
    Speaker* allocSpeaker(uint32_t ssrc);

    std::atomic<ExtraMixFn> extraFn_{nullptr};
    std::atomic<void*> extraCtx_{nullptr};
    std::atomic<bool> active_{false};
    std::atomic<bool> badNet_{false};
    bool encBad_ = false;
    std::atomic<bool> muted_{true}, deafened_{false}, transmitting_{false}, echoWanted_{true};
    std::atomic<int> micGain_{100}, masterVol_{100}, micLevel_{0}, micRawLevel_{0}, devLatencyMs_{40};
    double micRate_ = 32000;
    std::atomic<uint32_t> micRateGen_{0};

    // mic path
    SpscRing<int16_t, kMicRingSamples> mic_;
    RateConverter conv_;
    uint32_t seenRateGen_ = 0;
    int16_t inBuf_[256];
    size_t inPos_ = 0, inLen_ = 0;
    int16_t acc_[kEncodeFrame];
    size_t accN_ = 0;
    int holdFrames_ = 0;
    EchoCanceller aec_;
    OpusEncoder* enc_ = nullptr;
    alignas(16) uint8_t encMem_[kOpusEncoderBytes];

    // sound from other connections (pushExternal): a short queue, drained by the media thread
    struct ExtPacket { uint32_t ssrc = 0; uint16_t seq = 0; uint16_t len = 0; bool drop = false; uint8_t data[400]; };
    static constexpr int kExtQueue = 48;
    std::mutex extMu_;
    ExtPacket ext_[kExtQueue];
    int extHead_ = 0, extCount_ = 0;
    void drainExternal();

    // playback path
    Speaker speakers_[kMaxSpeakers];
    SpscRing<int16_t, kSpeakerRingFrames * 2> spk_;
    int32_t mix_[kPlayFrame];
    int16_t dec_[kPlayFrame];
    int16_t far_[kEncodeFrame];
    int16_t stereoOut_[kPlayFrame * 2];

    std::atomic<uint32_t> framesSent_{0}, micOverruns_{0}, spkUnderruns_{0}, spkOverflows_{0}, packetsIn_{0}, decodeErrors_{0}, lost_{0};
};

} // namespace voice
