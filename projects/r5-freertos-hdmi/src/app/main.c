#include "ti_drivers_config.h"
#include "ti_board_config.h"
#include "ti_board_open_close.h"
#include "console-uart.h"
#include "FreeRTOS.h"
#include "task.h"
#include <drivers/device_manager/sciserver_tirtos.h>
#include <drivers/device_manager/sciclient.h>
#include <kernel/nortos/dpl/common/printf.h>
#include <kernel/dpl/CacheP.h>
#include "gtc_time.h"
#include "ipc.h"
#include <string.h>
#include "demo.h"
#include "scenes.h"
#include "rtosprint.h"

static StaticTask_t task;
static TaskHandle_t plotHandle;
static volatile enum { INITIALIZING, PLOTTING, STOPPED } plotStatus;
static StackType_t stack[4096] __attribute__((aligned(32)));
static uint8_t highStack[4096] __attribute__((aligned(32)));
static uint8_t lowStack[4096] __attribute__((aligned(32)));
static uint64_t previous;
static Graphics graphics;
/* The WKUP producer owns SUBMISSION counts. Hand each asynchronous image
 * loan back only after the MCU consumed that batch or discarded it on retry. */
static struct {
    uint32_t sequence;
    unsigned count;
    FrameHandle handles[MAX_COMMANDS];
} loans[BATCH_SLOTS];

static void collect(void)
{
    for (unsigned i = 0; i < BATCH_SLOTS; ++i) {
        if (!loans[i].count || !sequenceReached(MAILBOX->graphics.consumed,loans[i].sequence)) continue;
        barrier();
        while (loans[i].count)
            frameRelease(&MAILBOX->frames,loans[i].handles[--loans[i].count],SUBMISSION);
    }
}

static bool submitBatch(void *context, const Batch *b)
{
    FrameSample *sample = context;
    uint32_t before = gtcLow();
    uint32_t next = MAILBOX->graphics.submitted + 1;
    if (!waitForSequence(&MAILBOX->graphics.consumed, next - BATCH_SLOTS))
        return false;
    uint32_t copying = gtcLow();
    unsigned slot = (next-1) % BATCH_SLOTS;
    collect();
    if (graphics.frames) {
        if (graphics.frames != &MAILBOX->frames) return false;
        for (unsigned i = 0; i < b->commands; ++i) {
            if (!gfxBorrowsImage(&b->cmd[i])) continue;
            FrameHandle h = b->cmd[i].image.frame;
            if (!frameRetain(graphics.frames,h,SUBMISSION)) {
                while (loans[slot].count)
                    frameRelease(graphics.frames,loans[slot].handles[--loans[slot].count],SUBMISSION);
                return false;
            }
            loans[slot].handles[loans[slot].count++] = h;
        }
        loans[slot].sequence = next;
    }
    Batch *dst = payloadSlot(slot);
    dst->commands = b->commands;
    dst->points = b->points;
    dst->flags = b->flags;
    memcpy(dst->cmd, b->cmd, b->commands * sizeof(Command));
    memcpy(dst->point, b->point, b->points * sizeof(Point));
    CacheP_wb(dst,sizeof(CachedSlot),CacheP_TYPE_ALLD);
    if (sample->ticket) {
        /* Plotting may have flushed several batches already. Exclude
         * submission and ring stalls from the transform/downsample time. */
        sample->ticks[PLOT] = before - sample->start - sample->ticks[SIGNAL]
            - sample->ticks[RGB_CONVERT] - sample->ticks[RGB_BINS]
            - sample->ticks[RING_WAIT] - sample->ticks[SUBMIT];
        sample->ticks[RING_WAIT] += copying - before;
        sample->ticks[SUBMIT] += gtcLow() - copying;
        MAILBOX->graphics.sample[slot] = *sample;
    } else {
        MAILBOX->graphics.sample[slot].ticket = 0;
        MAILBOX->graphics.sample[slot].diagnostics = false;
    }
    MAILBOX->graphics.submitTime[slot] = gtcLow();
    barrier();
    MAILBOX->graphics.submitted = next;
    notifyPeer();
    return true;
}

