// The Wii U speakers for sounds outside a call: SDL2's audio (the console's AX mixer), the same route the call audio takes
// (platform/audio_wiiu.cpp), opened only while something sounds.
//
// NOT VERIFIED ON HARDWARE, like the rest of the audio side: written against the same SDL calls the call audio already uses.
#include "../voice/sfx_device.h"

#ifdef __WIIU__

#include <cstring>

#include <SDL2/SDL.h>

#include "../util/log.h"

namespace sfx {
namespace {

class WiiUDevice : public Device {
public:
    ~WiiUDevice() override { close(); }

    bool open(Mixer& mixer) override {
        if (dev_) return true;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) { dcu::logf("[Sfx] SDL audio init failed: %s", SDL_GetError()); return false; }
        started_ = true;
        mixer_ = &mixer;
        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = kRate;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        want.callback = &WiiUDevice::callback;
        want.userdata = this;
        dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (dev_ == 0) {
            dcu::logf("[Sfx] could not open the speakers: %s", SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            started_ = false;
            return false;
        }
        SDL_PauseAudioDevice(dev_, 0);
        return true;
    }

    void close() override {
        if (dev_) { SDL_PauseAudioDevice(dev_, 1); SDL_CloseAudioDevice(dev_); dev_ = 0; }
        if (started_) { SDL_QuitSubSystem(SDL_INIT_AUDIO); started_ = false; }
    }

    bool isOpen() const override { return dev_ != 0; }

private:
    static void callback(void* self, Uint8* stream, int len) {
        memset(stream, 0, (size_t)len);
        Mixer* m = static_cast<WiiUDevice*>(self)->mixer_;
        if (m) m->mix(reinterpret_cast<int16_t*>(stream), (size_t)len / 4);
    }
    SDL_AudioDeviceID dev_ = 0;
    bool started_ = false;
    Mixer* mixer_ = nullptr;
};

} // namespace

std::unique_ptr<Device> makePlatformDevice() { return std::unique_ptr<Device>(new WiiUDevice()); }

} // namespace sfx

#else

namespace sfx {
std::unique_ptr<Device> makePlatformDevice() { return nullptr; }
}

#endif
