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
#include "memory_layout.h"
#include <string.h>

/* Cacheable DDR, outside the SDK's WKUP/MCU images, mailbox and SBL buffer.
 * Reserve 8 MiB per 1920x1080 XRGB8888 surface. */
_Static_assert(sizeof(Surface) <= 0x800000, "framebuffer overlap");
static Renderer renderer;
static DmaQueue transfers;
static BcdmaProfile counters;
static Camera camera = {.report=&MAILBOX->camera,.frames=&MAILBOX->frames};
static const MemoryRegion transferRegions[] = {
    {FRONT_BASE,5*SURFACE_BYTES,128,MEMORY_CACHED|MEMORY_DEVICE},
    {0xb4000000,0x5000000,128,MEMORY_CACHED|MEMORY_DEVICE|MEMORY_READONLY},
    {BENCH_SOURCE,2*BENCH_BYTES,128,MEMORY_CACHED|MEMORY_DEVICE}
};

/* Validate the block-copy channel's pitch and TR15 repeated-row support
 * before using it for live pixels. Failure isolates the scratch buffers. */
static bool verifyBackend(DmaBackend backend)
{
    static DmaQueue probe;
    probe.backend = backend;
    uint32_t *src = (void *)BENCH_SOURCE, *dst = (void *)BENCH_DEST;
    for (unsigned i = 0; i < 512; ++i) src[i] = 0xffa0b000+i;
    for (unsigned fill = 0; fill < 2; ++fill) {
        memset(dst,0x5a,2048);
        DmaTransfer t = {dst,src,2048,2048,192,8,256,192,fill,0xff030507,false};
        DmaFence f;
        if (dmaSubmit(&probe,&t,&f) != DMA_PENDING || dmaWait(&probe,f,50000) != DMA_DONE)
            return false;
        for (unsigned i = 0; i < 512; ++i) {
            uint32_t expected = i%64 >= 48 ? 0x5a5a5a5a : fill ? t.color : src[i/64*48+i%64];
            if (dst[i] != expected) return false;
        }
    }
    return true;
}

static void newVideo(void *arg, FrameStore *frames, unsigned bank)
{
    (void)arg;
    (void)frames;
    (void)bank;
    if (inferenceScene(MAILBOX->scene)) notifyAi();
}

static void captured(uint32_t stamp, uint32_t now)
{
    ++MAILBOX->camera.shown;
    MAILBOX->camera.latencyUs = gtcToUsec(now-stamp,gtcFrequency());
}

/* Only the render task drives the block-copy channel. Scratch memory is
 * disjoint from live surfaces, capture slots, TIDL and the immutable cache. */
static bool benchmarkStep(TransferChannel *ch, uint32_t hz)
{
    /* Interleave trials with presentation. A complete 8 MiB CPU/DMA matrix
     * can exceed the command ring's two-second peer watchdog. */
    static unsigned step, timings[3];
    uint8_t *src = (void *)BENCH_SOURCE, *dst = (void *)BENCH_DEST;
    unsigned i = step/6, trial = step%3;
    unsigned bytes = transferSizes[i], row = bytes < 4096 ? bytes : 4096;
    if (!step) ch->verified = 0;
    if (step%6 == 0) {
        for (unsigned j = 0; j < bytes; ++j) src[j] = (uint8_t)(j*37+(j>>12));
        CacheP_wbAll(CacheP_TYPE_ALLD);
    }
    transfers.policy = step%6 < 3 ? TRANSFER_CPU : TRANSFER_DMA;
    DmaTransfer copy = {dst,src,bytes,bytes,row,bytes/row,row,row,false,0,false};
    memset(dst,0xa5,bytes);
    CacheP_wbInvAll(CacheP_TYPE_ALLD);
    DmaFence fence;
    uint32_t start = gtcLow();
    DmaResult result = dmaSubmit(&transfers,&copy,&fence);
    if (result == DMA_PENDING && dmaWait(&transfers,fence,50000) != DMA_DONE) return true;
    if (result == DMA_DONE) CacheP_wbAll(CacheP_TYPE_ALLD);
    uint32_t ticks = gtcLow()-start;
    if ((result != DMA_DONE && result != DMA_PENDING) || memcmp(dst,src,bytes)) {
        transfers.failed = true;
        ++transfers.stats.faults;
        return true;
    }
    unsigned j = trial;
    while (j && timings[j-1] > ticks) {
        timings[j] = timings[j-1];
        --j;
    }
    timings[j] = ticks;
    if (trial == 2) {
        uint32_t us = gtcToUsec(timings[1],hz);
        if (transfers.policy == TRANSFER_CPU) ch->cpuUs[i] = us;
        else {
            ch->dmaUs[i] = result == DMA_PENDING ? us : UINT32_MAX;
            ++ch->verified;
        }
    }
    if (++step < DMA_SIZES*6) return false;
    step = 0;
    transfers.threshold = dmaThreshold(transferSizes,ch->cpuUs,ch->dmaUs,DMA_SIZES);
    return true;
}

