#pragma once

#include <stddef.h>
#include "gfx.h"
#include "profile.h"
#include "camera.h"
#include "display.h"
#include "bcdma.h"
#include "cpu_load.h"
#include "submission.h"

enum Scene { PLOTS, IMAGES, PREVIEW, DASHBOARD, RAW_VIEW, RGB_BARS };

/* SBL clears the mailbox before releasing MCU. Both cores map
 * this 64 KiB range as normal non-cacheable memory. */
enum { DMA_SIZES = 7, PLATFORM_ABI = 0x48440006 };
static const uint32_t transferSizes[DMA_SIZES] = {64,256,1024,4096,65536,1048576,8294400};
typedef struct {
    volatile uint32_t policy, request, done, sequence;
    BcdmaProfile profile;
    DmaStats stats;
    uint32_t reused, pending, threshold, cpuUs[DMA_SIZES], dmaUs[DMA_SIZES], verified;
} TransferChannel;

typedef struct {
    FrameStore frames;
    volatile uint32_t scene, reportRequest, abi;
    volatile uint32_t services, state;
    GraphicsChannel graphics;
    DisplayChannel display;
    /* WKUP owns request, MCU publishes the completed report with done. */
    volatile uint32_t initRequest, initDone;
    ProfileChannel measures;
    volatile uint32_t reportReady;
    char report[1280];
    CameraReport camera;
    CpuFeed cpu[CPU_CORES];
    TransferChannel transfers;
    volatile uint32_t directScale;
} Mailbox;

_Static_assert(sizeof(Mailbox) <= 65536, "IPC MPU region overflow");
#define MAILBOX ((Mailbox *)0xb0000000U)
static inline void barrier(void) { sharedFence(); }

/* The next 64 KiB is cacheable DDR on both R5Fs. Keep each payload on
 * separate cache lines, with all ownership counters in MAILBOX.
 * WKUP is the sole writer. MCU only reads between submitted and consumed. */
_Static_assert(sizeof(CachedSlot)*BATCH_SLOTS <= 65536, "cached batch area overflow");
static inline Batch *payloadSlot(unsigned slot)
{
    CachedSlot *cached = (CachedSlot *)0xb0010000U;
    return &cached[slot].data;
}
