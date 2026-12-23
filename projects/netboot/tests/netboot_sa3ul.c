/* Model only the PKTDMA endpoint. Consume source data at completion to
 * detect accidental reuse of an in-flight buffer by MMC1. */
#include <assert.h>
#include <mbedtls/sha256.h>
#include "packet.h"
#include "update.h"
#ifdef NETBOOT_RTOS
#include "pipeline.h"
#endif

DmaRegion dma __attribute__((aligned(128)));
unsigned simulation, overlappedReads;
static bool outstanding;
static unsigned cursor;
static mbedtls_sha256_context hash;

bool dmaOpen(void)
{
    hw.ready = simulation != 0;
    cursor = 0;
    return hw.ready;
}

void stopAccelerator(void) { hw.ready = false; }
void syncContext(Context *sc, bool before) { assert(false); }
bool dmaIdle(void) { return !outstanding; }

void check_sd_buffer(const void *data, bool writing)
{
#ifdef NETBOOT_RTOS
    assert(data != hashOutput());
    if (!writing && outstanding) {
        assert(data != hw.source && data != hw.destination);
        ++overlappedReads;
    }
#else
    if (!outstanding)
        return;
    assert(!writing && data != hw.source && data != hw.destination);
    ++overlappedReads;
#endif
}

void dmaSubmit(unsigned index, uint32_t bytes)
{
    assert(!outstanding && index == cursor);
    assert(dma.tx.length == bytes && dma.tx.flow == RX_FLOW);
    assert(dma.tx.address == (uintptr_t)hw.source && dma.rx.address == (uintptr_t)hw.destination);
#ifdef NETBOOT_RTOS
    if (!trace.single) {
        assert(stream_dma(hw.source, bytes) && bytes <= STREAM_CHUNK);
        assert(!pipeline_dma(hw.source, bytes));
        assert(trace.final || bytes % SECTOR == 0);
        assert(hw.source == hw.destination && trace.mode == STREAM_TI);
        assert((dma.tx.control & 0xffff0000U) == (trace.final ? 0x49030000U : 0xc9080000U));
        if (bytes > UINT16_MAX) {
            uint64_t bits = (uint64_t)trace.initial.word[17] << 32 | trace.initial.word[16];
            assert(dma.tx.ps[2] == 0x90000 && ((uint64_t)dma.tx.ps[3] << 32 | dma.tx.ps[4]) == bits);
        }
    } else if (hw.source == readbackBuffer(0) && hw.destination == readbackBuffer(1)) {
        assert(bytes >= 8192 && bytes <= SA3UL_PACKET_MAX && trace.single);
        for (unsigned pos = 0; pos < bytes; pos += MAX_WRITE) {
            unsigned n = bytes - pos > MAX_WRITE ? MAX_WRITE : bytes - pos;
            assert(pipeline_dma(hw.source + pos, (n + SECTOR - 1) / SECTOR * SECTOR));
        }
        assert((dma.tx.info & 0x3fffffU) == bytes && psWords(&dma.tx) == (bytes > UINT16_MAX ? 5 : 3));
        if (bytes > UINT16_MAX) {
            assert(dma.tx.ps[1] == 0x1410ffff && dma.tx.ps[2] == 0x90000);
            assert(!dma.tx.ps[3] && dma.tx.ps[4] == bytes * 8);
        }
    } else if (pipeline_dma(hw.source, bytes)) {
        assert(!pipeline_dma(hw.destination, bytes));
        assert(bytes <= CAPACITY / 2);
    } else {
        assert((hw.source == transfer_buffer(0) && hw.destination == transfer_buffer(1) && bytes == 8192) ||
               (hw.source == transfer_buffer(1) && hw.destination == transfer_buffer(0) && bytes == CAPACITY));
    }
#else
    assert(hw.source == transfer_buffer(0) || hw.source == transfer_buffer(1));
    assert(hw.destination == transfer_buffer(0) || hw.destination == transfer_buffer(1));
#endif
    assert(trace.single == (hw.source != hw.destination));
    assert(trace.initial.word[2] == 0);
    outstanding = true;
}

bool dmaCollect(unsigned index, uint32_t bytes)
{
    assert(outstanding && index == cursor);
#ifdef NETBOOT_RTOS
    bool whole = hw.source == readbackBuffer(0) && hw.destination == readbackBuffer(1);
    if (whole && simulation == 9 && bytes != CAPACITY + 513) {
        hw.stage = "DMA timeout";
        return false;
    }
#endif
    if (simulation == 5 && hw.packets == 3) {
        hw.stage = "DMA timeout";
        return false;
    }
    outstanding = false;
    cursor = (cursor + 1) % COUNT;
    dma.rx.info |= (1U << 29) | (8U << 22) | bytes;
    dma.rx.flow = RX_FLOW;
#ifdef NETBOOT_RTOS
    if (whole && simulation == 8 && bytes != CAPACITY + 513) {
        dma.rx.flow |= 0x33000000U;
        return true;
    }
#endif
    if ((simulation == 2 && !trace.single) || (simulation == 3 && !trace.single && trace.final) ||
        (simulation == 6 && hw.packets == 3)) {
        dma.rx.flow |= 0x33000000U;
        mbedtls_sha256_free(&hash);
        return true;
    }
    if (trace.first) {
        mbedtls_sha256_init(&hash);
        assert(!mbedtls_sha256_starts_ret(&hash, 0));
    }
    assert(!mbedtls_sha256_update_ret(&hash, hw.source, bytes));
    if (hw.source != hw.destination)
        memcpy(hw.destination, hw.source, bytes);
    if (trace.final) {
        uint8_t result[32];
        assert(!mbedtls_sha256_finish_ret(&hash, result));
        mbedtls_sha256_free(&hash);
        if ((simulation == 4 && !trace.single) || simulation == 7)
            result[0] ^= 1;
#ifdef NETBOOT_RTOS
        if (whole && simulation == 10 && bytes == CAPACITY + 513)
            result[0] ^= 1;
#endif
        for (unsigned i = 0; i < 32; ++i)
            dma.rx.ps[i / 4] = dma.rx.ps[i / 4] << 8 | result[i];
    }
    return true;
}
