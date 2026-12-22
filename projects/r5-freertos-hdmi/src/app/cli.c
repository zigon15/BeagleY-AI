#include "command.h"
#include "boot.h"
#include "ipc.h"
#include "rtosprint.h"
#include "gtc_time.h"
#include "ti_drivers_open_close.h"
#include <kernel/dpl/SemaphoreP.h>
#include <kernel/nortos/dpl/common/printf.h>
#include "FreeRTOS.h"
#include "task.h"

static SemaphoreP_Object rxDone;
static volatile bool rxValid;

static bool measure(enum Measurement kind)
{
    static uint32_t next;
    if (++next == 0) ++next;
    MAILBOX->measurement = kind;
    barrier();
    MAILBOX->profileRequest = next;
    TickType_t start = xTaskGetTickCount();
    while (MAILBOX->profileDone != next && MAILBOX->state == RUNNING &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(15000))
        vTaskDelay(pdMS_TO_TICKS(5));
    MAILBOX->profileRequest = 0;
    barrier();
    return MAILBOX->profileDone == next;
}

static void reportStats(const Profile *p)
{
    const uint64_t *v = p->totals;
    rtosPrintf("@INFO Cached renderer totals over %u rendered frames:\r\n"
               "-{I} Dirty spans %llu, black %llu, other solid %llu, mixed %llu, runs %llu\r\n"
               "-{I} Restore payload bytes: background read %llu, framebuffer written %llu\r\n"
               "-{I} Polylines %llu, segments %llu: horizontal %llu, vertical %llu, diagonal %llu\r\n"
               "-{I} Pixels: opaque %llu, blended %llu, clipped %llu\r\n-COMPLETE\r\n\r\n",
               p->count,v[DIRTY_SPANS],v[BLACK_SPANS],v[SOLID_SPANS],
               v[MIXED_SPANS],v[RESTORE_RUNS],v[BG_READ],v[FB_WRITE],v[PATHS],v[SEGMENTS],
               v[HORIZONTAL],v[VERTICALS],v[DIAGONAL],v[OPAQUE],v[BLENDED],v[CLIPPED]);
}

static void reportProfile(const Profile *p)
{
    static const char *const names[STAGE_COUNT] = {
        [SIGNAL]="Signal generation", [PLOT]="Layout + downsampling",
        [SUBMIT]="Command copy", [RING_WAIT]="Command slot wait",
        [QUEUE_WAIT]="First batch in queue",
        [RESTORE]="Background restore", [STROKES]="Line rasterization",
        [GLYPHS]="Text rasterization", [RECTANGLES]="Clear / cache / blit",
        [CLEAN]="Data cache clean", [RENDER_TIME]="Render + clean",
        [BUFFER_WAIT]="Buffer / FIFO wait", [READY_WAIT]="Ready to VSync",
        [TOTAL_TIME]="Signal start to VSync"
    };
    uint32_t hz = gtcFrequency();
    char rows[STAGE_COUNT*96 + 1];
    size_t used = 0;
    for (unsigned i = 0; i < STAGE_COUNT; ++i) {
        if (i >= READY_WAIT && !p->shown) break;
        TimeRange range = profileRange(p,i);
        int n = snprintf(rows+used, sizeof(rows)-used, "-{I} %-24s %9u %9u %9u %9u %9u\r\n", names[i],
                         (unsigned)gtcToUsec(range.min,hz), (unsigned)gtcToUsec(range.average,hz),
                         (unsigned)gtcToUsec(range.p95,hz), (unsigned)gtcToUsec(range.p99,hz),
                         (unsigned)gtcToUsec(range.max,hz));
        if (n < 0 || (size_t)n >= sizeof(rows)-used) {
            rtosPrintf("@ERROR Profile report too long\r\n");
            return;
        }
        used += n;
    }
    unsigned fps = profileFps10(p,hz);
    rtosPrintf("@INFO HDMI profile cached %s (%u rendered, microseconds, stages overlap):\r\n"
               "-{I} Presented %u (last two rows), discarded %u, repeated %u, underflows %u\r\n"
               "-{I} First to last presentation: %u.%u fps\r\n"
               "-{I} Stage                          Min       Avg       P95       P99       Max\r\n"
               "%s-COMPLETE\r\n\r\n", MAILBOX->mode == PRESENT_FIFO ? "FIFO" : "mailbox",
               p->count,p->shown,p->dropped,
               p->repeats,p->underflows,fps/10,fps%10,rows);
}

/* A buffered byte may complete synchronously inside UART_read(). */
void cliRxDone(UART_Handle uart, UART_Transaction *rx)
{
    (void)uart;
    rxValid = rx->status == UART_TRANSFER_STATUS_SUCCESS && rx->count == 1;
    SemaphoreP_post(&rxDone);
}

