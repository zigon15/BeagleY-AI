#include "mailbox.h"
#include "gtc_time.h"
#include "dsp_notify.h"
#include "tickless.h"
#include <c7x.h>
#include <kernel/dpl/MmuP_armv8.h>
#include <kernel/nortos/dpl/c75/CacheP_c75.h>
#include "FreeRTOS.h"
#include "task.h"

static volatile bool announceOnIdle;

void dspWaitForInterrupt(void)
{
    /* Signal readiness only once the worker has blocked on its doorbell.
     * Otherwise the first request can race the switch to the idle task
     * and wait for a full periodic tick before the worker runs again. */
    if (announceOnIdle) {
        announceOnIdle = false;
        MAILBOX->dspReady = 1;
        __memory_fence(__MFENCE_ALL_COLORS);
        (void)IpcNotify_sendMsg(CSL_CORE_ID_WKUP_R5FSS0_0, VECTOR_CLIENT, DSP_READY, 0);
        if (notified)
            return;
    }
    /* TI's branch-prediction workaround for the PMC handshake. */
    __BPCR = 1;
    asm(" IDLE ");
    __BPCR = 0;
}

static void sumVector(void)
{
    __memory_fence(__MFENCE_ALL_COLORS);
    MAILBOX->dspRequest = gtcCount();
    uint32_t sum = 0;
    uint64_t start = gtcCount();
    __memory_fence(__MFENCE_ALL_COLORS);
    for (uint32_t i = 0; i < VECTOR_LENGTH; ++i)
        sum += MAILBOX->vector[i];
    __memory_fence(__MFENCE_ALL_COLORS);
    MAILBOX->sumEnd = gtcCount();
    MAILBOX->sumStart = start;
    MAILBOX->sum = sum;
    MAILBOX->dspNotify = notified;
    notified = false;
    __memory_fence(__MFENCE_ALL_COLORS);
    MAILBOX->publish = gtcCount();
    __memory_fence(__MFENCE_ALL_COLORS);
    MAILBOX->state = COMPLETE;
    __memory_fence(__MFENCE_ALL_COLORS);
    (void)IpcNotify_sendMsg(CSL_CORE_ID_WKUP_R5FSS0_0, VECTOR_CLIENT, COMPLETE, 0);
}

void hello_world_main(void *args)
{
    (void)args;
    MAILBOX->dspEntry = gtcCount();
    MAILBOX->dspMmu = MmuP_isEnabled();
    MAILBOX->dspL1d = (uint32_t)CacheP_getL1DCFG();
    bool listening = vectorListen();
    announceOnIdle = listening;
    bool first = true;
    for (;;) {
        /* The initial request may precede registration. After that there is
         * no periodic polling: a mailbox interrupt wakes the blocked task. */
        while (MAILBOX->state != REQUEST) {
            if (listening)
                SemaphoreP_pend(&doorbell, first ? pdMS_TO_TICKS(100) : SystemP_WAIT_FOREVER);
            else
                vTaskDelay(pdMS_TO_TICKS(100));
        }
        sumVector();
        if (first) {
            first = false;
            announceOnIdle = false;
            MAILBOX->dspTicklessHz = ticklessInit();
            __memory_fence(__MFENCE_ALL_COLORS);
            MAILBOX->dspClockChecked = 1;
        }
    }
}