static const char *stateName(void)
{
    static const char *const names[] = {
        "waiting for MCU", "MCU startup", "DSS scanout", "running", "DSS clock error",
        "DSS startup error", "I2C1 error", "unexpected bridge ID", "unstable DPI input",
        "invalid graphics command", "page flip timeout", "MCU IPC, monitor, timer or preview DMA failure"
    };
    unsigned state = MAILBOX->state;
    return state < sizeof(names)/sizeof(names[0]) ? names[state] : "unknown";
}

static bool haveReport(void)
{
    bool available = MAILBOX->initDone && MAILBOX->initDone == MAILBOX->initRequest;
    barrier();
    return available;
}

void reportClocks(void)
{
    if (!haveReport()) {
        rtosPrintf("@WARN No completed DSS1 clock report yet\r\n");
        return;
    }
    const ClockReport *r = &MAILBOX->display.clocks;
    char rows[MAX_CLOCK_STEPS * 112 + 96] = {0};
    size_t used = 0;
    for (unsigned i = 0; i < r->count && i < MAX_CLOCK_STEPS; ++i) {
        const ClockStep *s = &r->step[i];
        char clock[12] = "-";
        if (s->clock != NO_CLOCK)
            snprintf(clock, sizeof(clock), "%u", (unsigned)s->clock);
        char severity = s->valid ? 'I' : !strncmp(s->operation,"Query",5) ? 'W' : 'E';
        int n = snprintf(rows+used, sizeof(rows)-used,
                         "-{%c} %-23s dev=%u clk=%s value=%u status=%d%s\r\n",
                         severity, s->operation, (unsigned)s->device, clock, s->value, s->status,
                         !s->valid && !s->status ? " (unexpected)" : "");
        if (n < 0 || (size_t)n >= sizeof(rows)-used)
            break;
        used += n;
    }
    if (r->resetRead)
        snprintf(rows+used, sizeof(rows)-used, "-{%c} DSS_SYSSTATUS=0x%08x (FUNC and VP1 reset done: %u)\r\n",
                 (r->sysStatus & 3) == 3 ? 'I' : 'E', r->sysStatus, (r->sysStatus & 3) == 3);
    else
        snprintf(rows+used, sizeof(rows)-used, "-{I} DSS soft reset not attempted\r\n");
    rtosPrintf("@INFO DSS1 setup attempt %u, target %u Hz:\r\n%s-COMPLETE\r\n\r\n",
               MAILBOX->initDone, PIXEL_HZ, rows);
}