static void updateDma(uint32_t hz)
{
    TransferChannel *ch = &MAILBOX->transfers;
    uint32_t request = ch->request;
    if (ch->done != request && (!counters.available || benchmarkStep(ch,hz))) {
        if (!counters.available) ch->verified = 0;
        barrier();
        ch->done = request;
    }
    transfers.policy = ch->policy;
    ++ch->sequence;
    barrier();
    ch->stats = transfers.stats;
    ch->profile = counters;
    ch->pending = transfers.count;
    ch->threshold = transfers.threshold;
    ch->reused = renderer.reused;
    MAILBOX->previewCopies = renderer.imageCopies;
    barrier();
    ++ch->sequence;
}
static StaticTask_t task;
static StackType_t stack[4096] __attribute__((aligned(32)));

static FrameSample timing[SCANOUT_BUFFERS];
/* Only the display ISR and its IRQ-masked queue operation write the
 * profile. Publish after all 120 frames have a known presentation outcome. */
static void resolve(unsigned slot, uint32_t now, bool shown)
{
    static uint32_t lastMask;
    const FrameSample *s = &timing[slot];
    if (shown && s->paired) {
        if (MAILBOX->display.sourceId != s->imageId) ++MAILBOX->pairErrors;
        MAILBOX->pairedId = s->imageId;
        ++MAILBOX->pairedShown;
    }
    if (shown && !s->indexed && s->imageId && s->imageId != MAILBOX->yoloSource) {
        MAILBOX->yoloSource = s->imageId;
        MAILBOX->yoloLatencyUs = gtcToUsec(now-s->captureTime,gtcFrequency());
        ++MAILBOX->yoloShown;
    }
    if (shown && s->indexed && s->imageGeneration && s->imageGeneration != lastMask) {
        lastMask = s->imageGeneration;
        MAILBOX->maskSource = s->imageId;
        MAILBOX->maskLatencyUs = gtcToUsec(now-s->captureTime,gtcFrequency());
        ++MAILBOX->masksShown;
    }
    Profile *p = &MAILBOX->measures.profile;
    if (s->ticket && s->ticket == MAILBOX->measures.profileRequest && profileResolve(p,s,now,shown)) {
        p->vsyncs = MAILBOX->display.vsyncs-p->vsyncs;
        p->repeats = MAILBOX->display.repeated-p->repeats;
        p->underflows = MAILBOX->display.underflows-p->underflows;
        barrier();
        MAILBOX->measures.profileDone = s->ticket;
    }
}

static void ready(unsigned slot, uint32_t now)
{
    Renderer *r = &renderer;
    r->sample.ready = now;
    FrameSample *s = &timing[slot];
    *s = r->sample;
    if (s->ticket) {
        Profile *p = &MAILBOX->measures.profile;
        if (s->ticket != MAILBOX->measures.profileRequest ||
            !profileRender(p,s,s->diagnostics ? &r->stats : NULL)) {
            s->ticket = 0;
        } else if (p->count == 1) {
            p->vsyncs = MAILBOX->display.vsyncs;
            p->repeats = MAILBOX->display.repeated;
            p->underflows = MAILBOX->display.underflows;
        }
    }
}

