#pragma once
#include "mailbox.h"

bool cameraTaskStart(void);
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
