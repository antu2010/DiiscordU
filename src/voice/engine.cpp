#include "engine.h"

#include <cstdlib>
#include <cstring>

#include <opus.h>

#include "../util/log.h"

namespace voice {

namespace {
constexpr int kMicGate = 1036;          // peak of -30 dBFS: below this a frame is silence and is not sent
constexpr int kHoldFrames = 10;         // keep sending 200 ms after the last loud frame, so word endings are not clipped
constexpr size_t kSpeakerHighWater = (size_t)kPlayFrame * 5;   // stereo frames: above this the speaker ring is trimmed back
constexpr uint32_t kSpeakingHoldMs = 250;

inline int16_t clip16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
} // namespace

Engine& Engine::instance() {
    static Engine e;   // allocated once, for the life of the app
    return e;
}

Engine::Engine() {
    memset(inBuf_, 0, sizeof(inBuf_));
    memset(acc_, 0, sizeof(acc_));
    memset(mix_, 0, sizeof(mix_));
    memset(dec_, 0, sizeof(dec_));
    memset(far_, 0, sizeof(far_));
    conv_.configure(micRate_, kEncodeRate);
}

void Engine::release() {
#ifdef DCU_VOICE_LEAN
    if (active_) end();
    delete h_;
    h_ = nullptr;
#endif
}

bool Engine::begin() {
    if (active_) end();
#ifdef DCU_VOICE_LEAN
    if (!h_) {
        h_ = new (std::nothrow) Heavy();
        if (!h_) { dcu::logf("[Voice] not enough memory for the voice engine (%zu bytes)", sizeof(Heavy)); return false; }
    }
#endif
    if ((size_t)opus_encoder_get_size(1) > sizeof(h_->encMem) || (size_t)opus_decoder_get_size(1) > kOpusDecoderBytes) {
        dcu::logf("[Voice] Opus state needs %d / %d bytes, more than the %zu / %zu reserved", opus_encoder_get_size(1),
                  opus_decoder_get_size(1), sizeof(h_->encMem), kOpusDecoderBytes);
        return false;
    }
    enc_ = (OpusEncoder*)h_->encMem;
    if (opus_encoder_init(enc_, kEncodeRate, 1, OPUS_APPLICATION_VOIP) != OPUS_OK) return false;
    opus_encoder_ctl(enc_, OPUS_SET_BITRATE(32000));
    opus_encoder_ctl(enc_, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(enc_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(enc_, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(10));
    opus_encoder_ctl(enc_, OPUS_SET_DTX(0));
    for (Speaker& s : h_->speakers) { s.used = false; s.ssrc = 0; s.dec = nullptr; s.jitter.reset(); }
    h_->mic.skip(h_->mic.size());
    h_->spk.skip(h_->spk.size());
    inPos_ = inLen_ = accN_ = 0;
    holdFrames_ = 0;
    transmitting_ = false;
    deafened_ = false;
    micLevel_ = 0;
    micRawLevel_ = 0;
    conv_.configure(micRate_, kEncodeRate);
    seenRateGen_ = micRateGen_.load();
    framesSent_ = micOverruns_ = spkUnderruns_ = spkOverflows_ = packetsIn_ = decodeErrors_ = lost_ = 0;
    if (!aec_.start()) dcu::logf("[Voice] echo canceller unavailable; the mic will pick up the speakers");
    aec_.setEnabled(echoWanted_);
    active_ = true;
    return true;
}

void Engine::end() {
    active_ = false;
    aec_.stop();
    enc_ = nullptr;
    if (h_) for (Speaker& s : h_->speakers) { s.used = false; s.ssrc = 0; s.dec = nullptr; }
}

void Engine::setMicRate(double hz) {
    if (hz < 4000 || hz > 96000) return;
    micRate_ = hz;
    micRateGen_++;
}

// ------------------------------------------------------------------------------------------------ capture

Engine::Capture Engine::nextCapture(uint8_t* out, size_t cap, size_t* len) {
    if (!active_) return Capture::None;
    if (const bool bad = badNet_.load(); bad != encBad_) {   // bad connection mode: a smaller stream that expects losses
        encBad_ = bad;
        opus_encoder_ctl(enc_, OPUS_SET_BITRATE(bad ? 20000 : 32000));
        opus_encoder_ctl(enc_, OPUS_SET_PACKET_LOSS_PERC(bad ? 25 : 10));
    }
    if (seenRateGen_ != micRateGen_.load()) {   // the driver measured a different rate: rebuild the converter, drop what is half-converted
        seenRateGen_ = micRateGen_.load();
        conv_.configure(micRate_, kEncodeRate);
        accN_ = inPos_ = inLen_ = 0;
    }
    // A stalled media thread leaves the ring full of old audio: keep only the newest 120 ms.
    const size_t keep = (size_t)(micRate_ * 0.0005 * micMaxMs_.load());       // ms/2
    if (h_->mic.size() > keep * 2) { h_->mic.skip(h_->mic.size() - keep); micOverruns_++; inPos_ = inLen_ = 0; }

    while (accN_ < (size_t)kEncodeFrame) {
        if (inPos_ >= inLen_) {
            inLen_ = h_->mic.read(inBuf_, sizeof(inBuf_) / sizeof(inBuf_[0]));
            inPos_ = 0;
            if (inLen_ == 0) return Capture::None;
        }
        size_t used = 0;
        accN_ += conv_.process(inBuf_ + inPos_, inLen_ - inPos_, &used, acc_ + accN_, kEncodeFrame - accN_);
        inPos_ += used;
    }
    accN_ = 0;

    // Meter the resampled hardware input before AEC. If this is healthy while
    // micLevel() is near zero, the echo canceller is suppressing the near-end mic.
    int rawPeak = 0;
    for (int i = 0; i < kEncodeFrame; i++) {
        const int a = acc_[i] < 0 ? -acc_[i] : acc_[i];
        if (a > rawPeak) rawPeak = a;
    }
    micRawLevel_ = rawPeak * 100 / 32768;

    // The frame is complete: echo-cancel, gain, meter, gate.
    aec_.setDelayMs(devLatencyMs_ + (int)(h_->spk.size() / 2 * 1000 / kPlayRate));
    aec_.process(acc_, kEncodeFrame);
    const int gain = micGain_;
    int peak = 0;
    for (int i = 0; i < kEncodeFrame; i++) {
        int32_t v = gain == 100 ? acc_[i] : (int32_t)acc_[i] * gain / 100;
        acc_[i] = clip16(v);
        const int a = acc_[i] < 0 ? -acc_[i] : acc_[i];
        if (a > peak) peak = a;
    }
    micLevel_ = peak * 100 / 32768;
    if (muted_ || deafened_) { holdFrames_ = 0; transmitting_ = false; return Capture::Silent; }
    if (peak >= micGate_.load()) holdFrames_ = kHoldFrames;
    if (holdFrames_ <= 0) { transmitting_ = false; return Capture::Silent; }
    holdFrames_--;
    transmitting_ = true;
    const int n = opus_encode(enc_, acc_, kEncodeFrame, out, (opus_int32)cap);
    if (n <= 0) return Capture::Silent;
    *len = (size_t)n;
    framesSent_++;
    return Capture::Voice;
}

// ------------------------------------------------------------------------------------------------ playback

Engine::Speaker* Engine::findSpeaker(uint32_t ssrc) {
    if (!h_) return nullptr;
    for (Speaker& s : h_->speakers)
        if (s.used && s.ssrc.load() == ssrc) return &s;
    return nullptr;
}

Engine::Speaker* Engine::allocSpeaker(uint32_t ssrc) {
    Speaker* slot = nullptr;
    if (!h_) return nullptr;
    for (Speaker& s : h_->speakers) if (!s.used) { slot = &s; break; }
    if (!slot) for (Speaker& s : h_->speakers) if (!s.jitter.active()) { slot = &s; break; }   // evict one that has gone quiet
    if (!slot) return nullptr;
    slot->dec = (OpusDecoder*)slot->mem;
    if (opus_decoder_init(slot->dec, kPlayRate, 1) != OPUS_OK) return nullptr;
    slot->jitter.reset();
    slot->gainQ8 = 256;
    slot->lastVoiceMs = 0;
    slot->ssrc = ssrc;
    slot->used = true;
    return slot;
}

void Engine::pushPacket(uint32_t ssrc, uint16_t seq, const uint8_t* opus, size_t len, uint32_t nowMs) {
    if (!active_) return;
    Speaker* s = findSpeaker(ssrc);
    if (!s) s = allocSpeaker(ssrc);
    if (!s) return;
    packetsIn_++;
    s->jitter.push(seq, opus, len, nowMs);
}

void Engine::setSpeakerGain(uint32_t ssrc, int gainQ8) {
    if (Speaker* sp = findSpeaker(ssrc)) sp->gainQ8 = gainQ8 < 0 ? 0 : gainQ8 > 1024 ? 1024 : gainQ8;
}

void Engine::dropSpeaker(uint32_t ssrc) {
    Speaker* s = findSpeaker(ssrc);
    if (s) { s->used = false; s->ssrc = 0; s->jitter.reset(); }
}

void Engine::pushExternal(uint32_t ssrc, uint16_t seq, const uint8_t* opus, size_t len) {
    if (!h_ || !active_ || !opus || len == 0 || len > sizeof(ExtPacket::data)) return;
    std::lock_guard<std::mutex> l(extMu_);
    if (extCount_ >= kExtQueue) return;   // the call is not ticking (or far behind): better late than never means dropping
    ExtPacket& p = h_->ext[(extHead_ + extCount_) % kExtQueue];
    p.ssrc = ssrc; p.seq = seq; p.len = (uint16_t)len; p.drop = false;
    memcpy(p.data, opus, len);
    extCount_++;
}

void Engine::dropExternal(uint32_t ssrc) {
    if (!h_) return;
    std::lock_guard<std::mutex> l(extMu_);
    if (extCount_ >= kExtQueue) return;
    ExtPacket& p = h_->ext[(extHead_ + extCount_) % kExtQueue];
    p.ssrc = ssrc; p.len = 0; p.drop = true;
    extCount_++;
}

void Engine::drainExternal() {
    if (!h_) return;
    for (;;) {
        ExtPacket p;
        {
            std::lock_guard<std::mutex> l(extMu_);
            if (extCount_ == 0) return;
            p = h_->ext[extHead_];
            extHead_ = (extHead_ + 1) % kExtQueue;
            extCount_--;
        }
        if (p.drop) dropSpeaker(p.ssrc);
        else pushPacket(p.ssrc, p.seq, p.data, p.len, 0);
    }
}

void Engine::playbackTick(uint32_t nowMs) {
    if (!active_) return;
    drainExternal();
    const bool bad = badNet_.load();
    memset(mix_, 0, sizeof(mix_));
    bool any = false;
    for (Speaker& s : h_->speakers) {
        if (!s.used) continue;
        if (bad) s.jitter.setLimits(kJitterBadMin, kJitterBadMax);
        else s.jitter.setLimits(kJitterPrefill, kJitterAdaptMax);
        const uint8_t* data = nullptr;
        size_t len = 0;
        const Jitter::Result r = s.jitter.pop(&data, &len);
        if (r == Jitter::Nothing) continue;
        int n;
        if (r == Jitter::Frame) {
            n = opus_decode(s.dec, data, (opus_int32)len, dec_, kPlayFrame, 0);
            if (len > 3) s.lastVoiceMs = nowMs;                 // the 3-byte frame is Discord's "I stopped talking"
        } else {
            // Packet lost: when the next one is already here, recover the lost frame from the redundancy it carries (in-band FEC);
            // otherwise let Opus conceal it.
            const uint8_t* nd = nullptr;
            size_t nl = 0;
            if (s.jitter.peekNext(&nd, &nl) && nl > 3) n = opus_decode(s.dec, nd, (opus_int32)nl, dec_, kPlayFrame, 1);
            else n = opus_decode(s.dec, nullptr, 0, dec_, kPlayFrame, 0);
            if (n <= 0) n = opus_decode(s.dec, nullptr, 0, dec_, kPlayFrame, 0);
            lost_++;
        }
        if (n <= 0) { decodeErrors_++; continue; }
        if (n > kPlayFrame) n = kPlayFrame;
        any = true;
        for (int i = 0; i < n; i++) mix_[i] += (int32_t)dec_[i] * s.gainQ8 >> 8;
    }
    const int vol = masterVol_;
    const bool silent = deafened_ || !any;
    // far end for the echo canceller: what we are about to play, as 16 kHz mono (zeros when nothing plays, to keep it in step)
    for (int i = 0; i < kEncodeFrame; i++) {
        int32_t v = silent ? 0 : (mix_[3 * i] + mix_[3 * i + 1] + mix_[3 * i + 2]) / 3 * vol / 100;
        far_[i] = clip16(v);
    }
    aec_.bufferFarEnd(far_, kEncodeFrame);
    if (silent) { spkStreaming_ = false; return; }      // the speaker callback fills zeros by itself
    spkStreaming_ = true;

    if (h_->spk.size() > kSpeakerHighWater * 2) { h_->spk.skip(kPlayFrame * 2 * 2); spkOverflows_++; }   // the speaker clock is slower than ours: catch up
    int16_t* const stereo = stereoOut_;
    for (int i = 0; i < kPlayFrame; i++) {
        const int16_t v = clip16(mix_[i] * vol / 100);
        stereo[2 * i] = v;
        stereo[2 * i + 1] = v;
    }
    if (h_->spk.write(stereo, kPlayFrame * 2) < (size_t)kPlayFrame * 2) spkOverflows_++;
}

size_t Engine::pullPlayback(int16_t* stereo, size_t frames) {
    size_t got = 0;
    if (!h_) { memset(stereo, 0, frames * 2 * sizeof(int16_t)); return 0; }   // lean build: no call running
    if (!spkPrimed_ && h_->spk.size() >= (size_t)cushion_.load() * kPlayFrame * 2) spkPrimed_ = true;
    if (spkPrimed_) {
        got = h_->spk.read(stereo, frames * 2) / 2;
        if (got < frames) {
            // The ring ran dry in the middle of playing: a gap. Wait for the cushion to refill (half a block of audio followed by
            // silence, over and over, is what sounds robotic) and, if it keeps happening, make the cushion deeper.
            spkPrimed_ = false;
            if (active_ && spkStreaming_.load()) {
                spkUnderruns_++;
                if (++gapCount_ >= 2 && gapCalls_ < 500) {   // two gaps within ~10 s
                    gapCount_ = 0;
                    const int c = cushion_.load();
                    if (c < kCushionMax) cushion_ = c + 1;
                }
                if (gapCalls_ >= 500) gapCount_ = 1;
                gapCalls_ = 0;
                calmCalls_ = 0;
            }
        }
    }
    if (got < frames) memset(stereo + got * 2, 0, (frames - got) * 2 * sizeof(int16_t));
    if (gapCalls_ < 1000000) gapCalls_++;
    if (++calmCalls_ >= 3000 && cushion_.load() > kCushionMin) { cushion_--; calmCalls_ = 0; }   // ~60 s without a gap: back toward less delay
    if (ExtraMixFn fn = extraFn_.load()) { if (!deafened_) fn(extraCtx_.load(), stereo, frames); }
    return got;
}

bool Engine::isSpeaking(uint32_t ssrc, uint32_t nowMs) const {
    if (!h_) return false;
    for (const Speaker& s : h_->speakers)
        if (s.ssrc.load() == ssrc && s.used) return (uint32_t)(nowMs - s.lastVoiceMs.load()) < kSpeakingHoldMs;
    return false;
}

Engine::Stats Engine::stats() const {
    Stats s;
    s.framesSent = framesSent_; s.micOverruns = micOverruns_; s.spkUnderruns = spkUnderruns_; s.spkOverflows = spkOverflows_;
    s.packetsIn = packetsIn_; s.decodeErrors = decodeErrors_; s.lost = lost_;
    return s;
}

} // namespace voice
