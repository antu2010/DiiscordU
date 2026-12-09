// The Wii U side of a call: the GamePad microphone (mic.rpl, through wut's <mic/mic.h>) and the speakers (SDL2's audio, which sits on
// the console's AX mixer; the same route Ufin plays its audio through).
//
// Memory: the mic's work buffer is a static array; the speaker callback reads straight from the Engine's preallocated ring. Nothing
// here allocates while a call runs.
//
// NOT VERIFIED ON HARDWARE (it is written against wut's documented API and could not be run when it was written): three things to
// check on the first call, all of them logged ("[Audio] ..."): the mic's sample rate (measured here, not assumed), what MICStatus's
// bufferPos / availableData mean (kBufferPosIsWriteHead below flips the reading), and the speaker delay the echo canceller is told about.
#include "../voice/audio_device.h"

#ifdef __WIIU__

#include <atomic>
#include <cstring>

#include <SDL2/SDL.h>
#include <coreinit/thread.h>
#include <mic/mic.h>

#include "../net/net_time.h"
#include "../util/log.h"
#include "../util/thread.h"
#include "../voice/engine.h"

namespace voice {
namespace {

// MICGetStatus reports `availableData` samples ready and `bufferPos`. Whether bufferPos is where the unread data STARTS or where the
// hardware is WRITING now is not documented: if the first seconds of a call sound like stutter or old audio, flip this.
constexpr bool kBufferPosIsWriteHead = false;
constexpr uint32_t kMicSamples = 0x4000;               // the work buffer holds at least 0x2800 samples; this is a power of two above that
constexpr int kPollMs = 8;
constexpr int kCalibrateMs = 1200;                     // measure the real sample rate over this long before sending anything
constexpr int kSpeakerBufferSamples = 1024;            // 21 ms per SDL callback: small enough for a call, large enough not to underrun

alignas(64) int16_t g_micBuffer[kMicSamples];
MICWorkMemory g_micWork;

class WiiUAudio : public AudioDevice {
public:
    bool start(Engine& engine) override {
        engine_ = &engine;
        micOk_ = startMic();
        spkOk_ = startSpeaker();
        // The echo canceller needs to know how long speaker output takes to come back into the mic: SDL's two buffers plus the mic's
        // polling and internal buffering. A rough figure; the canceller tracks the rest by itself.
        engine.setDeviceLatencyMs(2 * kSpeakerBufferSamples * 1000 / 48000 + 40);
        dcu::logf("[Audio] mic %s, speaker %s", micOk_ ? "on" : "unavailable", spkOk_ ? "on" : "unavailable");
        return micOk_ || spkOk_;
    }

    void stop() override {
        micRun_ = false;
        micThread_.join();
        if (micOpen_) {
            MICClose(micHandle_);
            MICUninit(micHandle_);
            micOpen_ = false;
        }
        if (dev_) {
            SDL_PauseAudioDevice(dev_, 1);
            SDL_CloseAudioDevice(dev_);
            dev_ = 0;
        }
        if (sdlStarted_) { SDL_QuitSubSystem(SDL_INIT_AUDIO); sdlStarted_ = false; }
        micOk_ = spkOk_ = false;
    }

    bool micWorking() const override { return micOk_; }
    bool speakerWorking() const override { return spkOk_; }

private:
    bool startSpeaker() {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { dcu::logf("[Audio] SDL audio init failed: %s", SDL_GetError()); return false; }
        sdlStarted_ = true;
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = kPlayRate;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = kSpeakerBufferSamples;
        want.callback = &WiiUAudio::speakerCallback;
        want.userdata = this;
        dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);   // no changes allowed: we hand it 48 kHz stereo and it must take it
        if (dev_ == 0) { dcu::logf("[Audio] could not open the speakers: %s", SDL_GetError()); return false; }
        SDL_PauseAudioDevice(dev_, 0);
        return true;
    }

