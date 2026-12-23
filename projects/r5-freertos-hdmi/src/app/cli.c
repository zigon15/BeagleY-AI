#include "command.h"
#include "pattern.h"
#include "rgb.h"
#include "scenes.h"
#include "boot.h"
#include "ipc.h"
#include "rtosprint.h"
#include "gtc_time.h"
#include "memory_layout.h"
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
    MAILBOX->measures.measurement = kind;
    barrier();
    MAILBOX->measures.profileRequest = next;
    TickType_t start = xTaskGetTickCount();
    while (MAILBOX->measures.profileDone != next && MAILBOX->state == RUNNING &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(15000))
        vTaskDelay(pdMS_TO_TICKS(5));
    MAILBOX->measures.profileRequest = 0;
    barrier();
    return MAILBOX->measures.profileDone == next;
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
        [RGB_CONVERT]="NV12 read + RGB", [RGB_BINS]="RGB bins + mean history",
        [SUBMIT]="Command copy", [RING_WAIT]="Command slot wait",
        [QUEUE_WAIT]="First batch in queue",
        [RESTORE]="Background restore", [STROKES]="Line rasterization",
        [GLYPHS]="Text rasterization", [RECTANGLES]="Clear / cache / blit",
        [IMAGE_COPY]="Image copy / submit", [IMAGE_SCALE]="Image scaling",
        [DMA_WAIT]="DMA completion wait",
        [CLEAN]="Data cache clean", [RENDER_TIME]="Render + clean",
        [BUFFER_WAIT]="Buffer / FIFO wait", [READY_WAIT]="Ready to VSync",
        [TOTAL_TIME]="Signal start to VSync"
    };
    uint32_t hz = gtcFrequency();
    char rows[STAGE_COUNT*96 + 1];
    size_t used = 0;
    for (unsigned i = 0; i < STAGE_COUNT; ++i) {
        if (i >= READY_WAIT && !p->shown) break;
        if ((i == RGB_CONVERT || i == RGB_BINS) && !p->rgbCount) continue;
        TimeRange range = profileRange(p,i);
        const char *name = names[i];
        if (MAILBOX->scene == DASHBOARD) {
            if (i == SIGNAL) continue;
            if (i == PLOT) name = "Chart + status commands";
            if (i == TOTAL_TIME) name = "Frame start to VSync";
        }
        int n = snprintf(rows+used, sizeof(rows)-used, "-{I} %-24s %9u %9u %9u %9u %9u\r\n", name,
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
    char rgb[96] = "";
    if (p->rgbCount)
        snprintf(rgb,sizeof(rgb),"-{I} RGB timings: %u new frames, %u samples each\r\n",p->rgbCount,RGB_SAMPLES);
    rtosPrintf("@INFO HDMI profile cached %s (%u rendered, microseconds, stages overlap):\r\n"
               "-{I} Presented %u (last two rows), discarded %u, repeated %u, underflows %u\r\n"
               "-{I} First to last presentation: %u.%u fps\r\n"
               "%s-{I} Stage                          Min       Avg       P95       P99       Max\r\n"
               "%s-COMPLETE\r\n\r\n", MAILBOX->display.mode == PRESENT_FIFO ? "FIFO" : "mailbox",
               p->count,p->shown,p->dropped,
               p->repeats,p->underflows,fps/10,fps%10,rgb,rows);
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

static const char *noiseName(unsigned n)
{
    static const char *const names[] = {"off","minimal","low","medium","high","auto"};
    return n < sizeof(names)/sizeof(*names) ? names[n] : "unknown";
}

static void cameraStatus(void)
{
    static const char *const state[] = {"idle","detected","starting","streaming","DSS pattern","failed"};
    static const char *const phase[] = {"idle","manual","adjusting","settled","limited","waiting for WB sites"};
    static const char *const stage[] = {
        "idle","sensor ID / LP-11","sensor configuration","CSI0 power","BCDMA1",
        "CSI init","CSI create","D-PHY ready","CSI events","VPAC power","VPAC DRU",
        "VISS init","VISS SL2","VISS create","VISS format","DMA queue/start",
        "stream on","DMA timeout","DMA refill","VISS processing","VISS color configuration",
        "H3A statistics","exposure / gain","defect correction",
        [VISS_SUBMIT]="VISS submit", [VISS_WAIT]="VISS completion wait",
        [VISS_DEQUEUE]="VISS dequeue", [VISS_EVENT]="VISS error interrupt",
        [VISS_CLOSE]="VISS close; reset required", [VISS_CALLBACK]="VISS error callback registration"
    };
    CameraReport *c = &MAILBOX->camera;
    unsigned s = c->state, i = c->stage, fps = c->fps10;
    CameraSettings cfg = c->settings;
    CameraReading m = c->reading;
    unsigned fit = c->fitPhase;
    unsigned gain100 = (cfg.gain*100+GAIN_ONE/2)/GAIN_ONE;
    char diagnostic[416] = "";
    if (c->failure.stage) {
        barrier();
        const VissFailure *f = &c->failure;
        snprintf(diagnostic,sizeof(diagnostic),
                 "-{E} VISS job failed at stage %u after %u us; reset before restarting VISS\r\n"
                 "-{I} At failure: scheduler CFA %u, RAWFE CFA 0x%x, DPC 0x%x, VISS control 0x%x\r\n"
                 "-{I} Interrupts: RAWFE 0x%x, NSF4 0x%x, VISS 0x%x; LSE error 0x%x, idle 0x%x\r\n",
                 f->stage,f->elapsedUs,f->cfaMode,f->cfaRegister,f->dpc,f->control,
                 f->rawStatus,f->noiseStatus,f->topStatus,f->lseError,f->lseIdle);
    }
    rtosPrintf("@INFO Camera CSI0:\r\n"
               "-{I} %s%s, IMX219 ID 0x%04x, exposure %u us (%s), gain %u.%02ux (%s)\r\n"
               "-{I} WB %s RGB %u/%u/%u%%, CCM %s, saturation %u%%, contrast %u%%, gamma %u%%\r\n"
               "-{I} Meter %s (selected %s), %u samples, Y %u, clipped %u.%u%%, WB sites %u/512, %u us, fallbacks/errors %u\r\n"
               "-{I} Auto response %s, %s, last acquisition %u ms (%u frames)\r\n"
               "-{I} DPC %s (selected %s), last frame detections %u; NSF4 %s (selected %s)\r\n"
               "-{%c} Stage %u (%s), status %d\r\n"
               "%s"
               "-{I} Captured %u at %u.%u fps, skipped before ISP %u, errors %u\r\n"
               "-{I} CSI drops %u, overflows %u, CRC %u, ECC %u, VISS errors 0x%x\r\n"
               "-{I} Presented %u distinct frames, last ISP %u us, DMA IRQ to VSync %u us\r\n"
               "-COMPLETE\r\n\r\n",
               s < sizeof(state)/sizeof(*state) ? state[s] : "unknown",c->bars ? " sensor bars" : "",
               c->sensor,cfg.exposure,cfg.automatic & AUTO_EXPOSURE ? "auto" : "manual",
               gain100/100,gain100%100,cfg.automatic & AUTO_GAIN ? "auto" : "manual",
               cfg.automatic & AUTO_WB ? "auto" : "manual",
               (cfg.red*100+256)/512,(cfg.green*100+256)/512,(cfg.blue*100+256)/512,
               cfg.ccm ? "on" : "off",cfg.saturation,cfg.contrast,cfg.gamma,
               !c->samples ? "idle" : m.h3a ? "H3A" : "RAW",cfg.h3a ? "H3A" : "RAW",
               c->samples,m.luma,m.clipped/10,m.clipped%10,m.neutral,m.usec,c->meterErrors,
               cfg.fast ? "fast" : "normal",fit < sizeof(phase)/sizeof(*phase) ? phase[fit] : "unknown",
               c->fitMs,c->fitFrames,c->dpcActive ? "on" : "off",cfg.dpc ? "on" : "off",
               c->dpcCount,noiseName(c->noiseLevel),noiseName(cfg.noise),
               c->code ? 'E' : 'I',i,i < sizeof(stage)/sizeof(*stage) ? stage[i] : "unknown",
               (int)c->code,diagnostic,c->captured,fps/10,fps%10,c->skipped,c->errors,
               c->drops,c->overflows,c->crc,c->ecc,c->ispErrors,c->shown,c->ispUs,c->latencyUs);
}

static void videoStatus(void)
{
    if (MAILBOX->state != RUNNING) {
        rtosPrintf("@WARN Display unavailable\r\n");
        return;
    }
    VideoReport *r = &MAILBOX->display.video;
    uint32_t ticket = r->request+1;
    r->request = ticket;
    for (unsigned n = 0; n < 50 && r->done != ticket; ++n)
        vTaskDelay(pdMS_TO_TICKS(5));
    if (r->done != ticket) {
        rtosPrintf("@WARN No confirmed DSS1 register snapshot\r\n");
        return;
    }
    barrier();
    /* A new raw capture may arrive while VISS is still processing the
     * preceding frame. Report both IDs separately from DSS generation. */
    BarSamples bars;
    sampleBars(&MAILBOX->frames,&bars);
    char samples[512] = "";
    _Static_assert(192 + BAR_COUNT*(24+12) <= sizeof(samples), "video sample report");
    size_t used = 0;
    if (bars.haveRaw) {
        used += snprintf(samples+used,sizeof(samples)-used,"-{I} RAW frame %u, R/Gr/Gb/B:",bars.rawId);
        for (unsigned i = 0; i < BAR_COUNT; ++i) {
            const uint16_t *v = bars.bayer[i];
            used += snprintf(samples+used,sizeof(samples)-used," %u/%u/%u/%u",v[0],v[1],v[2],v[3]);
        }
        used += snprintf(samples+used,sizeof(samples)-used,"\r\n");
    }
    if (bars.haveVideo) {
        if (bars.videoId) {
            CameraReport *c = &MAILBOX->camera;
            used += snprintf(samples+used,sizeof(samples)-used,
                             "-{I} VISS CFG2 %08x, Y8 input bits %u -> %u\r\n",
                             c->colorConfig,c->yBitsBefore,c->yBitsAfter);
        }
        used += snprintf(samples+used,sizeof(samples)-used,
                         "-{I} NV12 frame %u, generation %u, Y/U/V:",bars.videoId,bars.generation);
        for (unsigned i = 0; i < BAR_COUNT; ++i) {
            const uint8_t *v = bars.yuv[i];
            used += snprintf(samples+used,sizeof(samples)-used," %u/%u/%u",v[0],v[1],v[2]);
        }
        snprintf(samples+used,sizeof(samples)-used,"\r\n");
    }
    rtosPrintf("@INFO DSS1 VID at VSync %u:\r\n"
               "-{I} ATTR 0x%08x, output %ux%u, generation %u, BA 0x%08x, UV 0x%08x\r\n"
               "-{I} FIR H/V 0x%08x 0x%08x, UV 0x%08x 0x%08x\r\n"
               "-{I} Chroma phase 8 H/V: center %u/%u, side 0x%08x/0x%08x\r\n"
               "-{I} CSC0..7: %08x %08x %08x %08x %08x %08x %08x %08x\r\n"
               "%s-COMPLETE\r\n\r\n",
               r->vsync,r->attributes,(r->size&4095)+1,((r->size>>16)&4095)+1,
               r->generation,r->base,r->uv,r->fir[0],r->fir[1],r->fir[2],r->fir[3],
               r->center[0],r->center[1],r->side[0],r->side[1],
               r->csc[0],r->csc[1],r->csc[2],r->csc[3],r->csc[4],r->csc[5],r->csc[6],r->csc[7],samples);
}

static uint32_t ispTotals(const CameraReport *c, uint32_t *total)
{
    uint32_t n;
    do {
        n = c->ispFrames;
        barrier();
        *total = c->ispTotalUs[n&1];
        barrier();
    } while (n != c->ispFrames);
    return n;
}

static void cameraCommand(enum Input cmd, unsigned value)
{
    CameraReport *c = &MAILBOX->camera;
    if (cmd == CAM_MODES) {
        rtosPrintf("@INFO CSI0 IMX219: two lanes, 1920x1080 RAW10 at 30 fps; VISS NV12 or raw diagnostic\r\n");
        return;
    }
    if (cmd == CAM_BENCH) {
        if (c->state != CAMERA_LIVE) {
            rtosPrintf("@WARN Start capture before benchmarking\r\n");
            return;
        }
        uint32_t count = c->captured, shown = c->shown, errors = c->errors;
        uint32_t skipped = c->skipped, under = MAILBOX->display.underflows;
        uint32_t total, endTotal;
        uint32_t converted = ispTotals(c,&total);
        uint64_t start = ClockP_getTimeUsec();
        while (c->captured-count < 120 && c->state == CAMERA_LIVE &&
               ClockP_getTimeUsec()-start < 8000000)
            vTaskDelay(pdMS_TO_TICKS(5));
        unsigned elapsed = ClockP_getTimeUsec()-start;
        unsigned n = c->captured-count, rate = elapsed ? n*10000000ULL/elapsed : 0;
        unsigned processed = ispTotals(c,&endTotal)-converted;
        rtosPrintf("@INFO Camera capture window:\r\n"
                   "-{%c} %u completed frames in %u us (%u.%u fps), presented %u\r\n"
                   "-{I} VISS RAW acquire through NV12 publish and RAW release: %u jobs, mean %u us, DPC %s, last NSF4 %s\r\n"
                   "-{I} Skipped before ISP %u, errors %u, display underflows %u\r\n-COMPLETE\r\n\r\n",
                   n >= 120 ? 'I' : 'W',n,elapsed,rate/10,rate%10,c->shown-shown,
                   processed,processed ? (endTotal-total)/processed : 0,
                   c->dpcActive ? "on" : "off",noiseName(c->noiseLevel),
                   c->skipped-skipped,c->errors-errors,MAILBOX->display.underflows-under);
        return;
    }
    if (cmd != CAM_STATUS) {
        static const enum CameraAction actions[] = {
            [CAM_PROBE]=PROBE_SENSOR, [CAM_START]=START_CAMERA, [CAM_STOP]=STOP_CAMERA,
            [CAM_TEST]=SENSOR_BARS, [CAM_PATTERN]=VIDEO_BARS, [CAM_RAW]=RAW_ONLY,
            [CAM_GRAY]=VIDEO_GRAY, [CAM_RGB]=STOP_CAMERA, [CAM_EXPOSURE]=SET_EXPOSURE,
            [CAM_GAIN]=SET_GAIN, [CAM_AUTO]=SET_AUTO, [CAM_WB]=SET_WB,
            [CAM_SATURATION]=SET_SATURATION, [CAM_CONTRAST]=SET_CONTRAST,
            [CAM_GAMMA]=SET_GAMMA, [CAM_CCM]=SET_CCM, [CAM_METER]=SET_METER,
            [CAM_RESPONSE]=SET_RESPONSE, [CAM_DPC]=SET_DPC, [CAM_NOISE]=SET_NOISE
        };
        if (c->request != c->done || MAILBOX->state != RUNNING) {
            rtosPrintf("@WARN Camera busy or display unavailable\r\n");
            return;
        }
        enum CameraAction action = actions[cmd];
        if (c->failure.stage && (action == START_CAMERA || action == SENSOR_BARS)) {
            rtosPrintf("@WARN VISS buffers still reserved after a failed job. Reset before restarting VISS.\r\n");
            return;
        }
        if (action >= SET_EXPOSURE && c->bars) {
            rtosPrintf("@WARN Sensor bars use fixed controls. Stop capture or start live video first.\r\n");
            return;
        }
        if (cmd == CAM_METER && (c->state == CAMERA_LIVE || c->state == CAMERA_STARTING)) {
            rtosPrintf("@WARN Stop capture before changing the metering source.\r\n");
            return;
        }
        uint32_t ticket = c->request+1;
        if (!cameraRequest(c,action,value,notifyCamera)) return;
        for (unsigned n = 0; n < 300 && (c->done != ticket || c->state == CAMERA_STARTING); ++n) {
            if (n && c->done != ticket && n%20 == 0) notifyCamera();
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        barrier();
        if (c->done != ticket || c->state == CAMERA_STARTING)
            rtosPrintf("@WARN Camera request timed out\r\n");
        else if (c->state != CAMERA_FAILED && action < SET_EXPOSURE) {
            MAILBOX->scene = cmd == CAM_START ? DASHBOARD : cmd == CAM_RGB ? RGB_BARS : cmd == CAM_RAW ? RAW_VIEW :
                cmd == CAM_STOP || cmd == CAM_PROBE ? PLOTS : PREVIEW;
            if (cmd == CAM_RGB || cmd == CAM_GRAY || cmd == CAM_PATTERN) {
                rtosPrintf("@INFO Display reference: %s\r\n",
                           cmd == CAM_RGB ? "XRGB8888 bars, scaler and CSC bypassed" :
                           cmd == CAM_GRAY ? "NV12 gray ramp, Y=16..235 U=V=128" : "NV12 BT.601 bars");
                return;
            }
        }
    }
    cameraStatus();
}

static void transferReport(void)
{
    TransferChannel *ch = &MAILBOX->transfers;
    TransferChannel copy;
    uint32_t hz = gtcFrequency();
    for (unsigned tries = 0; tries < 8; ++tries) {
        uint32_t seq = ch->sequence;
        if (seq & 1) continue;
        barrier();
        copy = *ch;
        barrier();
        if (seq != ch->sequence) continue;
        DmaStats *s = &copy.stats;
        BcdmaProfile *p = &copy.profile;
        rtosPrintf("@INFO Block transfers:\r\n"
            "-{I} BCDMA0 %s, channel %u, mode %s, queue %u/%u, interrupts %u\r\n"
            "-{I} Submitted %u, completed %u (%u MiB), CPU %u (%u MiB), reused %u\r\n"
            "-{I} Auto threshold %u bytes (4294967295 disables acceleration)\r\n"
            "-{I} Busy %u, rejected %u, faults %u; CSI BCDMA1, VISS UTC\r\n"
            "-{I} Cumulative us (32-bit tick counters): prepare %u, cache %u, submit %u, wait %u\r\n"
            "-COMPLETE\r\n\r\n",p->available ? "available" : "offline",p->channel,
            copy.policy == TRANSFER_CPU ? "cpu" : copy.policy == TRANSFER_DMA ? "dma" : "auto",
            copy.pending,DMA_DEPTH,p->irqCount,s->submitted,s->completed,(unsigned)(s->bytes>>20),
            s->cpu,(unsigned)(s->cpuBytes>>20),copy.reused,copy.threshold,s->busy,s->rejected,s->faults,
            (unsigned)gtcToUsec(p->prepareTicks,hz),(unsigned)gtcToUsec(p->cacheTicks,hz),
            (unsigned)gtcToUsec(p->submitTicks,hz),(unsigned)gtcToUsec(p->waitTicks,hz));
        return;
    }
    rtosPrintf("@WARN DMA counters busy\r\n");
}

static void transferBench(void)
{
    TransferChannel *ch = &MAILBOX->transfers;
    if (MAILBOX->state != RUNNING || ch->request != ch->done) {
        rtosPrintf("@WARN Render task unavailable or busy\r\n");
        return;
    }
    uint32_t ticket = ++ch->request;
    TickType_t start = xTaskGetTickCount();
    while (ch->done != ticket && MAILBOX->state == RUNNING &&
           xTaskGetTickCount()-start < pdMS_TO_TICKS(15000)) vTaskDelay(pdMS_TO_TICKS(5));
    barrier();
    if (ch->done != ticket || ch->verified != DMA_SIZES) {
        rtosPrintf("@ERROR Transfer benchmark failed or timed out\r\n");
        return;
    }
    char text[DMA_SIZES*80+1];
    size_t pos = 0;
    for (unsigned i = 0; i < DMA_SIZES; ++i) {
        char value[16] = "fallback";
        if (ch->dmaUs[i] != UINT32_MAX) snprintf(value,sizeof(value),"%u",ch->dmaUs[i]);
        int n = snprintf(text+pos,sizeof(text)-pos,"-{I} %8u bytes: CPU %u, DMA %s\r\n",
                         transferSizes[i],ch->cpuUs[i],value);
        if (n <= 0 || (size_t)n >= sizeof(text)-pos) return;
        pos += n;
    }
    rtosPrintf("@TASK Verified copies, median of 3 from submission to DDR completion (us):\r\n%s-COMPLETE\r\n\r\n",text);
}

static void memoryReport(void)
{
    unsigned writers = 0, loans = 0, held[BANK_COUNT] = {0};
    for (unsigned b = 0; b < BANK_COUNT; ++b) {
        FramePool *pool = &MAILBOX->frames.bank[b];
        for (unsigned i = 0; i < frameBankSlots(b); ++i) {
            FrameSlot *slot = &pool->slots[i];
            bool used = slot->writing || (pool->latest && slot->generation == pool->latest);
            writers += slot->writing;
            for (unsigned j = 0; j < READER_COUNT; ++j) {
                unsigned refs = slot->refs[j];
                loans += refs;
                used |= refs != 0;
            }
            held[b] += used;
        }
    }
    rtosPrintf("@INFO DDR snapshot:\r\n"
        "-{I} Layout %s, mailbox %u/65536 B, scanout %u x %u MiB\r\n"
        "-{I} Occupied slots: assets %u/%u, raw %u/%u, video %u/%u, result %u/%u\r\n"
        "-{I} Writers %u, outstanding loans %u, camera skips %u\r\n"
        "-COMPLETE\r\n\r\n",platformMemoryValid() ? "valid" : "invalid",(unsigned)sizeof(Mailbox),
        SCANOUT_BUFFERS,SURFACE_BYTES>>20,
        held[ASSETS],FRAME_SLOTS,held[RAW_CAPTURE],FRAME_SLOTS,held[VIDEO],VIDEO_SLOTS,
        held[PROCESSED_IMAGE],FRAME_SLOTS,writers,loans,
        MAILBOX->camera.skipped);
}

static void execute(enum Input command, const CommandLine *line)
{
    unsigned value = line->value;
    switch (command) {
    case HELP:
        rtosPrintf("@INFO HDMI commands:\r\n"
                   "-{I} dma status|channels|stats|profile|bench, dma mode auto|cpu|dma\r\n"
                   "-{I} memory status|pools|stats, display status|planes|stats\r\n"
                   "-{I} display direct on|off  DSS fullscreen RGB scaling (experimental)\r\n"
                   "-{I} gfx status|profile|stats|bench\r\n"
                   "-{I} status   Display state, FPS and timing\r\n"
                   "-{I} clocks   Last DSS1 setup and clock readbacks\r\n"
                   "-{I} monitor  One RTOS snapshot from each R5F\r\n"
                   "-{I} profile  Time 120 rendered frames, including discards\r\n"
                   "-{I} stats    Count spans and pixels over 120 frames\r\n"
                   "-{I} bench [cached]  Replay and time 120 frames after warmup\r\n"
                   "-{I} demo plots|images  Select display content\r\n"
                   "-{I} demo camera|dashboard  Start or show RGB charts; demo preview for fullscreen\r\n"
                   "-{I} camera probe|start|stop|status|modes|bench\r\n"
                   "-{I} camera test|pattern|raw  Sensor bars, DSS bars or raw preview\r\n"
                   "-{I} camera rgb|gray  XRGB bars or NV12 gray ramp (stops capture)\r\n"
                   "-{I} camera dss  Read video registers and NV12 samples\r\n"
                   "-{I} camera auto on|off  Enable or freeze exposure, gain and WB\r\n"
                   "-{I} camera auto fast|normal  Enable all three with the selected response\r\n"
                   "-{I} camera dpc on|off  Dynamic defect correction (default off)\r\n"
                   "-{I} camera noise auto|off|low|medium|high  VPAC noise filter (default off)\r\n"
                   "-{I} camera exposure auto|20..33250 (us), camera gain auto|1..10 (x)\r\n"
                   "-{I} camera wb auto|R G B  Gains in percent, 50..400 each\r\n"
                   "-{I} camera saturation 0..200, contrast 50..150, gamma 50..200 (percent)\r\n"
                   "-{I} camera ccm on|off  Sensor color correction matrix\r\n"
                   "-{I} camera meter raw|h3a  Select while stopped (default raw)\r\n"
                   "-{I} mode fifo     Pace generation from VSync and present in order (default)\r\n"
                   "-{I} mode mailbox  Keep the newest completed frame\r\n"
                   "-{I} retry    Restart display setup after a failure\r\n"
                   "-{I} reset    Return to the netboot Boot Manager\r\n"
                   "-{I} Up/Down history, Left/Right, Home/End, Delete, Ctrl+U clear, Ctrl+C cancel\r\n"
                   "-{I} help     Show these commands\r\n-COMPLETE\r\n\r\n");
        break;
    case STATUS: reportDisplay(); break;
    case DMA_MODE:
        MAILBOX->transfers.policy = value;
        rtosPrintf("@INFO Transfer mode %s requested for next frame\r\n",
                   value == TRANSFER_CPU ? "cpu" : value == TRANSFER_DMA ? "dma" : "auto");
        break;
    case DMA_BENCH: transferBench(); break;
    case DMA_REPORT: transferReport(); break;
    case MEMORY_REPORT: memoryReport(); break;
    case DISPLAY_DIRECT:
        MAILBOX->directScale = value;
        rtosPrintf("@INFO Fullscreen DSS scaling %s\r\n",value ? "enabled" : "disabled");
        break;
    case DISPLAY_PLANES:
        rtosPrintf("@INFO DSS1: %u active planes, %ux%u, %u underflows\r\n",
                   MAILBOX->display.planes,WIDTH,HEIGHT,MAILBOX->display.underflows);
        break;
    case CLOCKS: reportClocks(); break;
    case MONITOR: reportMonitors(); break;
    case DEMO_PLOTS: MAILBOX->scene = PLOTS; break;
    case DEMO_IMAGES: MAILBOX->scene = IMAGES; break;
    case DEMO_CAMERA: case DEMO_PREVIEW:
        if (command == DEMO_CAMERA && !MAILBOX->frames.bank[VIDEO].latest &&
            MAILBOX->camera.state != CAMERA_LIVE)
            cameraCommand(CAM_START,0);
        else if (!MAILBOX->frames.bank[VIDEO].latest)
            rtosPrintf("@WARN Start the camera or select camera pattern first\r\n");
        else MAILBOX->scene = command == DEMO_CAMERA ? DASHBOARD : PREVIEW;
        break;
    case CAM_DSS: videoStatus(); break;
    case CAM_PROBE: case CAM_START: case CAM_STOP: case CAM_TEST: case CAM_PATTERN:
    case CAM_RGB: case CAM_GRAY:
    case CAM_AUTO: case CAM_WB: case CAM_SATURATION: case CAM_CONTRAST:
    case CAM_GAMMA: case CAM_CCM: case CAM_METER:
    case CAM_RESPONSE: case CAM_DPC: case CAM_NOISE:
    case CAM_RAW: case CAM_EXPOSURE: case CAM_GAIN: case CAM_STATUS: case CAM_MODES: case CAM_BENCH:
        cameraCommand(command,value);
        break;
    case PROFILE:
    case STATS_CMD:
    case BENCH_CMD:
        if (MAILBOX->state != RUNNING)
            rtosPrintf("@WARN Start HDMI before profiling\r\n");
        else if (!measure(command == BENCH_CMD ? BENCHMARK : command == PROFILE ? LIVE_PROFILE : COUNTERS))
            rtosPrintf("@WARN Profile interrupted or timed out\r\n");
        else if (command == STATS_CMD)
            reportStats(&MAILBOX->measures.profile);
        else
            reportProfile(&MAILBOX->measures.profile);
        break;
    case MODE_FIFO:
    case MODE_MAILBOX:
        MAILBOX->display.mode = command == MODE_FIFO ? PRESENT_FIFO : PRESENT_MAILBOX;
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
    portTASK_USES_FLOATING_POINT();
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
            execute(result,&line);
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
