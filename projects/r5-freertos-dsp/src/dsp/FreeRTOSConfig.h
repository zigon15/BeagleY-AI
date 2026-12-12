#pragma once

#include <kernel/freertos/config/j722s/c75x/FreeRTOSConfig.h>
#include <kernel/dpl/ClockP.h>
#include "tickless.h"

#undef configUSE_TICKLESS_IDLE
#define configUSE_TICKLESS_IDLE 1
/* Application, idle and timer tasks are statically allocated. */
#undef configTOTAL_HEAP_SIZE
#define configTOTAL_HEAP_SIZE (32 * 1024)
#define configINCLUDE_FREERTOS_TASK_C_ADDITIONS_H 1
#define portSUPPRESS_TICKS_AND_SLEEP(ticks) ticklessSleep(ticks)
void dspWaitForInterrupt(void);
#define portWAIT_FOR_INTERRUPT() dspWaitForInterrupt()

/* Keep the C75 port's 32-bit TCB field, but count time through IDLE as well. */
#define portALT_GET_RUN_TIME_COUNTER_VALUE(value) ((value) = (uint32_t)ClockP_getTimeUsec())
