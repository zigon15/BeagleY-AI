/* Use the SDK's actual ready/delayed lists, tick stepping and scheduler resume.
 * Exercise both timer paths with the same host scheduler, replacing CPU
 * instructions, context switches and MMIO with deterministic events. */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <drivers/soc.h>
#include <drivers/hw_include/hw_types.h>
#include <drivers/hw_include/cslr_gtc.h>
#include "FreeRTOS.h"
#include "mailbox.h"

static struct mailbox shared;
#undef MAILBOX
#define MAILBOX (&shared)

#undef portYIELD
#undef portDISABLE_INTERRUPTS
#undef portENABLE_INTERRUPTS
#undef configASSERT
/* The R5F's configASSERT casts pointers to 32 bits. */
#define configASSERT(condition) assert(condition)
#define portYIELD() ((void)0)
#define portDISABLE_INTERRUPTS() ((void)0)
#define portENABLE_INTERRUPTS() ((void)0)
#include "tasks.c"

static uint32_t readReg(uintptr_t addr);
static void writeReg(uintptr_t addr, uint32_t value);
static void waitForIrq(void);
static void calibrationDelay(uint32_t ticks);
#undef HW_RD_REG32
#undef HW_WR_REG32
#undef portWAIT_FOR_INTERRUPT
#define HW_RD_REG32 readReg
#define HW_WR_REG32 writeReg
#define portWAIT_FOR_INTERRUPT waitForIrq
#define vTaskDelay calibrationDelay
#ifdef TEST_C75
#define BUILD_C75X
#define TIMER_BASE CSL_TIMER1_CFG_BASE
#define TIMER_IRQ 9
#else
#define TIMER_BASE CSL_WKUP_TIMER0_CFG_BASE
#define TIMER_IRQ 138
#endif
#include "tickless.c"

ClockP_Config gClockConfig = {
    .timerBaseAddr = TIMER_BASE, .timerHwiIntNum = TIMER_IRQ,
    .timerInputClkHz = 25000000, .timerInputPreScaler = 1, .usecPerTick = 1000,
};
static uint32_t control, counter, reload, irq, depth, waits;
static uint64_t us, uartAt, lateUs;
static bool gtcRunning;
static char logText[512];

void _DebugP_logZone(uint32_t zone, char *format, ...)
{
    assert(!depth);
    va_list args;
    va_start(args, format);
    vsnprintf(logText, sizeof(logText), format, args);
    va_end(args);
}

#ifdef TEST_C75
static bool ipcOnUnmask;
#endif
void vPortEnterCritical(void) { ++depth; }
void vPortExitCritical(void)
{
    assert(depth);
    --depth;
#ifdef TEST_C75
    if (!depth && ipcOnUnmask) {
        ipcOnUnmask = false;
        ++depth;
        ticklessIpcInterrupt();
        --depth;
    }
#endif
}
void vApplicationLoadHook(void) {}
void vPortTimerTickHandler(void) { xTaskIncrementTick(); }
void TimerP_stop(uint32_t base) { assert(depth); control &= ~1U; }
void TimerP_start(uint32_t base) { control |= 1; }
uint32_t TimerP_isOverflowed(uint32_t base) { return irq; }
void TimerP_clearOverflowInt(uint32_t base) { irq = 0; }
void ClockP_timerClearOverflowInt(uint32_t base) { TimerP_clearOverflowInt(base); }
uint32_t ClockP_getTimerCount(uint32_t base) { return counter; }
void HwiP_clearInt(uint32_t n) { assert(n == TIMER_IRQ && !irq && depth); }

static uint32_t readReg(uintptr_t addr)
{
    uint64_t count = gtcRunning ? us * 200 + UINT32_MAX - 50 : 0;
    if (addr == TIMER_BASE + 0x48)
        return 0;
    switch (addr - CSL_WKUP_GTC0_GTC_CFG1_BASE) {
    case CSL_GTC_CFG1_CNTCR: return 1;
    case CSL_GTC_CFG1_CNTFID0: return 200000000;
    case CSL_GTC_CFG1_CNTCV_HI: return count >> 32;
    case CSL_GTC_CFG1_CNTCV_LO: return count;
    default: abort();
    }
}