static void resetToBootManager(void)
{
    const uintptr_t devstat = CSL_WKUP_CTRL_MMR0_CFG0_BASE + CSL_WKUP_CTRL_MMR_CFG0_MAIN_DEVSTAT;
    uint32_t pins = CSL_REG32_RD(devstat), next;
    if (!bootManagerPins(pins, &next)) {
        rtosPrintf("@WARN Boot Manager reset requires a netboot SD card in raw MMC1 mode\r\n");
        return;
    }
    SOC_setDevStat(next);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (CSL_REG32_RD(devstat) != next) {
        SOC_setDevStat(pins);
        rtosPrintf("@ERROR Boot Manager DEVSTAT readback failed; reset cancelled\r\n");
        return;
    }
    rtosPrintf("@INFO Warm reset -> Boot Manager\r\n");
    UART_flushTxFifo(gUartHandle[CONFIG_CONSOLE_UART]);
    /* MCU warm reset also resets MAIN, returning control to ROM. */
    vTaskSuspendAll();
    SOC_generateSwWarmResetMcuDomain();
    xTaskResumeAll();
    vTaskDelay(pdMS_TO_TICKS(1000));
    SOC_setDevStat(pins);
    rtosPrintf("@ERROR Warm reset did not take effect\r\n");
}

static void execute(enum Input command)
{
    switch (command) {
    case HELP:
        rtosPrintf("@INFO HDMI commands:\r\n"
                   "-{I} status   Display state, FPS and timing\r\n"
                   "-{I} clocks   Last DSS1 setup and clock readbacks\r\n"
                   "-{I} monitor  One RTOS snapshot from each R5F\r\n"
                   "-{I} profile  Time 120 rendered frames, including discards\r\n"
                   "-{I} stats    Count spans and pixels over 120 frames\r\n"
                   "-{I} bench [cached]  Replay and time 120 frames after warmup\r\n"
                   "-{I} mode fifo     Pace generation from VSync and present in order (default)\r\n"
                   "-{I} mode mailbox  Keep the newest completed frame\r\n"
                   "-{I} retry    Restart display setup after a failure\r\n"
                   "-{I} reset    Return to the netboot Boot Manager\r\n"
                   "-{I} Up/Down history, Left/Right, Home/End, Delete, Ctrl+U clear, Ctrl+C cancel\r\n"
                   "-{I} help     Show these commands\r\n-COMPLETE\r\n\r\n");
        break;
    case STATUS: reportDisplay(); break;
    case CLOCKS: reportClocks(); break;
    case MONITOR: reportMonitors(); break;
    case PROFILE:
    case STATS_CMD:
    case BENCH_CMD:
        if (MAILBOX->state != RUNNING)
            rtosPrintf("@WARN Start HDMI before profiling\r\n");
        else if (!measure(command == BENCH_CMD ? BENCHMARK : command == PROFILE ? LIVE_PROFILE : COUNTERS))
            rtosPrintf("@WARN Profile interrupted or timed out\r\n");
        else if (command == STATS_CMD)
            reportStats(&MAILBOX->profile);
        else
            reportProfile(&MAILBOX->profile);
        break;
    case MODE_FIFO:
    case MODE_MAILBOX:
        MAILBOX->mode = command == MODE_FIFO ? PRESENT_FIFO : PRESENT_MAILBOX;
        rtosPrintf("@INFO Presentation mode: %s\r\n", command == MODE_FIFO ? "FIFO" : "mailbox");
        break;
    case RESET_BOOT: resetToBootManager(); break;
    case RETRY:
        if (!requestRetry())
            rtosPrintf("@WARN Retry requires a stopped plot and a responsive MCU\r\n");
        break;
    case TOO_LONG: rtosPrintf("@WARN Command too long\r\n"); break;
    case UNKNOWN: rtosPrintf("@WARN Unknown command; type help\r\n"); break;
    default: break;
    }
}

static void cliTask(void *args)
{
    UART_Handle uart = args;
    CommandLine line = {0};
    rtosPrintf("@INFO UART console ready. Type help and press Enter.\r\nhdmi> ");
    for (;;) {
        uint8_t ch;
        UART_Transaction rx;
        UART_Transaction_init(&rx);
        rx.buf = &ch;
        rx.count = 1;
        taskENTER_CRITICAL();
        int32_t status = UART_read(uart, &rx);
        taskEXIT_CRITICAL();
        if (status != SystemP_SUCCESS) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        SemaphoreP_pend(&rxDone, SystemP_WAIT_FOREVER);
        if (!rxValid) {
            line.overflow = true;
            continue;
        }
        enum Input result = commandInput(&line,ch);
        if (result == IGNORE) continue;
        if (result == ECHO)
            rtosPrintf("%c", ch);
        else if (result == ERASE)
            rtosPrintf("\b \b");
        else if (result == REDRAW) {
            unsigned left = line.used - line.cursor;
            if (left)
                rtosPrintf("\r\033[2Khdmi> %s\033[%uD", line.bytes, left);
            else
                rtosPrintf("\r\033[2Khdmi> %s", line.bytes);
        } else {
            rtosPrintf("\r\n");
            execute(result);
            rtosPrintf("hdmi> ");
        }
    }
}

bool startCli(void)
{
    UART_Handle uart = gUartHandle[CONFIG_CONSOLE_UART];
    if (!uart || SemaphoreP_constructBinary(&rxDone,0) != SystemP_SUCCESS)
        return false;
    return xTaskCreate(cliTask,"cli",2*configMINIMAL_STACK_SIZE,uart,2,NULL) == pdPASS;
}
