// One still picture from the GamePad's camera, as a JPEG: starts the camera, lets it settle (exposure and white balance need a few
// frames), keeps the newest picture, stops the camera again, converts and encodes.
//
// Blocking (about a second): run it on a worker thread. The camera factory is injectable so the host tests can drive it.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../voice/video_send.h"

namespace app {

struct PhotoConfig {
    int settleFrames = 10;          // pictures thrown away before the one that is kept
    int timeoutMs = 4000;           // for the whole capture
    int quality = 88;               // JPEG
    std::function<std::unique_ptr<video::ICamera>()> makeCamera;   // empty = video::makePlatformCamera
    std::function<bool()> cancelled;
};

// true: `jpeg` holds the picture. false: `error` says why ("the camera is in use", "no camera", ...).
bool capturePhoto(const PhotoConfig& cfg, std::vector<uint8_t>& jpeg, int& width, int& height, std::string& error);

} // namespace app
