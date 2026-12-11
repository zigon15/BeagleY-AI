#include "mailbox.h"
#include <c7x.h>
#include "FreeRTOS.h"
#include "task.h"

void hello_world_main(void *args)
{
    (void)args;
    while (MAILBOX->state != REQUEST)
        vTaskDelay(1);

    __memory_fence(__MFENCE_ALL_COLORS);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < VECTOR_LENGTH; ++i)
        sum += MAILBOX->vector[i];
    MAILBOX->sum = sum;
    __memory_fence(__MFENCE_ALL_COLORS);
    MAILBOX->state = COMPLETE;
}
