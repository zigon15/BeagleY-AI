#include "tickless.h"
#include "gtc_time.h"
#include "mailbox.h"
#include <kernel/freertos/dpl/common/ClockP_freertos_priv.h>

#if defined(BUILD_C75X)
#define TICK_TIMER CSL_TIMER1_CFG_BASE
#else
#include "rtosprint.h"
#define TICK_TIMER CSL_WKUP_TIMER0_CFG_BASE
#endif

/* WKUP_TIMER0 and TIMER1 use HFOSC0 with no prescaler. TimerP has no setter for the first
 * interval of an auto-reloading timer. Use the same posted-write protocol. */
enum {
    TCLR = 0x38, TCRR = 0x3c, TLDR = 0x40, TWPS = 0x48,
    START = 1, AUTO_RELOAD = 2,
    CYCLES_PER_US = 25,
    TICK_US = 1000000 / configTICK_RATE_HZ,
    TICK_CYCLES = TICK_US * CYCLES_PER_US,
    MAX_INTERVAL_US = UINT32_MAX / CYCLES_PER_US,
};

static uint32_t gtcHz;
static uint64_t originCount, originUs;

typedef struct {
    uint64_t start, asleep;
    uint32_t timerWakes, otherWakes, suppressed;
} SleepStats;

static SleepStats stats;

/* The SDK implementation is valid until we start changing the tick timer. */
uint64_t ClockP_getPeriodicTimeUsec(void);

uint64_t ClockP_getTimeUsec(void)
{
    if (!gtcHz)
        return ClockP_getPeriodicTimeUsec();
    return originUs + gtcToUsec(gtcCount() - originCount, gtcHz);
}

static void timerWrite(uint32_t reg, uint32_t value)
{
    uint32_t base = gClockCtrl.timerBaseAddr;
    uint32_t pending = 1U << ((reg - TCLR) / 4);
    while (HW_RD_REG32(base + TWPS) & pending) {}
    HW_WR_REG32(base + reg, value);
    while (HW_RD_REG32(base + TWPS) & pending) {}
}

static void startTimer(uint64_t delayUs, uint32_t mode)
{
    /* Limit the actual interval, including phase, before converting to cycles. */
    uint32_t us = delayUs < MAX_INTERVAL_US ? (uint32_t)delayUs : MAX_INTERVAL_US;
    timerWrite(TCRR, 0U - us * CYCLES_PER_US);
    timerWrite(TCLR, START | mode);
}

#if defined(BUILD_C75X)
static volatile bool sleeping, timerFired, ipcFired;

bool ticklessTimerInterrupt(void)
{
    timerFired = true;
    return sleeping;
}

void ticklessIpcInterrupt(void)
{
    /* The very first request can be delivered when the idle hook unmasks
     * events, before the GTC is calibrated. Skip IDLE even then; only a
     * suppressed tick needs the timer backstop. */
    ipcFired = true;
    if (sleeping) {
        /* An IRQ between the final check and IDLE must not strand the task
         * until the original long deadline. Bound that race to one tick. */
        TimerP_stop(gClockCtrl.timerBaseAddr);
        startTimer(TICK_US, AUTO_RELOAD);
    }
}
#endif

uint32_t ticklessInit(void)
{
    uint32_t hz = gtcFrequency();
    if (gClockConfig.timerBaseAddr != TICK_TIMER ||
        gClockConfig.timerInputClkHz != CYCLES_PER_US * 1000000U ||
        gClockConfig.timerInputPreScaler != 1 || gClockConfig.usecPerTick != TICK_US || !hz) {
#if !defined(BUILD_C75X)
        rtosPrintf("@ERROR Tickless idle: check WKUP_TIMER0 and SBL GTC configuration\r\n");
#endif
        return 0;
    }

    /* Verify the SBL's frequency and that the counter runs through idle before
     * depending on it. Leave the tick armed if the timebase is unavailable. */
    uint64_t startUs = ClockP_getPeriodicTimeUsec();
    uint64_t startCount = gtcCount();
    vTaskDelay(pdMS_TO_TICKS(10));
    taskENTER_CRITICAL();
    originUs = ClockP_getPeriodicTimeUsec();
    originCount = gtcCount();
    uint64_t elapsed = originUs - startUs;
    uint64_t measured = gtcToUsec(originCount - startCount, hz);
    if (elapsed && measured >= elapsed - elapsed / 50 && measured <= elapsed + elapsed / 50) {
        gtcHz = hz;
        stats.start = originCount;
        /* An up-counter overflows at 2^32, not UINT32_MAX. */
        gClockCtrl.timerReloadCount = 0U - TICK_CYCLES;
        timerWrite(TLDR, gClockCtrl.timerReloadCount);
    }
    taskEXIT_CRITICAL();
#if !defined(BUILD_C75X)
    if (gtcHz)
        rtosPrintf("@INFO Tickless WFI: WKUP_TIMER0, GTC %u Hz\r\n", (unsigned)gtcHz);
    else
        rtosPrintf("@ERROR Tickless idle: GTC failed the WFI timing check\r\n");
#endif
    return gtcHz;
}

