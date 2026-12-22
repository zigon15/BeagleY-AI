#include "display.h"
#include "present.h"
#include "video.h"
#include "scaler.h"
#include "gtc_time.h"
#include "ipc.h"
#include <drivers/soc.h>
#include <drivers/pinmux.h>
#include <drivers/dss/v1/hw_include/V3/cslr_dss.h>
#include <drivers/hw_include/j722s/cslr_intr_mcu_r5fss0_core0.h>
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <kernel/dpl/HwiP.h>
#include <kernel/dpl/SemaphoreP.h>

/* J722S DSS1 DPI0 (zero-based VP0 in the device tree) is VP1 in the
 * register map. In preview mode VID scales NV12 under a 1:1 ARGB VIDL1. */
static CSL_dss_commonRegs *const dss = (void *)CSL_DSS1_COMMON_BASE;
static CSL_dss_vidRegs *const vid = (void *)CSL_DSS1_VID_BASE;
static CSL_dss_vidl1Regs *const lite = (void *)CSL_DSS1_VIDL1_BASE;
static CSL_dss_ovr1Regs *const overlay = (void *)CSL_DSS1_OVR1_BASE;
static CSL_dss_vp1Regs *const vp = (void *)CSL_DSS1_VP1_BASE;
static HwiP_Object irq;
static SemaphoreP_Object sync;
static bool irqInstalled;
static Presentation screen;
static VideoPlane video;
static Canvas view[SCANOUT_BUFFERS];
static bool overlayActive;
static unsigned videoWidth, videoHeight;
static uint32_t *address[SCANOUT_BUFFERS];
static FrameSample timing[SCANOUT_BUFFERS];
static bool sawLine;
static volatile uint32_t lastVsync;
static uint32_t timeoutTicks;

/* Only the display ISR and its IRQ-masked queue operation write the
 * profile. Publish after all 120 frames have a known presentation outcome. */
static void resolve(unsigned slot, uint32_t now, bool shown)
{
    const FrameSample *s = &timing[slot];
    Profile *p = &MAILBOX->profile;
    if (s->ticket && s->ticket == MAILBOX->profileRequest && profileResolve(p,s,now,shown)) {
        p->vsyncs = MAILBOX->vsyncs-p->vsyncs;
        p->repeats = MAILBOX->repeated-p->repeats;
        p->underflows = MAILBOX->underflows-p->underflows;
        barrier();
        MAILBOX->profileDone = s->ticket;
    }
}

static void dpiPins(void)
{
    Pinmux_PerCfg_t pins[29];
    unsigned n = 0;
    /* DATA0..15, HSYNC, DE, VSYNC and PCLK are contiguous on AM67A.
     * The top eight bits share pads with the GPMC address/data bus. */
    for (int pad = PIN_VOUT0_DATA0; pad <= PIN_VOUT0_PCLK; pad += 4)
        pins[n++] = (Pinmux_PerCfg_t){pad, PIN_MODE(0) | PIN_PULL_DISABLE};
    for (int pad = PIN_GPMC0_AD8; pad <= PIN_GPMC0_AD15; pad += 4)
        pins[n++] = (Pinmux_PerCfg_t){pad, PIN_MODE(1) | PIN_PULL_DISABLE};
    pins[n] = (Pinmux_PerCfg_t){PINMUX_END, 0};
    Pinmux_config(pins, PINMUX_DOMAIN_ID_MAIN);
}

static void initVideo(void)
{
    uint32_t n = lite->BUF_SIZE_STATUS & CSL_DSS_VIDL1_BUF_SIZE_STATUS_BUFSIZE_MASK;
    lite->BUF_THRESHOLD = ((n-1)<<16) | (n/2);
    lite->MFLAG_THRESHOLD = ((2*n/3)<<16) | (n/3);
    lite->PRELOAD = n/2;
    lite->BA_EXT_0 = lite->BA_EXT_1 = 0;
    lite->PIXEL_INC = lite->ROW_INC = 1;
    lite->GLOBAL_ALPHA = 255;
    lite->PICTURE_SIZE = ((HEIGHT-1)<<16) | (WIDTH-1);
    vid->BA_UV_EXT_0 = vid->BA_UV_EXT_1 = 0;
    vid->ROW_INC_UV = 1;
    videoWidth = videoHeight = 0;
    videoColorInit(vid);
}

