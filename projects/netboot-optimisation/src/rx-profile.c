#include <string.h>
#ifdef HOST_UART
#include <stdio.h>
#else
#include <kernel/nortos/dpl/common/printf.h>
#endif
#include "pipeline.h"
#include "trace-hooks.h"

volatile bool rxTracing;
ChecksumMode checksumMode;
unsigned prefetchLines;
unsigned cpswGood, softwareChecks, disagreements;
static const void *volatile owner;
static volatile uint32_t paused, stopped;
static uint64_t cycles[RX_STAGES];
static RxStage stage;
static uint32_t previous;

void rxSwitchedOut(const void *task)
{
    if (owner && owner == task) stopped = cycle_count();
}

void rxSwitchedIn(const void *task)
{
    if (owner && owner == task) paused += cycle_count() - stopped;
}

/* The cycle counter wraps every 5.37 s at 800 MHz. Subtract off-task
 * cycles modulo 2^32 at each boundary, then accumulate in 64 bits.
 * Retry if the scheduler preempted the snapshot itself. */
static uint32_t workerCycles(void)
{
    uint32_t off, now;
    do {
        off = paused;
        now = cycle_count();
    } while (off != paused);
    return now - off;
}

void rxProfileReset(bool enable)
{
    memset(cycles, 0, sizeof(cycles));
    cpswGood = softwareChecks = disagreements = 0;
    rxTracing = enable;
}

void rxBegin(const void *worker)
{
    if (!rxTracing) return;
    paused = 0;
    owner = worker;
    stage = RX_CONTROL;
    previous = workerCycles();
}

void rxMark(RxStage next)
{
    if (!owner) return;
    uint32_t now = workerCycles();
    cycles[stage] += (uint32_t)(now - previous);
    previous = now;
    stage = next;
}

void rxEnd(void)
{
    if (owner) rxMark(RX_CONTROL);
    owner = NULL;
}

uint64_t rxCycles(RxStage s) { return cycles[s]; }

void rxProfileReport(unsigned packets)
{
    static const char *const labels[] = {
        "Window and queue", "DMA ring", "Cache invalidate", "IPv4 / UDP headers",
        "UDP checksum", "Netboot header", "Window HMAC", "Payload copy"
    };
    uint64_t total = 0;
    for (unsigned i = 0; i < RX_STAGES; ++i) total += cycles[i];
    if (!total || !packets) {
        rtosPrintf("@WARN No completed RX profile\r\n");
        return;
    }
    char rows[768];
    unsigned used = 0;
    for (unsigned i = 0; i < RX_STAGES; ++i) {
        unsigned share = (cycles[i] * 1000 + total / 2) / total;
        int n = snprintf(rows + used, sizeof(rows) - used,
                         "-{I} %-19s %8u cycles/packet %3u.%u%%\r\n",
                         labels[i], (unsigned)((cycles[i] + packets/2) / packets), share/10, share%10);
        if (n < 0 || (unsigned)n >= sizeof(rows) - used) return;
        used += n;
    }
    rtosPrintf("@TASK RX CPU profile (includes ISR and instrumentation time):\r\n"
               "-{I} %u accepted packets, %u RX cycles/packet\r\n%s-COMPLETE\r\n\r\n",
               packets, (unsigned)(total / packets), rows);
}