/* R5 WFI wakes with CPSR.I set. C75 IDLE requires global event delivery. */
bool ticklessWaitForInterrupt(void)
{
    uint64_t before = gtcHz ? gtcCount() : 0;
#if defined(BUILD_C75X)
    timerFired = ipcFired = false;
    taskEXIT_CRITICAL();
    if (!timerFired && !ipcFired) {
        if (gtcHz)
            ++MAILBOX->dspIdleEntries;
        portWAIT_FOR_INTERRUPT();
    }
    taskENTER_CRITICAL();
#else
    portWAIT_FOR_INTERRUPT();
#endif
    if (!gtcHz)
        return false;
    stats.asleep += gtcCount() - before;
    bool timer = TimerP_isOverflowed(gClockCtrl.timerBaseAddr);
#if defined(BUILD_C75X)
    timer = timer || timerFired;
#endif
    if (timer)
        ++stats.timerWakes;
    else
        ++stats.otherWakes;
#if defined(BUILD_C75X)
    MAILBOX->dspTimerWakes = stats.timerWakes;
    MAILBOX->dspOtherWakes = stats.otherWakes;
#endif
    return timer;
}

static void sleepUntil(uint32_t ticks)
{
    uint32_t base = gClockCtrl.timerBaseAddr;
    TimerP_stop(base);
    if (TimerP_isOverflowed(base)) {
        /* A regular tick raced the stop. Leave it for the original ISR. */
        TimerP_start(base);
        return;
    }

    uint64_t last = gClockCtrl.ticks;
    uint64_t deadline = (last + ticks) * TICK_US;
    uint64_t now = ClockP_getTimeUsec();
    bool timerWake = false;
    if (now < deadline) {
#if defined(BUILD_C75X)
        /* A long first interval, then a one-tick backstop if the first
         * expiry lands immediately before IDLE. No periodic IRQ during sleep. */
        sleeping = true;
        startTimer(deadline - now, AUTO_RELOAD);
#else
        startTimer(deadline - now, 0);
#endif
        timerWake = ticklessWaitForInterrupt();
        TimerP_stop(base);
#if defined(BUILD_C75X)
        sleeping = false;
#endif
        TimerP_clearOverflowInt(base);
        HwiP_clearInt(gClockConfig.timerHwiIntNum);
    }

    /* Anchor every interval to the same GTC epoch. Even an IRQ just
     * before a boundary must not restart a whole millisecond. */
    now = ClockP_getTimeUsec();
    uint64_t whole = now / TICK_US;
    if (whole < last)
        whole = last;
    startTimer((whole + 1) * TICK_US - now, AUTO_RELOAD);

    uint32_t elapsed = (uint32_t)(whole - last);
    gClockCtrl.ticks = whole;
    if (elapsed) {
        stats.suppressed += elapsed - (timerWake ? 1U : 0U);
#if defined(BUILD_C75X)
        MAILBOX->dspSuppressed = stats.suppressed;
#endif
        /* FreeRTOS 11.1 pends the unblock tick itself on exact equality.
         * Only lateness beyond the deadline needs additional pended ticks. */
        vTaskStepTick(elapsed < ticks ? elapsed : ticks);
        for (uint32_t i = ticks; i < elapsed; ++i)
            (void)xTaskIncrementTick();
    }
}

void ticklessSleep(uint32_t expectedTicks)
{
    /* The scheduler is suspended. Nest through vTaskStepTick's critical
     * section so it cannot unmask a pending UART or timer IRQ too early. */
    taskENTER_CRITICAL();
    if (eTaskConfirmSleepModeStatus() != eAbortSleep) {
        if (gtcHz)
            sleepUntil(expectedTicks);
        else
            ticklessWaitForInterrupt();
    }
    taskEXIT_CRITICAL();
}

#if !defined(BUILD_C75X)
void ticklessReport(void)
{
    if (!gtcHz)
        return;
    /* Only idle updates the counters. Start the next sample before UART TX
     * can block this task and let idle run again. */
    uint64_t now = gtcCount();
    SleepStats sample = stats;
    stats = (SleepStats){.start = now};
    uint64_t interval = now - sample.start;
    unsigned tenths = interval ? sample.asleep * 1000 / interval : 0;
    uint64_t sleepUs = gtcToUsec(sample.asleep, gtcHz);
    rtosPrintf("@TASK Power monitor:\r\n"
               "-{I} WKUP R5F: tickless WFI\r\n"
               "-{I} C75 totals: IDLE %u, timer %u, other %u, suppressed %u\r\n"
               "-{I} Sleep entries: %u\r\n-{I} Suppressed ticks: %u\r\n"
               "-{I} Timer wakeups: %u\r\n-{I} Other wakeups: %u\r\n"
               "-{I} Total sleep: %u.%u ms\r\n-{I} Sleep residency: %u.%u%%\r\n"
               "-COMPLETE\r\n\r\n",
               (unsigned)MAILBOX->dspIdleEntries, (unsigned)MAILBOX->dspTimerWakes,
               (unsigned)MAILBOX->dspOtherWakes, (unsigned)MAILBOX->dspSuppressed,
               (unsigned)(sample.timerWakes + sample.otherWakes), (unsigned)sample.suppressed,
               (unsigned)sample.timerWakes, (unsigned)sample.otherWakes,
               (unsigned)(sleepUs / 1000), (unsigned)(sleepUs / 100 % 10),
               tenths / 10, tenths % 10);
}
#endif
