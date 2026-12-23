#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <drivers/soc.h>
#include <drivers/sciclient.h>
#include "boot.h"
#include "command.h"
#include "camera_controls.h"
#include "dss_clock.h"
#include "vision.h"

static void testInput(void)
{
    CommandLine line = {0};
    const char *input = "help\r\n  MoNitor  \ntasks\rstatus\nclox\bcks\rretty\177\177ry\r"
                         "retry\003\n?\nunknown\n01234567890123456789012345678901reset\nstatus\n"
                         " ReSeT \r\nreset now\nreset\003";
    const enum Input expected[] = {HELP,MONITOR,MONITOR,STATUS,CLOCKS,RETRY,
                                   EMPTY,EMPTY,HELP,UNKNOWN,TOO_LONG,STATUS,RESET_BOOT,UNKNOWN,EMPTY};
    unsigned count = 0;
    for (; *input; ++input) {
        enum Input event = commandInput(&line, *input);
        if (event == IGNORE || event == ECHO || event == ERASE || event == REDRAW)
            continue;
        assert(count < sizeof(expected)/sizeof(*expected) && event == expected[count]);
        ++count;
    }
    assert(count == sizeof(expected)/sizeof(*expected));
}

static enum Input keys(CommandLine *line, const char *s)
{
    enum Input event = IGNORE;
    while (*s) {
        event = commandInput(line,*s++);
        assert(line->cursor <= line->used && line->used < LINE_BYTES);
        assert(line->bytes[line->used] == '\0');
    }
    return event;
}