static void armLatest(void)
{
    if (video.pending || (vp->CONTROL & CSL_DSS_VP1_CONTROL_GOBIT_MASK)) return;
    unsigned slot = presentArm(&screen);
    bool flip = slot != NO_BUFFER;
    if (!flip) slot = screen.front;
    Canvas c = view[slot];
    if (!c.w && !overlayActive) {
        if (!flip) return;
        vid->BA_0 = vid->BA_1 = (uintptr_t)address[slot];
    } else {
        if (!videoArm(&video,&MAILBOX->frames,c.w != 0,flip)) return;
        if (c.w) {
            lite->BA_0 = lite->BA_1 = (uintptr_t)address[slot];
            lite->ATTRIBUTES = CSL_DSS_VIDL1_ATTRIBUTES_ENABLE_MASK |
                CSL_DSS_VIDL1_ATTRIBUTES_PREMULTIPLYALPHA_MASK |
                (CSL_DSS_VIDL1_ATTRIBUTES_FORMAT_VAL_ARGB32_8888 << CSL_DSS_VIDL1_ATTRIBUTES_FORMAT_SHIFT);
            overlay->ATTRIBUTES[1] = CSL_DSS_OVR1_ATTRIBUTES_ENABLE_MASK |
                (CSL_DSS_OVR1_ATTRIBUTES_CHANNELIN_VAL_VIDL1 << CSL_DSS_OVR1_ATTRIBUTES_CHANNELIN_SHIFT);
            if (video.next.generation) {
                uint32_t base = (uintptr_t)framePixels(video.next);
                vid->BA_0 = vid->BA_1 = base;
                vid->BA_UV_0 = vid->BA_UV_1 = base + WIDTH*HEIGHT;
                if (videoWidth != (unsigned)c.w || videoHeight != (unsigned)c.h) {
                    videoWidth = c.w;
                    videoHeight = c.h;
                    videoSize(vid,videoWidth,videoHeight);
                }
                overlay->ATTRIBUTES[0] = CSL_DSS_OVR1_ATTRIBUTES_ENABLE_MASK |
                    ((uint32_t)c.x << CSL_DSS_OVR1_ATTRIBUTES_POSX_SHIFT) |
                    ((uint32_t)c.y << CSL_DSS_OVR1_ATTRIBUTES_POSY_SHIFT);
            } else {
                videoWidth = videoHeight = 0;
                overlay->ATTRIBUTES[0] = vid->ATTRIBUTES = 0;
            }
        } else {
            videoWidth = videoHeight = 0;
            lite->ATTRIBUTES = overlay->ATTRIBUTES[1] = 0;
            vid->SIZE = vid->PICTURE_SIZE;
            vid->BA_0 = vid->BA_1 = (uintptr_t)address[slot];
            vid->ATTRIBUTES = CSL_DSS_VID_ATTRIBUTES_ENABLE_MASK |
                (CSL_DSS_VID_ATTRIBUTES_FORMAT_VAL_XRGB32_8888 << CSL_DSS_VID_ATTRIBUTES_FORMAT_SHIFT);
            overlay->ATTRIBUTES[0] = CSL_DSS_OVR1_ATTRIBUTES_ENABLE_MASK;
        }
        overlayActive = c.w != 0;
    }
    barrier();
    vp->CONTROL |= CSL_DSS_VP1_CONTROL_GOBIT_MASK;
}

