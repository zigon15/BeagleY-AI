#pragma once
#include "display.h"
#include "coherence.h"

/* The ISR is the sole writer. Publish all simultaneous faults together;
 * a double underrun still counts as one interrupt in the aggregate. */
static inline void scanoutFault(DisplayChannel *s, bool video, bool graphics, bool sync)
{
    if (!video && !graphics && !sync) return;
    ++s->faultSequence;
    sharedFence();
    if (video) ++s->starvation[0];
    if (graphics) ++s->starvation[1];
    if (video || graphics) ++s->underflows;
    if (sync) ++s->syncLost;
    s->lastFault = s->vsyncs;
    sharedFence();
    ++s->faultSequence;
}

/* DSS1 supplies FIFO depth in hardware units. Request another burst while
 * three quarters remain, raise MFLAG at the same point and keep it raised
 * until the FIFO has recovered to seven eighths. BUFPRELOAD selects the
 * high threshold for the start of every frame. */
typedef struct {
    uint32_t refill, priority;
} ScanoutThresholds;

static inline ScanoutThresholds scanoutThresholds(unsigned depth)
{
    unsigned low = 3*depth/4;
    return (ScanoutThresholds){((depth-1)<<16) | low, ((7*depth/8)<<16) | low};
}

/* Count A -> B -> A separately from an intentional change that persists.
 * Only compare regions expected to be static over the sampled interval. */
static inline void scanoutSample(DisplaySignature *s, uint32_t *prior, uint32_t value)
{
    if (value != s->value) {
        ++s->changes;
        if (value == *prior) ++s->transients;
    }
    *prior = s->value;
    s->value = value;
}