static enum DisplayState renderFrames(uint32_t hz)
{
    DisplayFrame frame = {0};
    uint32_t sequence = MAILBOX->graphics.consumed + 1, renderTicks = 0;
    while (MAILBOX->initRequest == MAILBOX->initDone) {
        if (!waitForSequence(&MAILBOX->graphics.submitted, sequence))
            continue;
        unsigned slot = (sequence-1) % BATCH_SLOTS;
        const FrameSample *input = &MAILBOX->graphics.sample[slot];
        uint32_t dequeued = gtcLow();
        Batch *batch = payloadSlot(slot);
        /* WKUP has written back this isolated slot. Invalidate before
         * reading even the header and include that cost in render time. */
        CacheP_inv(batch,sizeof(CachedSlot),CacheP_TYPE_ALLD);
        uint32_t invalidate = gtcLow()-dequeued;
        if (batch->flags & BEGIN_FRAME) {
            updateDma(hz);
            if (transfers.failed) return MCU_ERROR;
            renderTicks = 0;
            renderer.sample = (FrameSample){.ticket=input->ticket, .diagnostics=input->diagnostics};
            renderer.sample.ticks[QUEUE_WAIT] = dequeued - MAILBOX->graphics.submitTime[slot];
            renderer.timer = input->ticket ? gtcLow : NULL;
            if (!displayAcquire(&frame,&renderer.sample.ticks[BUFFER_WAIT]))
                return FLIP_ERROR;
            renderer.back = frame.slot;
            renderer.directScale = MAILBOX->directScale;
            MAILBOX->graphics.queueUs = gtcToUsec(gtcLow() - MAILBOX->graphics.submitTime[slot], hz);
            /* Mailbox pacing uses first-batch acquisition. Slot ownership
             * remains with MCU until consumed advances in either mode. */
            MAILBOX->graphics.startedBatch = sequence;
            if (MAILBOX->display.mode == PRESENT_MAILBOX)
                notifyPeer();
        }
        uint32_t start = gtcLow();
        if (!renderBatch(&renderer, batch))
            return renderer.copyFailed ? MCU_ERROR : COMMAND_ERROR;
        renderTicks += invalidate + gtcLow() - start;
        if (!renderer.open && renderer.sample.ticket) {
            /* Producer timings become complete only in the final batch. */
            renderer.sample.start = input->start;
            for (unsigned i = SIGNAL; i <= RING_WAIT; ++i)
                renderer.sample.ticks[i] = input->ticks[i];
        }
        barrier();
        MAILBOX->graphics.consumed = sequence++;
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
        MAILBOX->graphics.renderUs = gtcToUsec(renderTicks, hz);
        frame.video = renderer.video;
        frame.videoOnly = renderer.imageOnly || (frame.video.w &&
            (MAILBOX->camera.state == CAMERA_PATTERN || MAILBOX->camera.bars) && MAILBOX->scene == PREVIEW);
        if (!displayQueue(&frame,&renderer.sample.ticks[BUFFER_WAIT],ready))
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
    if (MAILBOX->abi != PLATFORM_ABI || !platformMemoryValid() || !frameLayoutValid() ||
        !startMonitor() || !listenForFrames() || !hz) {
        MAILBOX->state = MCU_ERROR;
        vTaskDelete(NULL);
    }
    /* Board medians: 4 KiB was near break-even, 64 KiB was 5x faster.
     * A local benchmark can tune this threshold for the running board. */
    transfers.threshold = 65536;
    transfers.cpuRead = cachePrepareCpuRead;
    DmaBackend backend;
    if (bcdmaOpen(&backend,transferRegions,sizeof(transferRegions)/sizeof(*transferRegions),&counters)) {
        if (verifyBackend(backend)) transfers.backend = backend;
        else {
            counters.available = 0;
            ++transfers.stats.faults;
        }
    }
    cameraSubscribe(&camera,(FrameConsumer){newVideo,NULL,1});
    if (!cameraTaskStart(&camera)) MAILBOX->camera.state = CAMERA_FAILED;
    DisplayConfig display = {.channel=&MAILBOX->display,.frames=&MAILBOX->frames,
        .buffers={(void *)FRONT_BASE,(void *)BACK_BASE,(void *)THIRD_BASE},
        /* DeepLab's histogram heading, pixel ticks and two time labels.
         * Keep the scanout checks clear of changing bars and traces. */
        .probes={{990,6,360,64,0},{1130,82,700,26,0},
                 {1260,774,430,36,0},{1260,1042,430,36,0}},
        .credit=notifyPeer,.captured=captured,.retired=resolve};
    for (;;) {
        waitForInit();
        uint32_t attempt = MAILBOX->initRequest;
        MAILBOX->state = STARTING;
        /* The producer is stopped. Retire any partial frame left by a
         * previous error without resetting the monotonic ring counters. */
        MAILBOX->graphics.consumed = MAILBOX->graphics.submitted;
        MAILBOX->graphics.startedBatch = MAILBOX->graphics.submitted;
        renderInit(&renderer,display.buffers[0],display.buffers[1],display.buffers[2],
                   (void *)BACKGROUND_BASE,(void *)OFFSCREEN_BASE);
        renderer.frames = &MAILBOX->frames;
        renderer.bind = displayBind;
        renderer.bindCapture = displayBind;
        renderer.dma = &transfers;
        enum DisplayState result = displayStart(&display);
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
        /* A timed-out DMA may still read the submission. Never acknowledge
         * that batch, redraw into its target or recycle its descriptor. */
        if (transfers.failed) vTaskDelete(NULL);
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
