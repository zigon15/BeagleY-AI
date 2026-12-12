#pragma once

#include <kernel/dpl/DebugP.h>

/* TI's FreeRTOS DebugP holds its UART log mutex for the entire call. */
#define rtosPrintf(...) DebugP_log(__VA_ARGS__)
