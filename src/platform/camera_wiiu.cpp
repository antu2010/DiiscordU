// The GamePad's camera (camera.rpl through wut's <camera/camera.h>): 640x480 NV12 pictures, 15 or 30 a second, delivered through an event
// callback. The library owns a work memory (CAMGetMemReq) and a few surfaces that we submit and that come back, filled, with
// CAMERA_DECODE_DONE; we hand each picture on and submit the surface again.
//
// The WUT CAMEventData definition exposes the completed NV12 pointer, instance handle and decode-failed flag directly. The camera must
// be opened before target surfaces are submitted; submitting them after CAMInit but before CAMOpen returns CAMERA_ERROR_NOT_READY.
#include "../voice/video_send.h"

#ifdef __WIIU__

#include <camera/camera.h>
#include <coreinit/cache.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../util/log.h"

namespace video {
namespace {

constexpr int kSurfaces = 3;     // queued with the library at any time: one being filled, one being read by us, one spare

class WiiUCamera;
WiiUCamera* g_camera = nullptr;  // the library's event callback has no user pointer

class WiiUCamera : public ICamera {
public:
    ~WiiUCamera() override { stop(); }

    bool start(FrameFn onFrame, std::string* error) override {
        if (handle_ >= 0) return true;
        onFrame_ = std::move(onFrame);

        CAMStreamInfo info = {};
        info.type = CAMERA_STREAM_TYPE_1;
        info.width = CAMERA_WIDTH;
        info.height = CAMERA_HEIGHT;
        const int need = CAMGetMemReq(&info);
        if (need <= 0) return fail(error, "the camera library did not say how much memory it needs (" + std::to_string(need) + ")");
        work_ = memalign(256, (size_t)need);
        if (!work_) return fail(error, "no memory for the camera library");

        CAMSetupInfo setup = {};
        setup.streamInfo = info;
        setup.workMem.pMem = work_;
        setup.workMem.size = (uint32_t)need;
        setup.eventHandler = &WiiUCamera::event;
        setup.mode.fps = CAMERA_FPS_30;
        setup.threadAffinity = OS_THREAD_ATTRIB_AFFINITY_ANY;
        if (CAMCheckMemSegmentation(work_, (uint32_t)need) != CAMERA_ERROR_OK) { release(); return fail(error, "the camera work memory is not usable"); }

        CAMError err = CAMERA_ERROR_OK;
        handle_ = CAMInit(0, &setup, &err);
        if (handle_ < 0 || err != CAMERA_ERROR_OK) {
            const int e = (int)err;
            release();
            return fail(error, std::string("CAMInit failed (") + std::to_string(e) + (e == CAMERA_ERROR_DEVICE_IN_USE ? ", the camera is in use" : "") + ")");
        }
        g_camera = this;
        for (int i = 0; i < kSurfaces; i++) {
            buf_[i] = memalign(CAMERA_YUV_BUFFER_ALIGNMENT, CAMERA_YUV_BUFFER_SIZE);
            if (!buf_[i]) { stop(); return fail(error, "no memory for the camera pictures"); }
            memset(buf_[i], 0, CAMERA_YUV_BUFFER_SIZE);
            initSurface(i);
        }

        // CAMSubmitTargetSurface returns CAMERA_ERROR_NOT_READY (-6) until CAMOpen succeeds.
        const CAMError openError = CAMOpen(handle_);
        if (openError != CAMERA_ERROR_OK) {
            stop();
            return fail(error, "CAMOpen failed (" + std::to_string((int)openError) + ")");
        }
        open_ = true;

        // Queue the first frames only after the camera is recording. Keep each descriptor alive for the lifetime of the queued surface.
        for (int i = 0; i < kSurfaces; i++) {
            if (!submit(i)) {
                stop();
                return fail(error, "CAMSubmitTargetSurface failed for initial surface " + std::to_string(i));
            }
        }
        dcu::logf("[Camera] opened; queued %d capture surfaces", kSurfaces);
        return true;
    }

    void stop() override {
        if (open_) { CAMClose(handle_); open_ = false; }
        if (handle_ >= 0) { CAMExit(handle_); handle_ = -1; }
        if (g_camera == this) g_camera = nullptr;
        release();
    }

private:
    static bool fail(std::string* e, const std::string& s) { if (e) *e = s; dcu::logf("[Camera] %s", s.c_str()); return false; }

