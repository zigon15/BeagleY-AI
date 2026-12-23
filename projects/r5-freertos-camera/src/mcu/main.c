#include "camera.h"
#include "sample_window.h"
#include "FreeRTOS.h"
#include "task.h"

static CameraReport report;
static FrameStore store;
static Camera camera = {.frames=&store,.report=&report};

static void inspect(void *ctx, FrameStore *frames, unsigned bank)
{
    (void)ctx;
    FrameHandle h = frameAcquireLatest(frames,bank,APPLICATION);
    const FrameInfo *f = frameInfo(frames,h);
    if (!f) return;
    const uint8_t *y = frameReadRange(frames,h,f->stride*(f->height/2)+f->width/2,1);
    MAILBOX->signature = y ? *y : 0;
    MAILBOX->lastUs = report.ispUs;
    sampleWindow(gtcLow(),gtcFrequency());
    frameRelease(frames,h,APPLICATION);
}

void sampleWorker(void)
{
    if (!cameraSubscribe(&camera,(FrameConsumer){inspect,NULL,1}) ||
        !cameraTaskStart(&camera) || !cameraRequest(&report,START_CAMERA,0,cameraWake)) return;
    while (report.state != CAMERA_FAILED) {
        if (report.state == CAMERA_LIVE) MAILBOX->state = 1;
        MAILBOX->errors = report.errors+report.skipped;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    MAILBOX->signature = report.stage;
}
