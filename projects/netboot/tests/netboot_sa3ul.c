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
    if (pipeline_dma(hw.source, bytes)) {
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
    if (simulation == 5 && hw.packets == 3) {
        hw.stage = "DMA timeout";
        return false;
    }
    outstanding = false;
    cursor = (cursor + 1) % COUNT;
    dma.rx.info |= (1U << 29) | (8U << 22) | bytes;
    dma.rx.flow = RX_FLOW;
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
        for (unsigned i = 0; i < 32; ++i)
            dma.rx.ps[i / 4] = dma.rx.ps[i / 4] << 8 | result[i];
    }
    return true;
}