    static void speakerCallback(void* self, Uint8* stream, int len) {
        WiiUAudio* a = static_cast<WiiUAudio*>(self);
        a->engine_->pullPlayback(reinterpret_cast<int16_t*>(stream), (size_t)len / 4);   // 4 bytes per stereo frame; zero-fills what is missing
    }

    bool startMic() {
        memset(&g_micWork, 0, sizeof(g_micWork));
        g_micWork.sampleMaxCount = kMicSamples;
        g_micWork.sampleBuffer = g_micBuffer;
        MICError err = MIC_ERROR_OK;
        micHandle_ = MICInit(MIC_INSTANCE_0, 0, &g_micWork, &err);
        if (micHandle_ < 0 || err != MIC_ERROR_OK) { dcu::logf("[Audio] MICInit failed (%d)", (int)err); return false; }
        if (MICOpen(micHandle_) != MIC_ERROR_OK) { dcu::logf("[Audio] MICOpen failed"); MICUninit(micHandle_); return false; }
        micOpen_ = true;
        micRun_ = true;
        if (!micThread_.start(&WiiUAudio::micEntry, this, 64 * 1024, 14)) { micRun_ = false; return false; }
        return true;
    }

    static void micEntry(void* self) { static_cast<WiiUAudio*>(self)->micLoop(); }

    void micLoop() {
        const int64_t t0 = nettime::nowMs();
        uint64_t total = 0;
        bool calibrated = false;
        int logged = 0;
        int16_t chunk[512];
        while (micRun_) {
            MICStatus st;
            if (MICGetStatus(micHandle_, &st) == MIC_ERROR_OK && st.availableData > 0) {
                uint32_t avail = (uint32_t)st.availableData;
                if (avail > kMicSamples) avail = kMicSamples;
                if (logged < 5) { dcu::logf("[Audio] mic status: available %u, bufferPos %u", (unsigned)st.availableData, (unsigned)st.bufferPos); logged++; }
                uint32_t pos = kBufferPosIsWriteHead ? (uint32_t)((st.bufferPos + kMicSamples - avail) % kMicSamples) : (uint32_t)(st.bufferPos % kMicSamples);
                uint32_t left = avail;
                while (left > 0) {
                    const uint32_t n = left > 512 ? 512 : left;
                    for (uint32_t i = 0; i < n; i++) chunk[i] = g_micBuffer[(pos + i) % kMicSamples];
                    pos = (pos + n) % kMicSamples;
                    left -= n;
                    total += n;
                    if (calibrated) engine_->micRing().write(chunk, n);   // until the rate is known the audio is dropped, not mis-pitched
                }
                MICSetDataConsumed(micHandle_, avail);
            }
            if (!calibrated && nettime::nowMs() - t0 >= kCalibrateMs) {
                const double measured = (double)total * 1000.0 / (double)(nettime::nowMs() - t0);
                static const double known[] = {8000, 16000, 32000, 48000};
                double rate = measured;
                for (double k : known) if (measured > k * 0.85 && measured < k * 1.15) rate = k;   // snap to the nominal rate when close
                dcu::logf("[Audio] mic rate measured %.0f Hz, using %.0f Hz", measured, rate);
                engine_->setMicRate(rate);
                calibrated = true;
            }
            nettime::sleepMs(kPollMs);
        }
    }

    Engine* engine_ = nullptr;
    MICHandle micHandle_ = -1;
    bool micOpen_ = false, micOk_ = false, spkOk_ = false, sdlStarted_ = false;
    std::atomic<bool> micRun_{false};
    util::Thread micThread_;
    SDL_AudioDeviceID dev_ = 0;
};

} // namespace

std::unique_ptr<AudioDevice> makePlatformAudioDevice() { return std::unique_ptr<AudioDevice>(new WiiUAudio()); }

} // namespace voice

#else

namespace voice {
std::unique_ptr<AudioDevice> makePlatformAudioDevice() { return nullptr; }   // a PC build (the host tests): no hardware
}

#endif
