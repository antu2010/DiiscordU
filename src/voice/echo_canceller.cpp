#include "echo_canceller.h"

#include "modules/audio_processing/aecm/echo_control_mobile.h"

namespace voice {

bool EchoCanceller::start() {
    if (handle_) return true;
    handle_ = webrtc::WebRtcAecm_Create();
    if (!handle_) return false;
    webrtc::AecmConfig cfg;
    cfg.echoMode = 4;                           // the most aggressive of the five
    if (webrtc::WebRtcAecm_Init(handle_, kRate) != 0 || webrtc::WebRtcAecm_set_config(handle_, cfg) != 0) {
        webrtc::WebRtcAecm_Free(handle_);
        handle_ = nullptr;
        return false;
    }
    failures_ = 0;
    return true;
}

void EchoCanceller::stop() {
    if (!handle_) return;
    webrtc::WebRtcAecm_Free(handle_);
    handle_ = nullptr;
}

void EchoCanceller::setEnabled(bool on) {
    if (enabled_ == on) return;
    enabled_ = on;
    if (on && handle_ && webrtc::WebRtcAecm_Init(handle_, kRate) != 0) stop();   // an old echo path is not the new one
}

void EchoCanceller::bufferFarEnd(const int16_t* far, int count) {
    if (!handle_ || !enabled_ || count <= 0 || count % kChunk != 0) return;
    for (int o = 0; o + kChunk <= count; o += kChunk)
        if (webrtc::WebRtcAecm_BufferFarend(handle_, far + o, kChunk) != 0) failures_++;
}

void EchoCanceller::process(int16_t* mic, int count) {
    if (!handle_ || !enabled_ || count <= 0 || count % kChunk != 0) return;
    const int16_t hint = (int16_t)(delayMs_ < 0 ? 0 : delayMs_ > 500 ? 500 : delayMs_);
    for (int o = 0; o + kChunk <= count; o += kChunk) {
        int16_t out[kChunk];
        if (webrtc::WebRtcAecm_Process(handle_, mic + o, nullptr, out, kChunk, hint) != 0) { failures_++; continue; }
        for (int i = 0; i < kChunk; i++) mic[o + i] = out[i];
    }
}

} // namespace voice