static void writeReg(uintptr_t addr, uint32_t value)
{
    assert(depth);
    switch (addr - TIMER_BASE) {
    case 0x38: control = value; break;
    case 0x3c: assert(!(control & 1)); counter = value; break;
    case 0x40: reload = value; break;
    default: abort();
    }
}

static void waitForIrq(void)
{
    assert(control & 1);
#ifdef TEST_C75
    assert(!depth);
#else
    assert(depth);
#endif
    ++waits;
    uint64_t expires = us + (0U - counter) / 25;
    if (uartAt < expires) {
        us = uartAt;
#ifdef TEST_C75
        ++depth;
        ticklessIpcInterrupt();
        --depth;
#endif
    } else {
        us = expires + lateUs;
        irq = 1;
        if (control & 2)
            counter = reload;
        else
            control = 0;
#ifdef TEST_C75
        if (ticklessTimerInterrupt())
            irq = 0;
#endif
    }
}

static void calibrationDelay(uint32_t ticks)
{
    us += ticks * 1000;
    gClockCtrl.ticks += ticks;
}

static TCB_t idle, monitor, uart;
static List_t rx;

static bool isReady(TCB_t *task)
{
    return listIS_CONTAINED_WITHIN(&pxReadyTasksLists[task->uxPriority], &task->xStateListItem);
}

static void ready(TCB_t *task, unsigned priority)
{
    task->uxPriority = priority;
    vListInitialiseItem(&task->xStateListItem);
    vListInitialiseItem(&task->xEventListItem);
    listSET_LIST_ITEM_OWNER(&task->xStateListItem, task);
    listSET_LIST_ITEM_OWNER(&task->xEventListItem, task);
    prvAddTaskToReadyList(task);
    pxCurrentTCB = task;
}

static void setup(TickType_t start, TickType_t delay, unsigned phase)
{
    prvInitialiseTaskLists();
    xTickCount = start;
    xNextTaskUnblockTime = portMAX_DELAY;
    uxCurrentNumberOfTasks = 3;
    uxTopReadyPriority = 0;
    xYieldPendings[0] = pdFALSE;
    vListInitialise(&rx);
    ready(&uart, 2);
    vTaskPlaceOnEventList(&rx, portMAX_DELAY);
    ready(&monitor, 1);
    assert(xTaskDelayUntil(&start, delay));
    ready(&idle, 0);
    gClockCtrl.ticks = xTickCount;
    us = gClockCtrl.ticks * 1000 + phase;
    counter = reload + phase * 25;
    control = 3;
    irq = waits = lateUs = 0;
    uartAt = UINT64_MAX;
}

static void runIdle(void)
{
    vApplicationIdleHook();
    TickType_t expected = prvGetExpectedIdleTime();
    if (expected >= configEXPECTED_IDLE_TIME_BEFORE_SLEEP) {
        vTaskSuspendAll();
        portSUPPRESS_TICKS_AND_SLEEP(expected);
        assert(!depth && control == 3);
        if (us == uartAt)
            assert(xTaskRemoveFromEventList(&rx));
        xTaskResumeAll();
    }
    /* Also deliver a stale VIM vector after a consumed one-shot. */
    ClockP_timerTickIsr(NULL);
    assert(!depth && !irq && !xPendedTicks);
    assert(xTickCount == (TickType_t)gClockCtrl.ticks);
    assert(gClockCtrl.ticks == us / 1000);
    assert(ClockP_getTimeUsec() == us);
}

