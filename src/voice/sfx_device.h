// The speakers for sounds that play OUTSIDE a call (a call brings its own speaker device, see audio_device.h; during a call the
// sounds are mixed into that one by Engine::setExtraMix).
#pragma once
#include <memory>

#include "sfx.h"

namespace sfx {

class Device {
public:
    virtual ~Device() = default;
    virtual bool open(Mixer& mixer) = 0;   // starts calling mixer.mix() on the audio thread; false: no speakers
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
};

// The Wii U's (platform/sfx_wiiu.cpp); nullptr on a PC build.
std::unique_ptr<Device> makePlatformDevice();

} // namespace sfx