static void vsync(void *arg)
{
    (void)arg;
    uint32_t status = dss->VP_IRQSTATUS_0;
    uint32_t pipe = dss->VID_IRQSTATUS_0;
    uint32_t pipeLite = dss->VID_IRQSTATUS_1;
    dss->VP_IRQSTATUS_0 = status;
    dss->VID_IRQSTATUS_0 = pipe;
    dss->VID_IRQSTATUS_1 = pipeLite;
    dss->DISPC_IRQSTATUS = dss->DISPC_IRQSTATUS;
    (void)dss->DISPC_IRQSTATUS;
    if ((pipe | pipeLite) & CSL_DSS_COMMON_VID_IRQSTATUS_0_VIDBUFFERUNDERFLOW_IRQ_MASK)
        ++MAILBOX->underflows;
    if (status & CSL_DSS_COMMON_VP_IRQSTATUS_0_VPVSYNC_IRQ_MASK) {
        lastVsync = gtcLow();
        ++MAILBOX->vsyncs;
        /* A pending GO still owns both addresses. Only the display IRQ
         * retires the old front buffer, even if the render task is busy. */
        bool busy = (vp->CONTROL & CSL_DSS_VP1_CONTROL_GOBIT_MASK) != 0;
        if (videoVsync(&video,&MAILBOX->frames,busy)) {
            const FrameInfo *f = frameInfo(&MAILBOX->frames,video.front);
            if (f && f->id) {
                ++MAILBOX->camera.shown;
                MAILBOX->camera.latencyUs = gtcToUsec(lastVsync-f->timestamp,gtcFrequency());
            }
        }
        if (presentVsync(&screen,busy)) {
            ++MAILBOX->presented;
            resolve(screen.front,lastVsync,true);
            /* A repeated refresh never releases a producer credit. IPC
             * Notify is non-blocking and ISR safe; DDR carries the fence. */
            ++MAILBOX->retired;
            if (MAILBOX->mode == PRESENT_FIFO)
                notifyPeer();
        } else if (screen.live) {
            ++MAILBOX->repeated;
        }
        /* Snapshot the confirmed plane before programming a new shadow
         * address. Never wait for UART or touch pixel memory in the ISR. */
        VideoReport *r = &MAILBOX->video;
        uint32_t ticket = r->request;
        if (!busy && ticket != r->done) {
            videoReadback(vid,r);
            r->vsync = MAILBOX->vsyncs;
            r->generation = video.front.generation;
            barrier();
            r->done = ticket;
        }
        /* Arm the next FIFO address as soon as the previous one retires.
         * Mailbox normally waits for the late line IRQ; fall back to
         * VSync if the programmed line interrupt is absent. */
        if ((MAILBOX->mode == PRESENT_FIFO && screen.ready != NO_BUFFER) || !sawLine)
            armLatest();
        sawLine = false;
        SemaphoreP_post(&sync);
    }
    if (status & CSL_DSS_COMMON_VP_IRQSTATUS_0_VPPROGRAMMEDLINENUMBER_IRQ_MASK) {
        sawLine = true;
        armLatest();
    }
}