void reportDisplay(void)
{
    static uint32_t frames, renders;
    uint64_t now = ClockP_getTimeUsec();
    uint32_t count = MAILBOX->display.presented;
    uint32_t drawn = MAILBOX->display.rendered;
    unsigned render10 = now > previous ?
        (drawn - renders) * 10000000ULL / (now - previous) : 0;
    unsigned fps10 = now > previous ?
        (count - frames) * 10000000ULL / (now - previous) : 0;
    char pixel[24] = "unavailable";
    char bridge[72] = "not probed";
    if (haveReport() && MAILBOX->display.clocks.pixelRead)
        snprintf(pixel, sizeof(pixel), "%u Hz", MAILBOX->display.clocks.pixelHz);
    if (MAILBOX->display.bridgeId)
        snprintf(bridge, sizeof(bridge), "ID 0x%08x, startup status 0x%02x",
                 MAILBOX->display.bridgeId, MAILBOX->display.bridgeStatus);
    else if (MAILBOX->state == I2C_ERROR || MAILBOX->state == BRIDGE_ERROR)
        snprintf(bridge, sizeof(bridge), "ID unavailable");
    rtosPrintf("@INFO HDMI 1920x1080:\r\n"
               "-{I} %s, pixel clock %s, bridge %s\r\n"
               "-{I} Cached commands, batches submitted %u, consumed %u\r\n"
               "-{I} Triple buffering (%s): rendered %u, presented %u, discarded %u\r\n"
               "-{I} Fullscreen DSS scaling %s\r\n"
               "-{I} VSync %u, repeated %u, underflows %u\r\n"
               "-{I} DSS FIFO sizes %u/%u, VID/VIDL1 underruns %u/%u, sync lost %u, last fault at VSync %u\r\n"
               "-{I} Last render + cache clean: %u us, submit to render start: %u us\r\n"
               "-{I} Render %u.%u fps, presentation %u.%u fps over %u ms\r\n-COMPLETE\r\n\r\n",
               stateName(), pixel, bridge,
               MAILBOX->graphics.submitted, MAILBOX->graphics.consumed,
               MAILBOX->display.mode == PRESENT_FIFO ? "VSync-paced FIFO" : "mailbox", drawn, count, MAILBOX->display.discarded,
               MAILBOX->directScale ? "enabled" : "disabled",
               MAILBOX->display.vsyncs, MAILBOX->display.repeated, MAILBOX->display.underflows,
               MAILBOX->display.fifo[0],MAILBOX->display.fifo[1],
               MAILBOX->display.starvation[0],MAILBOX->display.starvation[1],
               MAILBOX->display.syncLost,MAILBOX->display.lastFault,
               MAILBOX->graphics.renderUs, MAILBOX->graphics.queueUs, render10/10, render10%10, fps10/10, fps10%10,
               (unsigned)((now - previous)/1000));
    previous = now;
    frames = count;
    renders = drawn;
}

bool requestRetry(void)
{
    if (plotStatus != STOPPED || !haveReport() || MAILBOX->state == MCU_ERROR)
        return false;
    plotStatus = INITIALIZING;
    rtosPrintf("@INFO Retrying HDMI initialization\r\n");
    xTaskNotifyGive(plotHandle);
    /* Keep the prompt behind the startup result. The plot task has its
     * own timeout and the CLI remains available after a failed attempt. */
    for (unsigned i = 0; i < 550 && plotStatus == INITIALIZING; ++i)
        vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}

static bool startDisplay(void)
{
    uint32_t attempt = MAILBOX->initRequest + 1;
    MAILBOX->initRequest = attempt;
    notifyPeer();
    for (unsigned i = 0; i < 500 && MAILBOX->initDone != attempt && MAILBOX->state != MCU_ERROR; ++i)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (!haveReport()) {
        rtosPrintf("@ERROR MCU display setup did not complete: %s\r\n", stateName());
        return false;
    }
    if (MAILBOX->state != RUNNING) {
        reportClocks();
        return false;
    }
    rtosPrintf("@INFO DSS1 to IT66122, 1920x1080 at 60 Hz, pixel clock %u Hz\r\n",
               MAILBOX->display.clocks.pixelHz);
    return true;
}

