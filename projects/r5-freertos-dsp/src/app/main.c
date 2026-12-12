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

typedef struct {
    uint64_t startUs, endUs;
    uint32_t sum;
    bool received;
} VectorResult;

static uint64_t entryUs;
static VectorResult first;

static void checkVectorSum(VectorResult *result)
{
    notified = false;
    for (uint32_t i = 0; i < VECTOR_LENGTH; ++i)
        MAILBOX->vector[i] = i + 1;

    __asm__ volatile ("dmb sy" ::: "memory");
    result->startUs = ClockP_getTimeUsec();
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
    if (MAILBOX->state != COMPLETE)
        return;
    __asm__ volatile ("dmb sy" ::: "memory");
    result->sum = MAILBOX->sum;
    __asm__ volatile ("dmb sy" ::: "memory");
    wkup.result = gtcCount();
    wkup.notify = notified;
    result->endUs = ClockP_getTimeUsec();
    result->received = true;
    wkup.blockedUs = consoleBlockedUs();
}

static bool reportSum(const VectorResult *result)
{
    if (!result->received) {
        rtosPrintf("@ERROR FAIL: no DSP reply in 5 seconds\r\n");
        return false;
    }
    uint32_t sum = result->sum;
    rtosPrintf("%s: WKUP R5F + C75SS0 DDR vector sum = %u (expected 136)\r\n",
               sum == 136 ? "@INFO PASS" : "@ERROR FAIL", (unsigned)sum);
    return sum == 136;
}

void repeatVectorSum(void)
{
    if (!ready)
        return;
    VectorResult repeat = {0};
    checkVectorSum(&repeat);
    if (reportSum(&repeat))
        rtosPrintf("@INFO C75 round trip: %u us, request: %s, reply: %s\r\n",
                   (unsigned)(repeat.endUs - repeat.startUs), MAILBOX->dspNotify ? "IRQ" : "DDR",
                   wkup.notify ? "IRQ" : "DDR");
}

void firstVectorSum(void *startup)
{
    wkup.entry = gtcCount();
    entryUs = ClockP_getTimeUsec();
    listening = vectorListen();
    /* The SCI startup task runs while this task waits. If a notification
     * was lost at registration, the DDR mailbox is still authoritative. */
    if (listening && !MAILBOX->dspReady)
        SemaphoreP_pend(&doorbell, pdMS_TO_TICKS(10));
    checkVectorSum(&first);
    xTaskNotifyGive((TaskHandle_t)startup);
    vTaskDelete(NULL);
}

void applicationMain(void)
{
    /* The UART belongs to the device manager task; join both startup
     * paths before reporting the captured result or accepting commands. */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    bool valid = reportSum(&first);
    if (task_Uart_Start() != 0)
        rtosPrintf("@ERROR Could not start UART input task\r\n");
    wkup.uartTask = gtcCount();
    if (task_Monitor_Start() != 0)
        rtosPrintf("@ERROR Could not start monitor task\r\n");
    wkup.monitorTask = gtcCount();

    /* The tick stays armed until validation, including on the timeout path.
     * Neither calibration nor printing the report delays the first result. */
    uint64_t startUs = ClockP_getTimeUsec();
    uint32_t hz = ticklessInit();
    wkup.calibrationUs = ClockP_getTimeUsec() - startUs;
    if (valid)
        reportBootTiming(hz, first.endUs - entryUs, first.endUs - first.startUs);
    reportHardware(hz);
    ready = true;
}
