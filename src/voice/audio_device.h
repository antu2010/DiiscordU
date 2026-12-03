// The hardware side of a call, behind one small interface: the Wii U implementation (GamePad mic through mic.rpl, speakers
// through SDL2/AX) lives in platform/; the tests use a fake or none at all.
#pragma once
#include <memory>

namespace voice {

class Engine;

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    // Starts capturing into engine.micRing() (and calls engine.setMicRate with the rate it measured) and playing from
    // engine.pullPlayback(). false: no microphone or no speaker could be opened (the call then runs listen-only or not at all).
    virtual bool start(Engine& engine) = 0;
    virtual void stop() = 0;
    virtual bool micWorking() const = 0;
    virtual bool speakerWorking() const = 0;
};

// The device for this platform: the GamePad mic + SDL2 speakers on the Wii U (platform/audio_wiiu.cpp), nullptr elsewhere.
std::unique_ptr<AudioDevice> makePlatformAudioDevice();

} // namespace voice
