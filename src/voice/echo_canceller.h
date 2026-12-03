// Echo cancellation (WebRTC's AECM, the mobile one: fixed point, cheap) for the GamePad's microphone, which hears whatever
// the TV and the GamePad speakers play. Both sides run on the media thread, so nothing here locks.
//
// Feed it what you PLAY (far end, 16 kHz mono) with bufferFarEnd(), then clean what the mic HEARD (near end) with process().
// The state is created once per call (WebRtcAecm_Create allocates, once) and freed when the call ends.
#pragma once
#include <cstdint>

namespace voice {

class EchoCanceller {
public:
    static constexpr int kRate = 16000;
    static constexpr int kChunk = 160;          // AECM takes 80 or 160 samples at a time
    ~EchoCanceller() { stop(); }
    bool start();
    void stop();
    bool running() const { return handle_ != nullptr; }
    void setEnabled(bool on);
    bool enabled() const { return enabled_; }
    void setDelayMs(int ms) { delayMs_ = ms; }  // estimated speaker -> mic delay (hint, 0..500)
    void bufferFarEnd(const int16_t* far, int count);   // count: a multiple of kChunk
    void process(int16_t* mic, int count);              // in place, count: a multiple of kChunk
private:
    void* handle_ = nullptr;
    bool enabled_ = true;
    int delayMs_ = 40;
    int failures_ = 0;
};

} // namespace voice