static void testEditor(void)
{
    CommandLine l = {0};
    assert(keys(&l,"\033[A") == IGNORE && keys(&l,"\033[B") == IGNORE);
    assert(keys(&l,"monitor\r") == MONITOR);
    assert(keys(&l,"\n") == IGNORE);
    assert(keys(&l,"  MONITOR \n") == MONITOR && l.count == 1);
    assert(keys(&l,"status\n") == STATUS);
    assert(keys(&l,"hep\033[D\033[A") == REDRAW && !strcmp(l.bytes,"status"));
    assert(keys(&l,"\033OA") == REDRAW && !strcmp(l.bytes,"monitor"));
    assert(keys(&l,"\033[A") == IGNORE);
    assert(keys(&l,"\033[B\033[B") == REDRAW && !strcmp(l.bytes,"hep") && l.cursor == 2);
    assert(keys(&l,"l\033[C\r") == HELP);
    assert(keys(&l,"xclocks\033[H\033[3~\033[F\r") == CLOCKS);
    assert(keys(&l,"sttus\033[1~\033[C\033[Ca\033[4~\r") == STATUS);
    assert(keys(&l,"prxofile\033[H\033[C\033[C\033[C\b\r") == PROFILE);
    assert(keys(&l,"reset\025") == REDRAW && !l.used);
    assert(keys(&l,"mode fifo\r") == MODE_FIFO);
    assert(keys(&l,"mode mailbox\r") == MODE_MAILBOX);
    assert(keys(&l,"stats\r") == STATS_CMD && keys(&l,"bench\r") == BENCH_CMD);
    assert(keys(&l,"bench cached\r") == BENCH_CMD);
    assert(keys(&l,"DMA MODE CPU\r") == DMA_MODE && l.value == 1);
    assert(keys(&l,"dma mode dma\r") == DMA_MODE && l.value == 2);
    assert(keys(&l,"dma mode auto\r") == DMA_MODE && l.value == 0);
    assert(keys(&l,"dma mode junk\r") == UNKNOWN);
    assert(keys(&l,"dma profile\r") == DMA_REPORT && keys(&l,"dma channels\r") == DMA_REPORT);
    assert(keys(&l,"dma bench\r") == DMA_BENCH && keys(&l,"gfx bench\r") == BENCH_CMD);
    assert(keys(&l,"display planes\r") == DISPLAY_PLANES && keys(&l,"memory pools\r") == MEMORY_REPORT);
    assert(keys(&l,"display direct on\r") == DISPLAY_DIRECT && l.value);
    assert(keys(&l,"display direct off\r") == DISPLAY_DIRECT && !l.value);
    assert(keys(&l,"demo faces\r") == DEMO_VISION && l.value == FACES);
    assert(keys(&l,"demo classify\r") == DEMO_VISION && l.value == CLASSIFY);
    assert(keys(&l,"demo pose\r") == DEMO_VISION && l.value == POSE);
    assert(keys(&l,"demo tracking\r") == DEMO_VISION && l.value == TRACKING);
    assert(keys(&l,"demo depth\r") == DEMO_VISION && l.value == DEPTH);
    assert(keys(&l,"DEMO POSE6D\r") == DEMO_VISION && l.value == POSE6D);
    assert(keys(&l,"ai freeze\r") == AI_FREEZE && l.value);
    assert(keys(&l,"ai resume\r") == AI_FREEZE && !l.value);
    assert(keys(&l,"ai fullscreen on\r") == AI_FULLSCREEN && l.value);
    assert(keys(&l,"ai grid on\r") == AI_GRID && l.value);
    assert(keys(&l,"ai grid off\r") == AI_GRID && !l.value);
    assert(keys(&l,"ai grid 1\r") == UNKNOWN && keys(&l,"ai alignment\r") == AI_ALIGNMENT);
    assert(keys(&l,"ai overlay off\r") == AI_OVERLAY && !l.value);
    assert(keys(&l,"ai pixelate on\r") == AI_PIXELATE && l.value);
    assert(keys(&l,"ai contours on\r") == AI_CONTOURS && l.value);
    assert(keys(&l,"ai palette gray\r") == AI_PALETTE && l.value);
    assert(keys(&l,"ai palette color\r") == AI_PALETTE && !l.value);
    assert(keys(&l,"ai line 77\r") == AI_LINE && l.value == 77);
    assert(keys(&l,"ai line 100\r") == UNKNOWN && keys(&l,"ai line 0\r") == UNKNOWN);
    assert(keys(&l,"ai lens 432 415 320 180\r") == AI_LENS && l.lens[3] == 180);
    assert(keys(&l,"ai lens 432 415 320 360\r") == UNKNOWN);
    assert(keys(&l,"ai lens default\r") == AI_LENS && !l.lens[0]);
    assert(keys(&l,"ai cache\r") == AI_MODELS);
    assert(keys(&l,"Camera probe\r") == CAM_PROBE);
    assert(keys(&l,"camera start\r") == CAM_START && keys(&l,"camera stop\r") == CAM_STOP);
    assert(keys(&l,"camera raw\r") == CAM_RAW && keys(&l,"camera test\r") == CAM_TEST);
    assert(keys(&l,"camera pattern\r") == CAM_PATTERN && keys(&l,"camera stats\r") == CAM_STATUS);
    assert(keys(&l,"camera rgb\r") == CAM_RGB && keys(&l,"CAMERA GRAY\r") == CAM_GRAY);
    assert(keys(&l,"camera dss\r") == CAM_DSS && keys(&l,"camera gray 1\r") == UNKNOWN);
    assert(keys(&l,"camera gain 10\r") == CAM_GAIN && l.value == 10);
    assert(keys(&l,"camera gain 11\r") == UNKNOWN && keys(&l,"camera gain -1\r") == UNKNOWN);
    assert(keys(&l,"camera exposure 10000\r") == CAM_EXPOSURE && l.value == 10000);
    assert(keys(&l,"camera exposure 19\r") == UNKNOWN && keys(&l,"camera exposure 33251\r") == UNKNOWN);
    assert(keys(&l,"camera exposure 4294967300\r") == UNKNOWN);
    assert(keys(&l,"camera auto on\r") == CAM_AUTO && l.value == 1);
    assert(keys(&l,"camera auto off\r") == CAM_AUTO && l.value == 0);
    assert(keys(&l,"camera auto maybe\r") == UNKNOWN);
    assert(keys(&l,"camera auto fast\r") == CAM_RESPONSE && l.value == RESPONSE_FAST);
    assert(keys(&l,"camera auto normal\r") == CAM_RESPONSE && l.value == RESPONSE_NORMAL);
    assert(keys(&l,"camera dpc on\r") == CAM_DPC && l.value == DPC_HIGH && l.value == 1);
    assert(keys(&l,"camera dpc off\r") == CAM_DPC && l.value == DPC_OFF);
    assert(keys(&l,"camera dpc low\r") == CAM_DPC && l.value == DPC_LOW);
    assert(keys(&l,"CAMERA DPC Medium\r") == CAM_DPC && l.value == DPC_MEDIUM);
    assert(keys(&l,"camera dpc high\r") == CAM_DPC && l.value == DPC_HIGH);
    assert(keys(&l,"camera dpc auto\r") == CAM_DPC && l.value == DPC_AUTO);
    assert(keys(&l,"camera dpc low extra\r") == UNKNOWN && keys(&l,"camera dpc\r") == UNKNOWN);
    assert(!strcmp(dpcName(DPC_AUTO+1),"unknown"));
    assert(keys(&l,"camera dpc fast\r") == UNKNOWN && keys(&l,"camera dpc 1\r") == UNKNOWN);
    assert(keys(&l,"camera noise auto\r") == CAM_NOISE && l.value == NOISE_AUTO);
    assert(keys(&l,"camera noise off\r") == CAM_NOISE && l.value == NOISE_OFF);
    assert(keys(&l,"camera noise low\r") == CAM_NOISE && l.value == NOISE_LOW);
    assert(keys(&l,"camera noise medium\r") == CAM_NOISE && l.value == NOISE_MEDIUM);
    assert(keys(&l,"camera noise HIGH\r") == CAM_NOISE && l.value == NOISE_HIGH);
    assert(keys(&l,"camera noise high extra\r") == UNKNOWN);
    assert(keys(&l,"camera gain auto\r") == CAM_GAIN && !l.value);
    assert(keys(&l,"camera exposure auto\r") == CAM_EXPOSURE && !l.value);
    assert(keys(&l,"camera wb 160 100 200\r") == CAM_WB && l.value == packWhite(160,100,200));
    assert(keys(&l,"camera wb auto\r") == CAM_WB && !l.value);
    assert(keys(&l,"camera wb 50 50 50\r") == CAM_WB);
    assert(keys(&l,"camera wb 50 50\r") == UNKNOWN && keys(&l,"camera wb 49 100 200\r") == UNKNOWN);
    assert(keys(&l,"camera wb 100 100 401\r") == UNKNOWN && keys(&l,"camera wb 80 80 80x\r") == UNKNOWN);
    assert(keys(&l,"camera saturation 0\r") == CAM_SATURATION && !l.value);
    assert(keys(&l,"camera saturation 120\r") == CAM_SATURATION && l.value == 120);
    assert(keys(&l,"camera saturation 201\r") == UNKNOWN && keys(&l,"camera saturation\r") == UNKNOWN);
    assert(keys(&l,"camera contrast 110\r") == CAM_CONTRAST && l.value == 110);
    assert(keys(&l,"camera contrast 151\r") == UNKNOWN && keys(&l,"camera gamma 0\r") == UNKNOWN);
    assert(keys(&l,"camera gamma 105\r") == CAM_GAMMA && l.value == 105);
    assert(keys(&l,"camera ccm off\r") == CAM_CCM && !l.value);
    assert(keys(&l,"camera meter H3A\r") == CAM_METER && l.value == 1);
    assert(keys(&l,"camera meter raw\r") == CAM_METER && !l.value);
    assert(keys(&l,"demo dashboard\r") == DEMO_CAMERA && keys(&l,"demo plots\r") == DEMO_PLOTS);
    assert(keys(&l,"demo camera\r") == DEMO_CAMERA && keys(&l,"demo preview\r") == DEMO_PREVIEW);
    assert(keys(&l,"Demo Segmentation\r") == AI_START && keys(&l,"ai start\r") == AI_START);
    assert(keys(&l,"DeMo YoLo\r") == DEMO_YOLO && keys(&l,"demo yolo extra\r") == UNKNOWN);
    assert(keys(&l,"ai stop\r") == AI_STOP && keys(&l,"ai status\r") == AI_STATUS);
    assert(keys(&l,"AI bench\r") == AI_BENCH && keys(&l,"ai profile\r") == AI_PROFILE);
    assert(keys(&l,"ai stats\r") == AI_STATS && keys(&l,"ai reset\r") == UNKNOWN);
    assert(keys(&l,"ai models\r") == AI_MODELS);
    assert(keys(&l,"AI Threshold 20\r") == AI_THRESHOLD && l.value == 20);
    assert(keys(&l,"ai threshold\r") == AI_THRESHOLD && !l.value);
    assert(keys(&l,"ai threshold 1\r") == AI_THRESHOLD && l.value == 1);
    assert(keys(&l,"ai threshold 100\r") == AI_THRESHOLD && l.value == 100);
    assert(keys(&l,"ai threshold 0\r") == UNKNOWN && keys(&l,"ai threshold 101\r") == UNKNOWN);
    assert(keys(&l,"ai threshold 25x\r") == UNKNOWN && keys(&l,"ai threshold -5\r") == UNKNOWN);
    assert(keys(&l,"render base\r") == UNKNOWN && keys(&l,"bench base\r") == UNKNOWN);
    assert(keys(&l,"reset\033[8~\003") == EMPTY);
    assert(keys(&l,"\033[99~\r") == EMPTY);
    for (int i = 0; i < 12; ++i) {
        char cmd[12];
        snprintf(cmd,sizeof(cmd),"item%d\n",i);
        assert(keys(&l,cmd) == UNKNOWN);
    }
    assert(l.count == HISTORY);
    for (unsigned i = 0; i < HISTORY; ++i)
        assert(keys(&l,"\033[A") == REDRAW);
    assert(keys(&l,"\033[A") == IGNORE && !strcmp(l.bytes,"item4"));
    assert(keys(&l,"\003") == EMPTY);
    assert(keys(&l,"\033[A") == REDRAW && !strcmp(l.bytes,"item11"));
}

