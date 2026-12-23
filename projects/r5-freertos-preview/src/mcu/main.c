#include "camera.h"
#include "display.h"
#include "sample_window.h"
#include "FreeRTOS.h"
#include "task.h"

static CameraReport report;
static FrameStore store;
static Camera camera = {.frames=&store,.report=&report};
static DisplayChannel channel;
static uint32_t hz;

static void shown(uint32_t captured, uint32_t now)
{
    MAILBOX->lastUs = gtcToUsec(now-captured,hz);
    sampleWindow(now,hz);
}

void sampleWorker(void)
{
    hz = gtcFrequency();
    DisplayConfig config = {.channel=&channel,.frames=&store,.captured=shown,
        .buffers={(void *)0xb1000000U,(void *)0xb1800000U,(void *)0xb2000000U}};
    if (!hz || displayStart(&config) != RUNNING || !cameraTaskStart(&camera) ||
        !cameraRequest(&report,START_CAMERA,0,cameraWake)) return;
    DisplayFrame frame;
    if (!displayAcquire(&frame,NULL)) return;
    frame.video = (Canvas){0,0,WIDTH,HEIGHT,0};
    frame.videoOnly = true;
    if (!displayQueue(&frame,NULL,NULL)) return;
    /* DSS acquires the latest published NV12 frame on every refresh. */
    while (report.state != CAMERA_FAILED) {
        if (MAILBOX->count) MAILBOX->state = 1;
        MAILBOX->signature = channel.planes;
        MAILBOX->errors = channel.underflows+report.errors;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    MAILBOX->signature = report.stage;
}
