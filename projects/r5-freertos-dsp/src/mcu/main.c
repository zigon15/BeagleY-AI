#include "mailbox.h"
#include "application.h"
#include "gtc_time.h"
#include "dsp_notify.h"
#include "boot_profile.h"
#include "hardware.h"
#include "console.h"
#include "rtosprint.h"
#include "task_Monitor.h"
#include "task_Uart.h"
#include "tickless.h"
#include "FreeRTOS.h"
#include "task.h"
#include <kernel/dpl/ClockP.h>

static bool listening, ready;

static bool checkVectorSum(uint64_t *requestUs, uint64_t *receivedUs)
{
    notified = false;
    for (uint32_t i = 0; i < VECTOR_LENGTH; ++i)
        MAILBOX->vector[i] = i + 1;

    __asm__ volatile ("dmb sy" ::: "memory");
    *requestUs = ClockP_getTimeUsec();
    wkup.request = gtcCount();
    MAILBOX->state = REQUEST;
    __asm__ volatile ("dsb sy" ::: "memory");
    bool sent = IpcNotify_sendMsg(CSL_CORE_ID_C75SS0_0, VECTOR_CLIENT, REQUEST, 0) == SystemP_SUCCESS;
    bool useIrq = listening && sent;
    TickType_t start = xTaskGetTickCount();
    while (MAILBOX->state != COMPLETE && xTaskGetTickCount() - start < pdMS_TO_TICKS(5000)) {
        /* A failed doorbell must not strand a valid result in DDR. */
        if (useIrq) {
            if (SemaphoreP_pend(&doorbell, pdMS_TO_TICKS(10)) != SystemP_SUCCESS)
                useIrq = false;
        } else {
            vTaskDelay(1);
        }
    }
    if (MAILBOX->state != COMPLETE) {
        rtosPrintf("@ERROR FAIL: no DSP reply in 5 seconds\r\n");
        return false;
    }
    __asm__ volatile ("dmb sy" ::: "memory");
    uint32_t sum = MAILBOX->sum;
    __asm__ volatile ("dmb sy" ::: "memory");
    wkup.result = gtcCount();
    wkup.notify = notified;
    *receivedUs = ClockP_getTimeUsec();
    wkup.blockedUs = consoleBlockedUs();
    rtosPrintf("%s: WKUP R5F + C75SS0 DDR vector sum = %u (expected 136)\r\n",
               sum == 136 ? "@INFO PASS" : "@ERROR FAIL", (unsigned)sum);
    return sum == 136;
}

void repeatVectorSum(void)
{
    if (!ready)
        return;
    uint64_t start, end;
    if (checkVectorSum(&start, &end))
        rtosPrintf("@INFO C75 round trip: %u us, request: %s, reply: %s\r\n",
                   (unsigned)(end - start), MAILBOX->dspNotify ? "IRQ" : "DDR",
                   wkup.notify ? "IRQ" : "DDR");
}

void applicationMain(void)
{
    wkup.entry = gtcCount();
    uint64_t entryUs = ClockP_getTimeUsec();
    if (task_Uart_Start() != 0)
        rtosPrintf("@ERROR Could not start UART input task\r\n");
    wkup.uartTask = gtcCount();
    if (task_Monitor_Start() != 0)
        rtosPrintf("@ERROR Could not start monitor task\r\n");
    wkup.monitorTask = gtcCount();
    listening = vectorListen();
    uint64_t requestUs = 0, receivedUs = 0;
    bool valid = checkVectorSum(&requestUs, &receivedUs);

    /* The tick stays armed until validation, including on the timeout path.
     * Neither calibration nor printing the report delays the first result. */
    uint64_t startUs = ClockP_getTimeUsec();
    uint32_t hz = ticklessInit();
    wkup.calibrationUs = ClockP_getTimeUsec() - startUs;
    if (valid)
        reportBootTiming(hz, receivedUs - entryUs, receivedUs - requestUs);
    reportHardware(hz);
    ready = true;
}