static void testBootMode(void)
{
    uint32_t pins = 0xa5a502c5U, next = 0;
    assert(bootManagerPins(pins, &next));
    assert(next == 0xa5a50245U);
    assert(!bootManagerPins(next, &next));            /* standalone filesystem boot */
    assert(!bootManagerPins(pins & ~(1U<<9), &next)); /* MMC0 */
    assert(!bootManagerPins(pins ^ (1U<<3), &next));  /* different primary boot mode */
}

/* Link the actual clock sequence against the SDK's API with scripted
 * responses. Exercise failures without needing to map any DSS registers. */
static CSL_main_ctrl_mmr_cfg0Regs ctrl;
static uint32_t parent[256];
static unsigned calls, failAt, queryCall, wrongParent, locks, unlocks;
static bool gated, stuckMux, stuckLocked, stuckOpen;
static uint64_t pixel;

void SOC_controlModuleUnlockMMR(uint32_t domain, uint32_t partition)
{
    assert(domain == SOC_DOMAIN_ID_MAIN && partition == 1);
    ++unlocks;
    if (!stuckLocked)
        ctrl.LOCK1_KICK0 |= 1;
}

void SOC_controlModuleLockMMR(uint32_t domain, uint32_t partition)
{
    assert(domain == SOC_DOMAIN_ID_MAIN && partition == 1);
    ++locks;
    if (!stuckOpen)
        ctrl.LOCK1_KICK0 &= ~1U;
}