int main(void)
{
    gClockCtrl.timerBaseAddr = gClockConfig.timerBaseAddr;
    gClockCtrl.usecPerTick = 1000;
    counter = gClockCtrl.timerReloadCount = 0U - 25002;
    /* A stopped GTC must not take over the scheduler clock. */
    assert(ticklessInit() == 0);
    assert(!reload && ClockP_getTimeUsec() == 10000);
#ifdef TEST_C75
    /* The very first request can be pending when the idle hook unmasks
     * interrupts. GTC calibration hasn't started, so the timer is periodic. */
    control = 3;
    uint32_t periodic = counter;
    taskENTER_CRITICAL();
    ipcOnUnmask = true;
    ticklessWaitForInterrupt();
    taskEXIT_CRITICAL();
    assert(!ipcOnUnmask && !waits && counter == periodic && control == 3);
#endif
    us = gClockCtrl.ticks = 0;
    gtcRunning = true;
    assert(ticklessInit() == 200000000);
    assert(reload == 0U - 25000);

    setup(10, 4000, 0);
    runIdle();
    assert(waits == 1 && xTickCount == 4010 && isReady(&monitor) && !isReady(&uart));
#ifdef TEST_C75
    assert(shared.dspIdleEntries == 1 && shared.dspSuppressed == 3999);
    assert(shared.dspTimerWakes == 1 && !shared.dspOtherWakes);
#else
    ticklessReport();
    assert(strstr(logText, "Suppressed ticks: 3999\r\n"));
    assert(strstr(logText, "Timer wakeups: 1\r\n"));
    assert(strstr(logText, "Sleep residency: 100.0%\r\n-COMPLETE\r\n\r\n"));
#endif

    /* UART at sleep entry and on either side of millisecond boundaries. */
    for (unsigned offset = 0; offset < 4000000; offset += 997) {
        setup(4294967, 4000, 0);
        uartAt = us + offset;
        runIdle();
        assert(waits == 1 && us == uartAt && isReady(&uart) && !isReady(&monitor));
        assert(counter == 0U - (1000 - offset % 1000) * 25);
    }

    /* Simultaneous UART and timeout: both tasks must become runnable. */
    setup(500, 4000, 763);
    uartAt = 4500000;
    runIdle();
    assert(xTickCount == 4500 && isReady(&monitor) && isReady(&uart));

    setup(500, 4000, 763);
    lateUs = 2130;
    runIdle();
    assert(xTickCount == 4502 && isReady(&monitor));

    setup(700, 1, 345);
    runIdle();
    assert(xTickCount == 701 && waits == 1 && isReady(&monitor));

    setup(1000, 300000, 700);
    runIdle();
    assert(waits == 1 && xTickCount > 1000 && xTickCount < 301000);
    runIdle();
    assert(waits == 2 && xTickCount == 301000 && isReady(&monitor));

    setup(UINT32_MAX - 3, 10, 0);
    runIdle();
    runIdle();
    runIdle();
    assert(xTickCount == 6 && isReady(&monitor));

    setup(100, 10, 0);
    vTaskSuspendAll();
    assert(xTaskRemoveFromEventList(&rx));
    ticklessSleep(10);
    xTaskResumeAll();
    assert(!waits && xTickCount == 100 && isReady(&uart));

    setup(100, 10, 0);
    irq = 1;
    us += 1000;
    runIdle();
    assert(!waits && xTickCount == 101);

    /* With no scheduled work, IPC/SCI requests must still wake the CPU
     * immediately, including after several maximum-length timer intervals. */
    setup(1000, 800000, 0);
    xNextTaskUnblockTime = portMAX_DELAY;
    listREMOVE_ITEM(&monitor.xStateListItem);
    listINSERT_END(&xSuspendedTaskList, &monitor.xStateListItem);
    uart.uxPriority = 30;
    uartAt = us + 500000123;
    runIdle();
    runIdle();
    runIdle();
    assert(waits == 3 && us == uartAt && isReady(&uart) && !isReady(&monitor));
}