static bool startScanout(uint32_t *pixels)
{
    dss->DSS_SYSCONFIG |= CSL_DSS_COMMON_DSS_SYSCONFIG_SOFTRESET_MASK;
    uint64_t start = ClockP_getTimeUsec();
    MAILBOX->clocks.resetRead = true;
    for (;;) {
        uint32_t status = dss->DSS_SYSSTATUS;
        MAILBOX->clocks.sysStatus = status;
        if ((status & 3) == 3) // functional and first VP reset done
            break;
        if (ClockP_getTimeUsec() - start > 50000)
            return false;
    }
    uint32_t fifo = vid->BUF_SIZE_STATUS & CSL_DSS_VID_BUF_SIZE_STATUS_BUFSIZE_MASK;
    if (fifo < 2)
        return false;
    dss->DSS_CBA_CFG = (dss->DSS_CBA_CFG & ~0x3fu) | 1;
    dss->DISPC_GLOBAL_MFLAG_ATTRIBUTE = 2;
    /* Only a completed reset guarantees that abandoned DMA reads ended. */
    videoReset(&video,&MAILBOX->frames);
    overlayActive = false;
    for (unsigned i = 0; i < SCANOUT_BUFFERS; ++i) view[i] = (Canvas){0};
    initVideo();
    vid->BUF_THRESHOLD = ((fifo-1) << 16) | (fifo/2);
    vid->MFLAG_THRESHOLD = ((2*fifo/3) << 16) | (fifo/3);
    vid->PRELOAD = fifo/2;
    vid->BA_EXT_0 = vid->BA_EXT_1 = 0;
    vid->BA_0 = vid->BA_1 = (uintptr_t)pixels;
    vid->PIXEL_INC = vid->ROW_INC = 1;
    vid->GLOBAL_ALPHA = 255;
    vid->SIZE = vid->PICTURE_SIZE = ((HEIGHT-1) << 16) | (WIDTH-1);
    vid->ATTRIBUTES = CSL_DSS_VID_ATTRIBUTES_ENABLE_MASK |
        (CSL_DSS_VID_ATTRIBUTES_FORMAT_VAL_XRGB32_8888 << CSL_DSS_VID_ATTRIBUTES_FORMAT_SHIFT);
    overlay->ATTRIBUTES[0] = CSL_DSS_OVR1_ATTRIBUTES_ENABLE_MASK;

    /* CTA-861 VIC 16: 2200 x 1125 total, positive syncs, RGB888.
     * Vertical porches are literal; horizontal ones are encoded minus one. */
    vp->CONFIG = 0;
    vp->TIMING_H = ((148-1) << 20) | ((88-1) << 8) | (44-1);
    vp->TIMING_V = (36 << 20) | (4 << 8) | (5-1);
    vp->POL_FREQ = CSL_DSS_VP1_POL_FREQ_ALIGN_MASK | CSL_DSS_VP1_POL_FREQ_ONOFF_MASK;
    vp->SIZE_SCREEN = ((HEIGHT-1) << 16) | (WIDTH-1);

    HwiP_Params params;
    HwiP_Params_init(&params);
    params.intNum = CSLR_MCU_R5FSS0_CORE0_CPU0_INTR_DSS1_DISPC_INTR_REQ_0_0;
    params.callback = vsync;
    params.isPulse = 0;
    if (SemaphoreP_constructBinary(&sync, 0))
        return false;
    if (HwiP_construct(&irq, &params)) {
        SemaphoreP_destruct(&sync);
        return false;
    }
    irqInstalled = true;
    /* Keep the software mailbox replaceable until late in active scanout.
     * Reserve 16 lines (~237 us) plus blanking for the shadow writes. */
    vp->LINE_NUMBER = HEIGHT-16;
    dss->VP_IRQENABLE_0 = CSL_DSS_COMMON_VP_IRQENABLE_0_VPVSYNC_EN_MASK |
                          CSL_DSS_COMMON_VP_IRQENABLE_0_VPPROGRAMMEDLINENUMBER_EN_MASK;
    dss->DISPC_IRQENABLE_SET = 1; // VP1
    vp->CONTROL = CSL_DSS_VP1_CONTROL_ENABLE_MASK |
        (CSL_DSS_VP1_CONTROL_DATALINES_VAL_OALSB24B << CSL_DSS_VP1_CONTROL_DATALINES_SHIFT);
    return SemaphoreP_pend(&sync, ClockP_usecToTicks(100000)) == SystemP_SUCCESS;
}

void displayStop(void)
{
    /* Failed clock setup must never touch an unpowered DSS. */
    if (!irqInstalled)
        return;
    uintptr_t key = HwiP_disable();
    dss->DISPC_IRQENABLE_CLR = 1;
    dss->VP_IRQENABLE_0 = 0;
    vp->CONTROL &= ~CSL_DSS_VP1_CONTROL_ENABLE_MASK;
    dss->VP_IRQSTATUS_0 = dss->VP_IRQSTATUS_0;
    dss->DISPC_IRQSTATUS = 1;
    (void)dss->DISPC_IRQSTATUS;
    HwiP_destruct(&irq);
    irqInstalled = false;
    unsigned abandoned = (screen.ready != NO_BUFFER) + (screen.armed != NO_BUFFER);
    MAILBOX->discarded += abandoned;
    MAILBOX->retired += abandoned;
    HwiP_restore(key);
    SemaphoreP_destruct(&sync);
}

