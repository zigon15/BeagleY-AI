#include "mailbox.h"
#include <kernel/dpl/DebugP.h>
#include "FreeRTOS.h"
#include "task.h"

/* Entry from the MCU+ SDK FreeRTOS startup task, after UART initialization. */
void hello_world_main(void *args)
{
    (void)args;
    for (uint32_t i = 0; i < VECTOR_LENGTH; ++i)
        MAILBOX->vector[i] = i + 1;

    __asm__ volatile ("dmb sy" ::: "memory");
    MAILBOX->state = REQUEST;
    TickType_t start = xTaskGetTickCount();
    while (MAILBOX->state != COMPLETE) {
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(5000)) {
            DebugP_log("FAIL: no DSP reply in 5 seconds\r\n");
            return;
        }
        vTaskDelay(1);
    }
    __asm__ volatile ("dmb sy" ::: "memory");
    uint32_t sum = MAILBOX->sum;
    DebugP_log("%s: MCU R5F + C75SS0 DDR vector sum = %u (expected 136)\r\n",
               sum == 136 ? "PASS" : "FAIL", (unsigned)sum);
}