static void plotTask(void *arg)
{
    (void)arg;
    portTASK_USES_FLOATING_POINT();
    configureConsoleUart();
    Drivers_uartOpen();
    Sciserver_TirtosCfgPrms_t server = {
        .hiTaskStack = highStack, .loTaskStack = lowStack, .taskStackSize = sizeof(highStack)
    };
    if (MAILBOX->abi != PLATFORM_ABI || Board_driversOpen() != SystemP_SUCCESS ||
        Sciserver_tirtosInitPrms_Init(&server) != SystemP_SUCCESS ||
        Sciserver_tirtosInit(&server) != SystemP_SUCCESS ||
        Sciclient_abiCheck() != SystemP_SUCCESS || !listenForFrames() || !gtcFrequency()) {
        rtosPrintf("@ERROR Device Manager, IPC or global timer unavailable\r\n");
        vTaskDelete(NULL);
    }
    previous = ClockP_getTimeUsec();
    if (!startMonitor())
        rtosPrintf("@WARN Could not start WKUP monitor\r\n");
    MAILBOX->display.mode = DEFAULT_PRESENT_MODE;
    MAILBOX->directScale = DEFAULT_DIRECT_SCALE;
    barrier();
    MAILBOX->services = 1;
    bool cliStarted = false;
    for (;;) {
        bool running = startDisplay();
        if (!cliStarted) {
            cliStarted = startCli();
            if (!cliStarted)
                rtosPrintf("@ERROR UART CLI unavailable\r\n");
        }
        uint64_t start = ClockP_getTimeUsec();
        if (running && demoInit(gfxCanvas(0, 0, WIDTH, HEIGHT))) {
            uint32_t hz = gtcFrequency();
            collect();
            unsigned lastScene = UINT32_MAX;
            plotStatus = PLOTTING;
            /* Each new display session starts with no outstanding frames.
             * Commands can span multiple batches; only END_FRAME counts. */
            uint32_t submittedFrames = MAILBOX->display.retired;
            uint32_t active = 0, index = 0;
            for (;;) {
                uint32_t ms = (ClockP_getTimeUsec() - start) / 1000;
                uint32_t first = MAILBOX->graphics.submitted + 1;
                uint32_t ticket = MAILBOX->measures.profileRequest;
                if (ticket != active) {
                    active = ticket;
                    index = 0;
                }
                bool bench = ticket && MAILBOX->measures.measurement == BENCHMARK;
                /* Replay the same signal phases after warming all surfaces. */
                if (bench) ms = index*1000/60;
                unsigned warm = bench ? WARMUP_FRAMES : 0;
                bool measure = ticket && index >= warm && index < warm+PROFILE_FRAMES;
                if (ticket) ++index;
                FrameSample sample = {.ticket=measure ? ticket : 0,
                    .diagnostics=measure && MAILBOX->measures.measurement == COUNTERS, .start=gtcLow()};
                unsigned scene = MAILBOX->scene;
                bool changed = scene != lastScene;
                if (scene == PLOTS && changed && lastScene != UINT32_MAX &&
                    !demoInit(gfxCanvas(0,0,WIDTH,HEIGHT))) break;
                if (scene == PLOTS && !demoGenerate(ms))
                    break;
                sample.ticks[SIGNAL] = gtcLow() - sample.start;
                gfxBegin(&graphics, submitBatch, &sample);
                if (changed) graphics.batch.flags |= RESET_TARGETS;
                bool drawn = scene == PLOTS ? demoDraw(&graphics) :
                    drawScene(&graphics,MAILBOX,scene,changed,ms,
                              (SceneClock){hz,gtcLow,measure ? &sample : NULL});
                if (!drawn || !gfxPresent(&graphics)) {
                    gfxAbort(&graphics);
                    break;
                }
                lastScene = scene;
                ++submittedFrames;
                /* FIFO samples on the confirmed VSync for the preceding
                 * frame. Mailbox can replace a ready frame before VSync. */
                if (MAILBOX->display.mode == PRESENT_FIFO) {
                    if (!waitForSequence(&MAILBOX->display.retired,fifoFence(submittedFrames)))
                        break;
                } else if (!waitForSequence(&MAILBOX->graphics.startedBatch,first)) {
                    break;
                }
            }
        }
        rtosPrintf("@ERROR Plot stopped: %s, batches submitted %u, frames presented %u\r\n",
                   stateName(), MAILBOX->graphics.submitted, MAILBOX->display.presented);
        plotStatus = STOPPED;
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

int main(void)
{
    System_init();
    Board_init();
    /* Keep the two SCI Server workers above the application. */
    plotHandle = xTaskCreateStatic(plotTask, "plot", 4096, NULL,
                                   configMAX_PRIORITIES-4, stack, &task);
    configASSERT(plotHandle);
    vTaskStartScheduler();
    return 1;
}
