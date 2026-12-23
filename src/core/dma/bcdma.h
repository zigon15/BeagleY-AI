#pragma once
#include "transfer.h"
#include "region.h"

typedef struct {
    uint32_t prepareTicks, submitTicks, waitTicks, irqCount, cacheTicks;
    uint32_t channel, available;
} BcdmaProfile;
/* One MCU block-copy channel, opened once. Regions must outlive the driver. */
bool bcdmaOpen(DmaBackend *backend, const MemoryRegion *regions, unsigned count,
               BcdmaProfile *profile);