    void release() {
        for (int i = 0; i < kSurfaces; i++) { free(buf_[i]); buf_[i] = nullptr; }
        free(work_);
        work_ = nullptr;
    }

    void initSurface(int i) {
        // The descriptor outlives every submission; the event returns surfaceBuffer, which identifies this allocation.
        CAMSurface& s = surf_[i];
        memset(&s, 0, sizeof(s));
        s.surfaceSize = CAMERA_YUV_BUFFER_SIZE;
        s.surfaceBuffer = buf_[i];
        s.width = CAMERA_WIDTH;
        s.height = CAMERA_HEIGHT;
        s.pitch = CAMERA_PITCH;
        s.alignment = CAMERA_YUV_BUFFER_ALIGNMENT;
        s.tileMode = 0;        // linear
        s.pixelFormat = 0;     // NV12
    }

    bool submit(int i) {
        if (handle_ < 0 || !open_ || !buf_[i]) return false;
        const CAMError e = CAMSubmitTargetSurface(handle_, &surf_[i]);
        if (e != CAMERA_ERROR_OK) {
            dcu::logf("[Camera] CAMSubmitTargetSurface(surface %d) returned %d", i, (int)e);
            return false;
        }
        return true;
    }

    static void event(CAMEventData* d) {
        WiiUCamera* self = g_camera;
        if (!self || !d) return;
        if (d->eventType == CAMERA_DECODE_DONE) self->decodeDone(d);
        else if (d->eventType == CAMERA_DRC_DETACH) dcu::logf("[Camera] the GamePad was detached");
    }

    void decodeDone(const CAMEventData* d) {
        const int eventIndex = events_++;
        if (eventIndex < 8) {
            dcu::logf("[Camera] decode event %d: handle=%d surface=%p failed=%d",
                      eventIndex, (int)d->decode.handle, d->decode.surfaceBuffer, (int)d->decode.failed);
        }

        if (d->decode.handle != handle_) {
            if (badHandles_++ < 4)
                dcu::logf("[Camera] ignoring decode event for handle %d (ours is %d)",
                          (int)d->decode.handle, (int)handle_);
            return;
        }
        if (d->decode.failed) {
            if (failedFrames_++ < 8) dcu::logf("[Camera] camera reported a failed decode");
            return;
        }
        if (!d->decode.surfaceBuffer) {
            if (unmatched_++ < 4) dcu::logf("[Camera] successful decode event has a null surfaceBuffer");
            return;
        }

        int i = -1;
        for (int n = 0; n < kSurfaces; n++) {
            if (d->decode.surfaceBuffer == buf_[n]) { i = n; break; }
        }
        if (i < 0) {
            if (unmatched_++ < 4)
                dcu::logf("[Camera] completed surface %p is not one of our capture buffers", d->decode.surfaceBuffer);
            return;
        }
        picture(i);
    }

    void picture(int i) {
        uint8_t* base = (uint8_t*)buf_[i];
        DCInvalidateRange(base, CAMERA_YUV_BUFFER_SIZE);      // the hardware wrote it behind the CPU's cache
        Nv12 f;
        f.y = base;
        f.uv = base + CAMERA_Y_BUFFER_SIZE;
        f.yPitch = f.uvPitch = CAMERA_PITCH;
        f.width = CAMERA_WIDTH;
        f.height = CAMERA_HEIGHT;
        if (onFrame_) onFrame_(f);
        if (!submit(i)) {
            if (resubmitErrors_++ < 8) dcu::logf("[Camera] could not requeue capture surface %d", i);
        }
    }

    FrameFn onFrame_;
    CAMHandle handle_ = -1;
    bool open_ = false;
    void* work_ = nullptr;
    void* buf_[kSurfaces] = {};
    CAMSurface surf_[kSurfaces] = {};
    int events_ = 0, unmatched_ = 0, failedFrames_ = 0, badHandles_ = 0, resubmitErrors_ = 0;
};

} // namespace

std::unique_ptr<ICamera> makePlatformCamera() { return std::unique_ptr<ICamera>(new WiiUCamera()); }

} // namespace video

#else

namespace video {
std::unique_ptr<ICamera> makePlatformCamera() { return nullptr; }
}

#endif