static bool waitForRefresh(Renderer *r, uint32_t start)
{
    uint32_t before = gtcLow();
    if (before-start > timeoutTicks ||
        SemaphoreP_pend(&sync, ClockP_usecToTicks(100000)) != SystemP_SUCCESS)
        return false;
    r->sample.ticks[BUFFER_WAIT] += gtcLow() - before;
    return true;
}

bool displayAcquire(Renderer *r)
{
    uint32_t start = gtcLow();
    for (;;) {
        uintptr_t key = HwiP_disable();
        bool stalled = gtcLow() - lastVsync > timeoutTicks;
        unsigned slot = presentAcquire(&screen);
        HwiP_restore(key);
        if (stalled)
            return false;
        if (slot != NO_BUFFER) {
            r->back = slot;
            return true;
        }
        if (!waitForRefresh(r,start))
            return false;
    }
}

bool displayQueue(Renderer *r)
{
    uint32_t start = gtcLow();
    for (;;) {
        uintptr_t key = HwiP_disable();
        unsigned previous = screen.ready;
        enum QueueResult result = presentQueue(&screen, MAILBOX->mode);
        if (result != QUEUE_FULL) {
            r->sample.ready = gtcLow();
            view[r->back] = r->video;
            ++MAILBOX->rendered;
            if (result == REPLACED) {
                ++MAILBOX->discarded;
                ++MAILBOX->retired;
                resolve(previous,r->sample.ready,false);
            }
            FrameSample *s = &timing[r->back];
            *s = r->sample;
            if (s->ticket) {
                Profile *p = &MAILBOX->profile;
                if (s->ticket != MAILBOX->profileRequest ||
                    !profileRender(p,s,s->diagnostics ? &r->stats : NULL)) {
                    s->ticket = 0;
                } else if (p->count == 1) {
                    p->vsyncs = MAILBOX->vsyncs;
                    p->repeats = MAILBOX->repeated;
                    p->underflows = MAILBOX->underflows;
                }
            }
            /* FIFO never replaces a waiting frame. Program its shadow
             * address immediately, retaining both buffers until GO clears. */
            if (MAILBOX->mode == PRESENT_FIFO)
                armLatest();
        }
        HwiP_restore(key);
        if (result != QUEUE_FULL)
            return true;
        if (!waitForRefresh(r,start))
            return false;
    }
}

enum DisplayState displayStart(const Renderer *r)
{
    presentInit(&screen);
    timeoutTicks = gtcFrequency()/10;
    sawLine = false;
    for (unsigned i = 0; i < SCANOUT_BUFFERS; ++i)
        address[i] = r->buffers[i].pixels;
    uint32_t *pixels = address[0];
    MAILBOX->bridgeId = MAILBOX->bridgeStatus = 0;
    if (!pixelClock(&MAILBOX->clocks, (const CSL_main_ctrl_mmr_cfg0Regs *)CSL_CTRL_MMR0_CFG0_BASE))
        return CLOCK_ERROR;
    dpiPins();
    /* Dim test bars stay visible if command IPC fails after HDMI starts.
     * Avoid a bright flash on the way to the black plot background. */
    static const uint32_t bars[] = {
        0x202020, 0x202000, 0x002020, 0x002000, 0x200020, 0x200000, 0x000020, 0
    };
    for (int y = 0; y < HEIGHT; ++y)
        for (int x = 0; x < WIDTH; ++x)
            pixels[y*WIDTH+x] = bars[x/(WIDTH/8)];
    CacheP_wbAll(CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (!startScanout(pixels))
        return DSS_ERROR;
    MAILBOX->state = SCANOUT;
    return bridgeStart();
}
