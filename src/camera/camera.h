#pragma once
#include "geometry.h"
#include "frame.h"
#include "camera_controls.h"
#include "coherence.h"

enum VissStage { VISS_SUBMIT = 24, VISS_WAIT, VISS_DEQUEUE, VISS_EVENT, VISS_CLOSE, VISS_CALLBACK };
#define DPC_COUNT_PENDING UINT32_MAX
typedef struct {
    uint32_t stage, elapsedUs, cfaMode, cfaRegister, dpc, control;
    uint32_t rawStatus, noiseStatus, topStatus, lseError, lseIdle;
} VissFailure;
typedef struct {
    volatile uint32_t request, done, action, state, sensor, captured, errors, skipped;
    volatile uint32_t shown, latencyUs, fps10, stage, code, value, ispUs;
    volatile uint32_t drops, overflows, crc, ecc, ispErrors;
    volatile uint32_t yBitsBefore, yBitsAfter, colorConfig;
    volatile CameraSettings settings;
    volatile CameraReading reading;
    volatile uint32_t samples, meterErrors, bars;
    volatile uint32_t fitPhase, fitMs, fitFrames;
    /* Effective DpcMode after hardware enable readback. The 16-bit count
     * is pending until the first completed frame with the new curve. */
    volatile uint32_t dpcActive, dpcCount, noiseLevel;
    /* Alternate sums so consumers can sample a complete count/time pair. */
    volatile uint32_t ispFrames, ispTotalUs[2];
    VissFailure failure;
} CameraReport;
enum CameraState { CAMERA_IDLE, CAMERA_PROBED, CAMERA_STARTING, CAMERA_LIVE, CAMERA_PATTERN, CAMERA_FAILED };

typedef void (*FrameReady)(void *context, FrameStore *frames, unsigned bank);
typedef struct { FrameReady ready; void *context; unsigned period; } FrameConsumer;
typedef struct {
    CameraReport *report;
    FrameStore *frames;
    FrameConsumer consumers[4];
    unsigned count;
    bool active;
} Camera;

/* Configure before starting. Notifications run on the camera task; acquire
 * a loan before queueing work, or just wake a latest-frame reader. */
static inline bool cameraSubscribe(Camera *camera, FrameConsumer c)
{
    if (!camera || camera->active || !c.ready || camera->count >= 4) return false;
    camera->consumers[camera->count++] = c;
    return true;
}

static inline void cameraPublish(Camera *camera, unsigned bank, uint32_t seq)
{
    for (unsigned i = 0; i < camera->count; ++i) {
        FrameConsumer c = camera->consumers[i];
        if (!c.period || !(seq%c.period)) c.ready(c.context,camera->frames,bank);
    }
}

bool cameraTaskStart(Camera *camera);
void cameraWake(void);
/* Single command producer. Completion and status are published by the
 * camera task. Remote controllers supply their own IPC doorbell. */
static inline bool cameraRequest(CameraReport *report, enum CameraAction action,
                                 uint32_t value, void (*wake)(void))
{
    if (!report || !wake || report->request != report->done) return false;
    report->action = action;
    report->value = value;
    sharedFence();
    ++report->request;
    wake();
    return true;
}
int32_t ispOpen(CameraReport *report, const CameraSettings *settings);
int32_t ispAdjust(const CameraSettings *settings);
const uint16_t *ispStatistics(void);
int32_t ispProcess(FrameHandle raw, FrameHandle video);

static const FrameInfo rawFormat = {WIDTH, HEIGHT, WIDTH*2, RGGB10, 0, 0};
static const FrameInfo videoFormat = {WIDTH, HEIGHT, WIDTH, NV12, 0, 0};

/* Drop a conversion if all processed slots are held by readers. A timed-out
 * device might still own both slots; quarantine those loans until reset. */
static inline int32_t processLatest(FrameStore *frames, CameraReport *report,
                                   int32_t (*process)(FrameHandle, FrameHandle))
{
    FrameHandle input = frameAcquireLatest(frames,RAW_CAPTURE,PROCESSOR);
    const FrameInfo *source = frameInfo(frames,input);
    if (!source) return -1;
    FrameHandle out = frameBegin(frames,VIDEO,videoFormat);
    if (out.generation) {
        int32_t rc = process(input,out);
        if (rc) return rc;
        if (!framePublish(frames,out,source->id,source->timestamp)) return -1;
    } else {
        ++report->skipped;
    }
    frameRelease(frames,input,PROCESSOR);
    return 0;
}
