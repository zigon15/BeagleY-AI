#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Single task owns a queue. Drivers only signal from interrupts. Memory and
 * descriptor loans last until the fence completes, including across timeouts. */
enum { DMA_DEPTH = 4 };
typedef enum { TRANSFER_AUTO, TRANSFER_CPU, TRANSFER_DMA } TransferPolicy;
typedef enum { DMA_DONE, DMA_PENDING, DMA_BUSY, DMA_INVALID, DMA_FAULT } DmaResult;
typedef struct {
    void *dst;
    const void *src;
    size_t dstBytes, srcBytes;
    uint32_t width, rows, dstStride, srcStride; /* widths and strides in bytes */
    bool fill;
    uint32_t color;
    bool deviceSource; /* immutable, CPU cache may be stale */
} DmaTransfer;
typedef struct { uint32_t generation, slot; } DmaFence;
typedef struct {
    /* false means no hardware ownership was transferred. FIFO completion. */
    bool (*start)(void *context, unsigned slot, const DmaTransfer *transfer);
    DmaResult (*finish)(void *context, unsigned slot, uint32_t timeoutUs);
    void *context;
    /* Optional address policy applies before CPU fallback as well. */
    bool (*allowed)(void *context, const DmaTransfer *transfer);
} DmaBackend;
typedef struct {
    uint32_t submitted, completed, cpu, rejected, busy, faults;
    uint64_t bytes, cpuBytes;
} DmaStats;
typedef struct {
    DmaBackend backend;
    DmaStats stats;
    DmaTransfer jobs[DMA_DEPTH];
    uint32_t generations[DMA_DEPTH], next, head, count, threshold;
    TransferPolicy policy;
    bool failed;
    /* Optional invalidation for device-produced immutable sources. */
    void (*cpuRead)(const void *data, size_t bytes);
} DmaQueue;

bool dmaValid(const DmaTransfer *t);
DmaResult dmaSubmit(DmaQueue *q, const DmaTransfer *t, DmaFence *fence);
/* timeoutUs == 0 polls once. A positive timeout applies per FIFO entry. */
DmaResult dmaWait(DmaQueue *q, DmaFence fence, uint32_t timeoutUs);
DmaResult dmaDrain(DmaQueue *q, uint32_t timeoutUs);

/* Select the smallest size in a contiguous run of verified wins, with
 * margin for measurement noise. No win keeps automatic transfers on CPU. */
static inline uint32_t dmaThreshold(const uint32_t *sizes, const uint32_t *cpu,
                                    const uint32_t *dma, unsigned n)
{
    uint32_t threshold = UINT32_MAX;
    while (n) {
        --n;
        if (!cpu[n] || !dma[n] || dma[n] == UINT32_MAX ||
            (uint64_t)dma[n]*10 >= (uint64_t)cpu[n]*9) break;
        threshold = sizes[n];
    }
    return threshold;
}
