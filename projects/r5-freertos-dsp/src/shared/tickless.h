#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Returns the verified GTC frequency in Hz, or zero if unavailable. */
uint32_t ticklessInit(void);
bool ticklessWaitForInterrupt(void);
void ticklessSleep(uint32_t expectedTicks);
#if defined(BUILD_C75X)
bool ticklessTimerInterrupt(void);
void ticklessIpcInterrupt(void);
#else
void ticklessReport(void);
#endif