static int32_t result(uint32_t timeout)
{
    assert(timeout && timeout != SystemP_WAIT_FOREVER);
    return ++calls == failAt ? SystemP_FAILURE : SystemP_SUCCESS;
}

int32_t Sciclient_pmSetModuleClkParent(uint32_t dev, uint32_t clk, uint32_t value, uint32_t wait)
{
    assert(clk == 0 && dev < 256);
    if (dev == 245) {
        assert(ctrl.LOCK1_KICK0 & 1);
        if (!stuckMux)
            ctrl.DPI0_OUT_SEL = (ctrl.DPI0_OUT_SEL & ~3U) | value;
    }
    parent[dev] = value;
    return result(wait);
}

int32_t Sciclient_pmGetModuleClkParent(uint32_t dev, uint32_t clk, uint32_t *value, uint32_t wait)
{
    assert(clk == 0 && dev < 256);
    *value = wrongParent == dev ? 99 : parent[dev];
    return result(wait);
}

int32_t Sciclient_pmSetModuleState(uint32_t dev, uint32_t state, uint32_t flags, uint32_t wait)
{
    assert(dev == 232 && state == TISCI_MSG_VALUE_DEVICE_SW_STATE_ON && flags);
    return result(wait);
}

int32_t Sciclient_pmSetModuleRst(uint32_t dev, uint32_t reset, uint32_t wait)
{
    assert(dev == 232 && !reset);
    return result(wait);
}

int32_t Sciclient_pmModuleClkRequest(uint32_t dev, uint32_t clk, uint32_t state,
                                     uint32_t flags, uint32_t wait)
{
    assert(dev == 232 && clk == 0);
    gated = state == TISCI_MSG_VALUE_CLOCK_SW_STATE_UNREQ;
    assert(!gated || (flags & TISCI_MSG_FLAG_CLOCK_ALLOW_FREQ_CHANGE));
    return result(wait);
}

