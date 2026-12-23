#pragma once
#include "region.h"
/* Keep these regions consistent with the MPU definitions and RPRC checks. */
enum { SURFACE_BYTES = 0x800000, BENCH_BYTES = 0x800000 };
#define FRONT_BASE 0xb1000000U
#define BACK_BASE 0xb1800000U
#define BACKGROUND_BASE 0xb2000000U
#define OFFSCREEN_BASE 0xb2800000U
#define THIRD_BASE 0xb3000000U
/* Leave four slots each for stills, RAW and results. Eight NV12 slots
 * cover concurrent capture, inference, queued and scanned-out snapshots. */
#define FRAME_BASES {0xb4000000U,0xb5000000U,0xb6000000U,0xb8000000U}
#define FRAME_CAPACITIES {0x400000,0x400000,0x400000,0x400000}
#define BENCH_SOURCE 0xc1000000U
#define BENCH_DEST 0xc1800000U

static inline bool platformMemoryValid(void)
{
    const MemoryRegion regions[] = {
        {0xb0000000,65536,128,0}, {0xb0010000,65536,128,MEMORY_CACHED},
        {FRONT_BASE,SURFACE_BYTES,128,3}, {BACK_BASE,SURFACE_BYTES,128,3},
        {THIRD_BASE,SURFACE_BYTES,128,3}, {BACKGROUND_BASE,SURFACE_BYTES,128,3},
        {OFFSCREEN_BASE,SURFACE_BYTES,128,3},
        {0xb4000000,0x1000000,128,3}, {0xb5000000,0x1000000,128,3},
        {0xb6000000,0x2000000,128,3}, {0xb8000000,0x1000000,128,3},
        {BENCH_SOURCE,BENCH_BYTES,128,3}, {BENCH_DEST,BENCH_BYTES,128,3},
        {0xc2000000,0x1000000,128,3},
    };
    return regionsValid(regions,sizeof(regions)/sizeof(*regions));
}
