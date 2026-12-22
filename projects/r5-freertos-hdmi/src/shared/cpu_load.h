#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { CPU_WKUP, CPU_MCU, CPU_CORES };
enum { CPU_MAIN, CPU_AUX, CPU_SYSTEM, CPU_BUSY, CPU_TRACES };
enum { CPU_PERIOD_MS = 200, CPU_SECONDS = 10, CPU_POINTS = CPU_SECONDS*1000/CPU_PERIOD_MS+1 };

/* Both ports use a 64-bit microsecond run-time clock. Subtract locally
 * before publishing so only aligned 32-bit fields cross cores. */
typedef struct {
    uint64_t total, idle, main, aux;
} CpuCounters;

typedef struct {
    uint32_t timeUs, elapsed, idle, main, aux;
} CpuSample;

typedef struct {
    volatile uint32_t sequence;
    CpuSample slot[2];
} CpuFeed;

static inline bool cpuDelta(CpuCounters prev, CpuCounters now, CpuSample *out)
{
    uint64_t elapsed = now.total-prev.total;
    if (!elapsed || elapsed > UINT32_MAX || now.idle < prev.idle ||
        now.main < prev.main || now.aux < prev.aux ||
        now.idle-prev.idle > UINT32_MAX || now.main-prev.main > UINT32_MAX ||
        now.aux-prev.aux > UINT32_MAX) return false;
    *out = (CpuSample){(uint32_t)now.total, elapsed, now.idle-prev.idle,
                       now.main-prev.main, now.aux-prev.aux};
    return true;
}

/* The reader may preempt the WKUP producer. Leave the previous slot
 * readable until the new sample is complete; never spin on a writer. */
static inline void cpuPublish(CpuFeed *feed, CpuSample value)
{
    uint32_t next = feed->sequence+1;
    feed->slot[next&1] = value;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    feed->sequence = next;
}

static inline bool cpuRead(const CpuFeed *feed, uint32_t *last, CpuSample *value)
{
    uint32_t seq = feed->sequence;
    if (seq == *last) return false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    CpuSample sample = feed->slot[seq&1];
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (seq != feed->sequence || !sample.elapsed) return false;
    *value = sample;
    *last = seq;
    return true;
}
