#pragma once
#include "display.h"
#include "coherence.h"
#ifdef BUILD_WKUP_R5
#include <kernel/nortos/dpl/common/printf.h>
#else
#include <stdio.h>
#endif

/* One zero-initialized reader per console. The display owns the original
 * counters, including across retries. Never clear them when reporting. */
typedef struct {
    uint32_t video, graphics, sync, lastMs;
    bool reported;
} DisplayWarnings;

enum { DISPLAY_WARNING_BYTES = 144, DISPLAY_WARNING_INTERVAL_MS = 1000 };

/* Call from a task, outside timed work. Report the first fault immediately
 * and accumulate subsequent events until the next reporting interval. */
static inline bool displayWarning(DisplayWarnings *reader, const DisplayChannel *channel,
                                  uint32_t nowMs, char text[DISPLAY_WARNING_BYTES])
{
    if (reader->reported && nowMs-reader->lastMs < DISPLAY_WARNING_INTERVAL_MS) return false;
    uint32_t sequence = channel->faultSequence;
    if (sequence & 1U) return false;
    sharedFence();
    uint32_t video = channel->starvation[0], graphics = channel->starvation[1];
    uint32_t sync = channel->syncLost, vsync = channel->lastFault;
    sharedFence();
    if (sequence != channel->faultSequence) return false;
    if (video == reader->video && graphics == reader->graphics && sync == reader->sync) return false;
    int n = snprintf(text,DISPLAY_WARNING_BYTES,
        "@WARN DSS1 scanout: VID underruns +%u, VIDL1 underruns +%u, sync losses +%u, last VSync %u\r\n",
        video-reader->video,graphics-reader->graphics,sync-reader->sync,vsync);
    if (n <= 0 || n >= DISPLAY_WARNING_BYTES) return false;
    *reader = (DisplayWarnings){video,graphics,sync,nowMs,true};
    return true;
}
