#pragma once
#include <kernel/freertos/config/j722s/r5f/FreeRTOSConfig.h>
#include <kernel/dpl/ClockP.h>

#undef configMINIMAL_STACK_SIZE
#define configMINIMAL_STACK_SIZE 256
#undef configSUPPORT_DYNAMIC_ALLOCATION
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#undef configUSE_STATS_FORMATTING_FUNCTIONS
#define configUSE_STATS_FORMATTING_FUNCTIONS 0
#undef configTIMER_QUEUE_LENGTH
#define configTIMER_QUEUE_LENGTH 4
#undef portGET_RUN_TIME_COUNTER_VALUE
#define configRUN_TIME_COUNTER_TYPE uint64_t
#define portGET_RUN_TIME_COUNTER_VALUE() ClockP_getTimeUsec()
#define INCLUDE_xTaskGetCurrentTaskHandle 1

#ifdef NETBOOT_RX_LAB
#include "trace-hooks.h"
#endif
