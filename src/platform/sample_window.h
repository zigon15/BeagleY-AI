#pragma once
#include "sample.h"
#include "gtc_time.h"

/* One producer, either the frame callback or the VSync ISR. Use the same
 * timestamp domain for both endpoints, including across GTC wraparound. */
static inline void sampleWindow(uint32_t timestamp, uint32_t hz)
{
    static uint32_t first, start, measuring;
    uint32_t count = ++MAILBOX->count;
    uint32_t request = MAILBOX->request;
    if (request == MAILBOX->done) return;
    if (measuring != request) {
        measuring = request;
        first = count;
        start = timestamp;
    } else if (count-first == 120) {
        MAILBOX->benchUs = gtcToUsec(timestamp-start,hz);
        MAILBOX->matches = count-first;
        barrier();
        MAILBOX->done = request;
    }
}
