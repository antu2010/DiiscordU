#pragma once
#include <stdint.h>
#include <coreinit/thread.h>

// Minimal WUT camera API declarations for the host-side camera lifecycle test.
#ifdef __cplusplus
extern "C" {
#endif

#define CAMERA_WIDTH 640
#define CAMERA_PITCH 768
#define CAMERA_HEIGHT 480
#define CAMERA_Y_BUFFER_SIZE (CAMERA_PITCH * CAMERA_HEIGHT)
#define CAMERA_UV_BUFFER_SIZE (CAMERA_PITCH * CAMERA_HEIGHT / 2)
#define CAMERA_YUV_BUFFER_SIZE (CAMERA_Y_BUFFER_SIZE + CAMERA_UV_BUFFER_SIZE)
#define CAMERA_YUV_BUFFER_ALIGNMENT 256

typedef int CAMHandle;
typedef int CAMError;
typedef enum CamError {
    CAMERA_ERROR_OK = 0,
    CAMERA_ERROR_INVALID_ARG = -1,
    CAMERA_ERROR_NOT_READY = -6,
    CAMERA_ERROR_DEVICE_IN_USE = -12
} CamError;
typedef enum CamFps { CAMERA_FPS_15 = 0, CAMERA_FPS_30 = 1 } CamFps;
typedef enum CamStreamType { CAMERA_STREAM_TYPE_1 = 0 } CamStreamType;
typedef enum CamEventType { CAMERA_DECODE_DONE = 0, CAMERA_DRC_DETACH = 1 } CamEventType;

typedef struct CAMEventData {
    CamEventType eventType;
    union {
        struct {
            void* surfaceBuffer;
            CAMHandle handle;
            BOOL failed;
        } decode;
        struct {
            BOOL connected;
            CAMHandle handle;
        } detach;
        uint32_t args[3];
    };
} CAMEventData;
typedef void (*CAMEventHandler)(CAMEventData*);

typedef struct CAMMode { int forceDrc; CamFps fps; } CAMMode;
typedef struct CAMWorkMem { uint32_t size; void* pMem; } CAMWorkMem;
typedef struct CAMStreamInfo { CamStreamType type; uint32_t height; uint32_t width; } CAMStreamInfo;
typedef struct CAMSetupInfo {
    CAMStreamInfo streamInfo;
    CAMWorkMem workMem;
    CAMEventHandler eventHandler;
    CAMMode mode;
    uint32_t threadAffinity;
    uint8_t padding[0x10];
} CAMSetupInfo;
typedef struct CAMSurface {
    int32_t surfaceSize;
    void* surfaceBuffer;
    int32_t height, width, pitch, alignment, tileMode, pixelFormat;
} CAMSurface;

int32_t CAMGetMemReq(CAMStreamInfo*);
CAMError CAMCheckMemSegmentation(void*, uint32_t);
CAMHandle CAMInit(int, CAMSetupInfo*, CAMError*);
CAMError CAMOpen(CAMHandle);
CAMError CAMClose(CAMHandle);
void CAMExit(CAMHandle);
CAMError CAMSubmitTargetSurface(CAMHandle, CAMSurface*);

#ifdef __cplusplus
}
#endif
