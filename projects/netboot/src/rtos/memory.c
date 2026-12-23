/* The ROM loads only the SRAM image. DDR sections are NOLOAD: no C
 * initialization or speculative cache fills before training succeeds. */
#include <string.h>
#include <drivers/ddr.h>
#include <kernel/dpl/MpuP_armv7.h>
#include "pipeline.h"
#include "ethernet.h"
#include "update.h"

extern MpuP_Config gMpuConfig;
static DDR_Params *controller;
static uint64_t trainingUs;
bool ddrReady;

/* SysConfig enables controller clocks before the scheduler. Delay training
 * until the UART and FreeRTOS timer are both available. */
int32_t updaterTrain(DDR_Params *params)
{
    controller = params;
    return SystemP_SUCCESS;
}

/* Exercise every page, filling the region before comparing it. Only run
 * at startup, before queues, descriptors or buffers have been placed. */
bool memoryOpen(void)
{
    _Static_assert(2 * STREAM_BYTES == 8 << 20, "stream MPU size");
    if (!controller || gMpuConfig.numRegions + 4 > 16 ||
        ((uintptr_t)streamBuffer(0) & (2 * STREAM_BYTES - 1))) return false;
    uint64_t start = microseconds();
    if (DDR_init(controller) != SystemP_SUCCESS || !DDR_isInitDone()) return false;
    trainingUs = microseconds() - start;
    MpuP_RegionAttrs attr = {.isEnable=1, .isCacheable=1, .isBufferable=1,
        .tex=1, .isExecuteNever=1, .accessPerm=MpuP_AP_ALL_RW};
    MpuP_setRegion(gMpuConfig.numRegions + 1, (void *)0x90000000U, MpuP_RegionSize_32M, &attr);
    attr.isCacheable = attr.isBufferable = 0;
    MpuP_setRegion(gMpuConfig.numRegions + 2, (void *)0x91fc0000U, MpuP_RegionSize_256K, &attr);
    MpuP_setRegion(gMpuConfig.numRegions + 3, streamBuffer(0), MpuP_RegionSize_8M, &attr);
    for (unsigned pass = 0; pass < 2; ++pass) {
        uint32_t mask = pass ? 0x55555555U : 0xaaaaaaaaU;
        for (uintptr_t p = 0x90000000U; p < 0x92000000U; p += 4096) {
            *(volatile uint32_t *)p = p ^ mask;
            if (p < 0x91fc0000U) sram_sync((void *)p, 128);
        }
        for (uintptr_t p = 0x90000000U; p < 0x92000000U; p += 4096)
            if (*(volatile uint32_t *)p != (p ^ mask)) return false;
    }
    ddrReady = true;
    report_log('I', "LPDDR4: 32 MiB page test passed, training %u.%03u ms",
               (unsigned)(trainingUs / 1000), (unsigned)(trainingUs % 1000));
    return true;
}

void memoryReport(void)
{
    if (!ddrReady) {
        report_log('W', "LPDDR4 unavailable; SRAM recovery mode");
        return;
    }
    report_log('I', "LPDDR4: 32 MiB at 0x90000000-0x91ffffff");
    report_log('I', "RX buffer: %u MiB, %u descriptors", POOL_BYTES >> 20, RX_COUNT);
    report_log('I', "SD verification: two uncached %u MiB buffers, up to %u KiB per read",
               STREAM_BYTES >> 20, STREAM_CHUNK >> 10);
    report_log('I', "Window limit: %u, SD write target: %u KiB", inflight, writeKiB);
}

void memoryBench(void)
{
    /* The manager runs this benchmark only while the cached RX ring is idle. */
    enum { N = READBACK_BYTES };
    uint8_t *a = readbackBuffer(0), *b = readbackBuffer(1);
    uint64_t start = microseconds();
    memset(a, 0x5a, N);
    sram_sync(a, N);
    uint64_t written = microseconds();
    memcpy(b, a, N);
    sram_sync(b, N);
    uint64_t copied = microseconds();
    unsigned errors = 0;
    for (unsigned i = 0; i < N; ++i) errors += b[i] != 0x5a;
    uint64_t read = microseconds();
    report_begin("DDR (4 MiB, writeback included)");
    report_rate("Fill", N, written - start);
    report_rate("Copy", N, copied - written);
    report_rate("Read + compare", N, read - copied);
    if (errors) report_log('E', "DDR mismatch");
    report_end();
    if (errors) ddrReady = false;
}
