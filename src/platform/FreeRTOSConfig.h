#pragma once
#ifdef BUILD_C75X
#include <kernel/freertos/config/j722s/c75x/FreeRTOSConfig.h>
#include <kernel/dpl/ClockP.h>
#else
#include <kernel/freertos/config/j722s/r5f/FreeRTOSConfig.h>
#include <kernel/dpl/ClockP.h>

#undef portGET_RUN_TIME_COUNTER_VALUE
#define configRUN_TIME_COUNTER_TYPE uint64_t
#define portGET_RUN_TIME_COUNTER_VALUE() ClockP_getTimeUsec()
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_xTaskGetHandle 1
#endif
