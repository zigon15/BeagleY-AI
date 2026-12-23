#pragma once

#include <stdbool.h>
#include <stdint.h>

/* GTC ticks on both R5Fs. Subtract low words modulo 2^32 for short
 * intervals, accumulate in 64 bits and convert only when reporting. */
enum Stage {
    SIGNAL, RGB_CONVERT, RGB_BINS, PLOT, SUBMIT, RING_WAIT, QUEUE_WAIT, RESTORE, STROKES, GLYPHS, RECTANGLES,
    IMAGE_COPY, IMAGE_SCALE, DMA_WAIT, CLEAN, RENDER_TIME, BUFFER_WAIT, READY_WAIT, TOTAL_TIME, STAGE_COUNT
};
enum { PROFILE_FRAMES = 120, WARMUP_FRAMES = 6 };
enum Measurement { LIVE_PROFILE, COUNTERS, BENCHMARK };

enum Counter {
    DIRTY_SPANS, BLACK_SPANS, SOLID_SPANS, MIXED_SPANS, RESTORE_RUNS,
    BG_READ, FB_WRITE, PATHS, SEGMENTS, HORIZONTAL, VERTICALS, DIAGONAL,
    OPAQUE, BLENDED, CLIPPED, COUNTER_COUNT
};
typedef struct { uint32_t value[COUNTER_COUNT]; } RenderStats;

typedef struct {
    uint32_t ticket, start, ready;
    uint32_t imageGeneration, imageId, captureTime, indexed;
    bool diagnostics, paired;
    uint32_t ticks[STAGE_COUNT];
} FrameSample;

typedef struct {
    uint32_t ticket, count, shown, dropped, rgbCount;
    uint32_t firstShown, lastShown, vsyncs, repeats, underflows;
    uint64_t totals[COUNTER_COUNT];
    uint32_t ticks[STAGE_COUNT][PROFILE_FRAMES];
} Profile;

typedef struct {
    uint32_t min, average, p95, p99, max;
} TimeRange;

/* Called with the display IRQ masked. Record before a subsequent mailbox
 * replacement can discard the frame. Reuse rows without clearing 6.7 KiB. */
static inline bool profileRender(Profile *p, const FrameSample *s, const RenderStats *stats)
{
    if (!s->ticket)
        return false;
    if (p->ticket != s->ticket) {
        p->ticket = s->ticket;
        p->count = p->shown = p->dropped = p->rgbCount = 0;
        p->firstShown = p->lastShown = 0;
        for (unsigned i = 0; i < COUNTER_COUNT; ++i) p->totals[i] = 0;
    }
    if (p->count == PROFILE_FRAMES)
        return false;
    /* A second refresh of the same camera frame has no RGB work. Keep
     * per-capture percentiles separate from per-render measurements. */
    for (unsigned i = 0; i < READY_WAIT; ++i) {
        unsigned index = i == RGB_CONVERT || i == RGB_BINS ? p->rgbCount : p->count;
        p->ticks[i][index] = s->ticks[i];
    }
    if (s->ticks[RGB_CONVERT] || s->ticks[RGB_BINS]) ++p->rgbCount;
    if (stats)
        for (unsigned i = 0; i < COUNTER_COUNT; ++i)
            p->totals[i] += stats->value[i];
    ++p->count;
    return true;
}

/* The final two latencies exist only for frames that reached the screen. */
static inline bool profileResolve(Profile *p, const FrameSample *s, uint32_t now, bool shown)
{
    if (!s->ticket || s->ticket != p->ticket || p->shown+p->dropped >= p->count)
        return false;
    if (shown) {
        if (!p->shown) p->firstShown = now;
        p->lastShown = now;
        p->ticks[READY_WAIT][p->shown] = now-s->ready;
        p->ticks[TOTAL_TIME][p->shown++] = now-s->start;
    } else {
        ++p->dropped;
    }
    return p->shown+p->dropped == PROFILE_FRAMES;
}

static inline unsigned profileFps10(const Profile *p, uint32_t hz)
{
    uint32_t elapsed = p->lastShown-p->firstShown;
    return p->shown > 1 && elapsed ? ((p->shown-1)*10ULL*hz + elapsed/2)/elapsed : 0;
}

/* Nearest-rank percentiles, computed on WKUP after measurement. */
static inline TimeRange profileRange(const Profile *p, enum Stage stage)
{
    unsigned count = stage < READY_WAIT ? p->count : p->shown;
    if (stage == RGB_CONVERT || stage == RGB_BINS) count = p->rgbCount;
    if (!count) return (TimeRange){0};
    uint32_t sorted[PROFILE_FRAMES];
    uint64_t sum = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t v = p->ticks[stage][i];
        sum += v;
        unsigned j = i;
        while (j && sorted[j-1] > v) {
            sorted[j] = sorted[j-1];
            --j;
        }
        sorted[j] = v;
    }
    return (TimeRange){sorted[0],sum/count,sorted[(95*count-1)/100],
                       sorted[(99*count-1)/100],sorted[count-1]};
}
