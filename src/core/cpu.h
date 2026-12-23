#pragma once

#include "cpu_load.h"

typedef struct {
    uint32_t sequence, timeUs[CPU_POINTS];
    unsigned count;
    float seconds[CPU_POINTS], percent[CPU_TRACES][CPU_POINTS], limit;
} CpuHistory;

/* Ignore old mailbox contents on dashboard entry. */
void cpuStart(CpuHistory *history, const CpuFeed *feed);
bool cpuUpdate(CpuHistory *history, const CpuFeed *feed);