int32_t Sciclient_pmQueryModuleClkFreq(uint32_t dev, uint32_t clk, uint64_t hz,
                                      uint64_t *possible, uint32_t wait)
{
    assert(gated && dev == 232 && clk == 0 && hz == 148500000);
    *possible = hz;
    queryCall = calls+1;
    return result(wait);
}

int32_t Sciclient_pmSetModuleClkFreq(uint32_t dev, uint32_t clk, uint64_t hz,
                                    uint32_t flags, uint32_t wait)
{
    assert(gated && dev == 232 && clk == 0 && hz == 148500000);
    assert(flags & TISCI_MSG_FLAG_CLOCK_ALLOW_FREQ_CHANGE);
    assert(parent[240] == 1 && parent[241] == 2 && parent[245] == 2 && parent[232] == 1);
    return result(wait);
}

int32_t Sciclient_pmGetModuleState(uint32_t dev, uint32_t *power, uint32_t *reset,
                                  uint32_t *losses, uint32_t wait)
{
    assert(dev == 232);
    *power = TISCI_MSG_VALUE_DEVICE_HW_STATE_ON;
    *reset = *losses = 0;
    return result(wait);
}

int32_t Sciclient_pmModuleGetClkStatus(uint32_t dev, uint32_t clk, uint32_t *ready, uint32_t wait)
{
    assert(dev == 232 && clk == 0);
    *ready = TISCI_MSG_VALUE_CLOCK_HW_STATE_READY;
    return result(wait);
}

int32_t Sciclient_pmGetModuleClkFreq(uint32_t dev, uint32_t clk, uint64_t *hz, uint32_t wait)
{
    assert(dev == 232 && (clk == 0 || clk == 8));
    *hz = clk ? 200000000 : pixel;
    return result(wait);
}

int main(void)
{
    testInput();
    testEditor();
    testBootMode();
    ClockReport r;
    ctrl.DPI0_OUT_SEL = 0x101; /* default DSS0 DPI1, with unrelated bits */
    ctrl.LOCK1_KICK0 = 0x100;
    pixel = 148500000;
    assert(pixelClock(&r,&ctrl) && r.pixelRead && r.pixelHz == pixel && !gated);
    assert(ctrl.DPI0_OUT_SEL == 0x102 && ctrl.LOCK1_KICK0 == 0x100);
    assert(locks == 1 && unlocks == 1 && r.count <= MAX_CLOCK_STEPS);
    unsigned steps = calls;
    for (failAt = 1; failAt <= steps; ++failAt) {
        calls = 0;
        bool ok = pixelClock(&r,&ctrl);
        assert(ctrl.LOCK1_KICK0 == 0x100 && locks == unlocks);
        assert(ok == (failAt == queryCall)); /* query is advisory */
        bool found = false;
        for (unsigned i = 0; i < r.count; ++i)
            if (!r.step[i].valid && r.step[i].status == SystemP_FAILURE)
                found = true;
        assert(found && !gated && r.pixelRead == (failAt != steps));
    }
    failAt = 0;
    wrongParent = 245;
    assert(!pixelClock(&r,&ctrl) && r.pixelRead && !(ctrl.LOCK1_KICK0 & 1));
    wrongParent = 0;
    ctrl.DPI0_OUT_SEL = 1;
    stuckMux = true;
    assert(!pixelClock(&r,&ctrl) && parent[245] == 2 && !(ctrl.LOCK1_KICK0 & 1));
    stuckMux = false;
    stuckLocked = true;
    assert(!pixelClock(&r,&ctrl) && ctrl.DPI0_OUT_SEL == 1);
    stuckLocked = false;
    stuckOpen = true;
    assert(!pixelClock(&r,&ctrl) && (ctrl.LOCK1_KICK0 & 1));
    stuckOpen = false;
    unsigned changes = locks + unlocks;
    assert(pixelClock(&r,&ctrl) && (ctrl.LOCK1_KICK0 & 1));
    assert(changes == locks + unlocks); /* preserve a previously unlocked partition */
    pixel = 150000000;
    assert(!pixelClock(&r,&ctrl) && r.pixelRead && r.pixelHz == pixel);
    pixel = 148500000;
    assert(pixelClock(&r,&ctrl) && r.pixelHz == pixel);
    printf("@INFO CLI reset, boot selection, VOUT0 locking, %u clock failures and retry passed\r\n", steps);
    return 0;
}
