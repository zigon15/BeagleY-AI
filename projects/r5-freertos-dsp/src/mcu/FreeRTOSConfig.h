#pragma once

#include <kernel/freertos/config/j722s/r5f/FreeRTOSConfig.h>
#include <kernel/dpl/ClockP.h>
#include "tickless.h"

#undef configUSE_TICKLESS_IDLE
#define configUSE_TICKLESS_IDLE 1
#define portSUPPRESS_TICKS_AND_SLEEP(ticks) ticklessSleep(ticks)
#define portWAIT_FOR_INTERRUPT() __asm__ volatile ("dsb sy\n\twfi\n\tisb sy" ::: "memory")
#define configINCLUDE_FREERTOS_TASK_C_ADDITIONS_H 1
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_vTaskPrioritySet 1

/* The kernel drops the current task's entire run interval at a 32-bit wrap. */
#undef portGET_RUN_TIME_COUNTER_VALUE
#define configRUN_TIME_COUNTER_TYPE uint64_t
#define portGET_RUN_TIME_COUNTER_VALUE() ClockP_getTimeUsec()
