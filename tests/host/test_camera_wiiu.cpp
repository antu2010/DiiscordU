#include "check.h"

#include <cstdio>
#include <string>
#include <vector>

#include <camera/camera.h>
#include <coreinit/cache.h>
#include "voice/video_send.h"

namespace {
CAMEventHandler g_eventHandler = nullptr;
bool g_open = false;
bool g_submittedBeforeOpen = false;
int g_submitCount = 0;
int g_closeCount = 0;
std::vector<CAMSurface*> g_submittedSurfaces;
}

extern "C" int32_t CAMGetMemReq(CAMStreamInfo*) { return 4096; }
extern "C" CAMError CAMCheckMemSegmentation(void*, uint32_t) { return CAMERA_ERROR_OK; }
extern "C" CAMHandle CAMInit(int, CAMSetupInfo* setup, CAMError* error) {
    g_eventHandler = setup->eventHandler;
    *error = CAMERA_ERROR_OK;
    return 7;
}
extern "C" CAMError CAMOpen(CAMHandle) {
    g_open = true;
    return CAMERA_ERROR_OK;
}
extern "C" CAMError CAMClose(CAMHandle) {
    g_open = false;
    ++g_closeCount;
    return CAMERA_ERROR_OK;
}
extern "C" void CAMExit(CAMHandle) {}
extern "C" CAMError CAMSubmitTargetSurface(CAMHandle, CAMSurface* surface) {
    if (!g_open) {
        g_submittedBeforeOpen = true;
        return CAMERA_ERROR_NOT_READY;
    }
    ++g_submitCount;
    g_submittedSurfaces.push_back(surface);
    return CAMERA_ERROR_OK;
}
extern "C" void DCInvalidateRange(void*, uint32_t) {}

namespace dcu {
void logf(const char* fmt, ...) { (void)fmt; }
}

int main() {
    auto camera = video::makePlatformCamera();
    int frames = 0;
    std::string error;
    CHECK(camera != nullptr);
    CHECK(camera->start([&](const video::Nv12& frame) {
        CHECK(frame.y != nullptr);
        CHECK(frame.uv != nullptr);
        CHECK_EQ(frame.width, CAMERA_WIDTH);
        CHECK_EQ(frame.height, CAMERA_HEIGHT);
        ++frames;
    }, &error));

    // The three initial surfaces must be submitted only after CAMOpen succeeds.
    CHECK(g_open);
    CHECK(!g_submittedBeforeOpen);
    CHECK_EQ(g_submitCount, 3);
    CHECK_EQ(g_submittedSurfaces.size(), 3u);
    CHECK(g_eventHandler != nullptr);

    // Failed decodes and events for another handle must never reach the encoder callback.
    CAMEventData event{};
    event.eventType = CAMERA_DECODE_DONE;
    event.decode.surfaceBuffer = g_submittedSurfaces[0]->surfaceBuffer;
    event.decode.handle = 7;
    event.decode.failed = 1;
    g_eventHandler(&event);
    CHECK_EQ(frames, 0);

    event.decode.failed = 0;
    event.decode.handle = 99;
    g_eventHandler(&event);
    CHECK_EQ(frames, 0);

    // A successful frame must reach VideoSender's callback and its surface must be requeued.
    event.decode.handle = 7;
    g_eventHandler(&event);
    CHECK_EQ(frames, 1);
    CHECK_EQ(g_submitCount, 4);
    CHECK(g_submittedSurfaces.back() == g_submittedSurfaces[0]);

    camera->stop();
    CHECK(!g_open);
    CHECK_EQ(g_closeCount, 1);
    return check::finish("camera_wiiu lifecycle");
}
