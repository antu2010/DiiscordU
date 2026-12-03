#include "photo_capture.h"

#include <mutex>

#include "../net/net_time.h"
#include "../util/photo.h"
#include "../voice/video.h"

namespace app {

bool capturePhoto(const PhotoConfig& cfg, std::vector<uint8_t>& jpeg, int& width, int& height, std::string& error) {
    jpeg.clear();
    std::unique_ptr<video::ICamera> cam = cfg.makeCamera ? cfg.makeCamera() : video::makePlatformCamera();
    if (!cam) { error = "This console build has no camera"; return false; }

    std::mutex mu;
    video::Picture latest;
    int frames = 0;
    std::string startError;
    // The picture is only valid during the callback: convert to RGBA there (the camera thread), keep the newest.
    const bool started = cam->start([&](const video::Nv12& f) {
        video::Picture p;
        video::nv12ToRgba(f, 1, p);
        std::lock_guard<std::mutex> l(mu);
        latest = std::move(p);
        frames++;
    }, &startError);
    if (!started) { error = startError.empty() ? "The camera did not start" : startError; return false; }

    const int64_t t0 = nettime::nowMs();
    bool got = false;
    while (nettime::nowMs() - t0 < cfg.timeoutMs) {
        if (cfg.cancelled && cfg.cancelled()) break;
        {
            std::lock_guard<std::mutex> l(mu);
            if (frames > cfg.settleFrames) { got = true; break; }
        }
        nettime::sleepMs(15);
    }
    cam->stop();   // after this no callback runs
    if (!got) { error = (cfg.cancelled && cfg.cancelled()) ? "Cancelled" : "The camera gave no picture (is a call using it?)"; return false; }
    std::lock_guard<std::mutex> l(mu);
    width = latest.width;
    height = latest.height;
    if (!util::encodeJpeg(latest.rgba.data(), latest.width, latest.height, cfg.quality, jpeg)) { error = "Could not encode the picture"; return false; }
    return true;
}

} // namespace app
