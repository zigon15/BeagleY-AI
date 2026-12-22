#include "ti_drivers_config.h"
#include "ti_drivers_open_close.h"
#include "ti_board_config.h"
#include "FreeRTOS.h"
#include "task.h"
#include <kernel/dpl/CacheP.h>
#include "gtc_time.h"
#include "ipc.h"
#include "display.h"
#include "render.h"
#include "camera.h"

/* Cacheable DDR, outside the SDK's WKUP/MCU images, mailbox and SBL buffer.
 * Reserve 8 MiB per 1920x1080 XRGB8888 surface. */
_Static_assert(sizeof(Surface) <= 0x800000, "framebuffer overlap");
static Renderer renderer;
static StaticTask_t task;
static StackType_t stack[4096] __attribute__((aligned(32)));

static enum DisplayState renderFrames(uint32_t hz)
{
    uint32_t sequence = MAILBOX->consumed + 1, renderTicks = 0;
    while (MAILBOX->initRequest == MAILBOX->initDone) {
        if (!waitForSequence(&MAILBOX->submitted, sequence))
            continue;
        unsigned slot = (sequence-1) % BATCH_SLOTS;
        const FrameSample *input = &MAILBOX->sample[slot];
        uint32_t dequeued = gtcLow();
        Batch *batch = payloadSlot(slot);
        /* WKUP has written back this isolated slot. Invalidate before
         * reading even the header and include that cost in render time. */
        CacheP_inv(batch,sizeof(CachedSlot),CacheP_TYPE_ALLD);
        uint32_t invalidate = gtcLow()-dequeued;
        if (batch->flags & BEGIN_FRAME) {
            renderTicks = 0;
            renderer.sample = (FrameSample){.ticket=input->ticket, .diagnostics=input->diagnostics};
            renderer.sample.ticks[QUEUE_WAIT] = dequeued - MAILBOX->submitTime[slot];
            renderer.timer = input->ticket ? gtcLow : NULL;
            if (!displayAcquire(&renderer))
                return FLIP_ERROR;
            MAILBOX->queueUs = gtcToUsec(gtcLow() - MAILBOX->submitTime[slot], hz);
            /* Mailbox pacing uses first-batch acquisition. Slot ownership
             * remains with MCU until consumed advances in either mode. */
            MAILBOX->startedBatch = sequence;
            if (MAILBOX->mode == PRESENT_MAILBOX)
                notifyPeer();
        }
        uint32_t start = gtcLow();
        if (!renderBatch(&renderer, batch))
            return COMMAND_ERROR;
        renderTicks += invalidate + gtcLow() - start;
        if (!renderer.open && renderer.sample.ticket) {
            /* Producer timings become complete only in the final batch. */
            renderer.sample.start = input->start;
            for (unsigned i = SIGNAL; i <= RING_WAIT; ++i)
                renderer.sample.ticks[i] = input->ticks[i];
        }
        barrier();
        MAILBOX->consumed = sequence++;
        notifyPeer();
        if (renderer.open)
            continue;
        /* Clean the small R5F data cache instead of walking all 8 MiB. */
        start = gtcLow();
        CacheP_wbAll(CacheP_TYPE_ALLD);
        __asm__ volatile ("dsb sy" ::: "memory");
        renderer.sample.ticks[CLEAN] = gtcLow() - start;
        renderTicks += renderer.sample.ticks[CLEAN];
        renderer.sample.ticks[RENDER_TIME] = renderTicks;
        MAILBOX->renderUs = gtcToUsec(renderTicks, hz);
        if (!displayQueue(&renderer))
            return FLIP_ERROR;
        yieldToMonitor();
    }
    return STARTING;
}

static void renderTask(void *arg)
{
    (void)arg;
    portTASK_USES_FLOATING_POINT();
    Drivers_open();
    uint32_t hz = gtcFrequency();
    if (!startMonitor() || !listenForFrames() || !hz) {
        MAILBOX->state = MCU_ERROR;
        vTaskDelete(NULL);
    }
    if (!cameraTaskStart()) MAILBOX->camera.state = CAMERA_FAILED;
    for (;;) {
        waitForInit();
        uint32_t attempt = MAILBOX->initRequest;
        MAILBOX->state = STARTING;
        /* The producer is stopped. Retire any partial frame left by a
         * previous error without resetting the monotonic ring counters. */
        MAILBOX->consumed = MAILBOX->submitted;
        MAILBOX->startedBatch = MAILBOX->submitted;
        renderInit(&renderer, (uint32_t *)0xb1000000U, (uint32_t *)0xb1800000U,
                    (uint32_t *)0xb3000000U, (uint32_t *)0xb2000000U, (uint32_t *)0xb2800000U);
        renderer.frames = &MAILBOX->frames;
        enum DisplayState result = displayStart(&renderer);
        if (result == RUNNING) {
            MAILBOX->state = RUNNING;
            barrier();
            MAILBOX->initDone = attempt;
            result = renderFrames(hz);
        }
        displayStop();
        MAILBOX->state = result;
        barrier();
        MAILBOX->initDone = attempt;
        notifyPeer();
    }
}

int main(void)
{
    /* The startup hook has installed the non-cacheable MPU mapping.
     * System_init requests peripheral clocks through the WKUP SCI Server. */
    MAILBOX->state = STARTING;
    while (!MAILBOX->services) {}
    barrier();
    System_init();
    Board_init();
    TaskHandle_t handle = xTaskCreateStatic(renderTask, "render", 4096, NULL,
                                            configMAX_PRIORITIES-4, stack, &task);
    configASSERT(handle);
    vTaskStartScheduler();
    return 1;
}
