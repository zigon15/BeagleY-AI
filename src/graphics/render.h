#pragma once
#include "gfx.h"
#include "profile.h"
#include "transfer.h"

#ifndef MAP_EDGE
#define MAP_EDGE 128
#endif

typedef uint32_t Surface[WIDTH * HEIGHT];

/* One dirty bit and one cached RGB classification per 64-byte span. */
enum { SPAN_PIXELS = 16, SPANS = WIDTH * HEIGHT / SPAN_PIXELS, DIRTY_WORDS = SPANS / 32 };
_Static_assert(WIDTH % SPAN_PIXELS == 0 && SPANS % 32 == 0, "whole rows and bitmap words");
#define MIXED_SPAN UINT32_C(0x80000000)
typedef struct {
    uint32_t *pixels;
    uint32_t dirty[DIRTY_WORDS];
    bool initialized;
    /* The three scanout surfaces can hold three different generations.
     * Only rows above the first subsequent draw are safe to reuse. */
    unsigned intactRows, mapTop;
    uint32_t mask[MAP_EDGE][MAP_EDGE];
    FrameHandle panel;
    bool overlayOnly;
} Target;

typedef struct {
    Target buffers[SCANOUT_BUFFERS];
    uint32_t *background, *offscreen;
    unsigned back;
    bool open;
    bool copyFailed;
    /* Prefer the display plane for eligible fullscreen RGB images when
     * bind is available. Paired NV12 captures use bindCapture independently. */
    bool directScale;
    DmaQueue *dma;
    bool (*bind)(unsigned slot, FrameHandle image);
    bool (*bindCapture)(unsigned slot, FrameHandle source);
    bool imageOnly;
    Canvas pending;
    uint32_t imageCopies, reused;
    FrameStore *frames;
    Canvas video;
    FrameSample sample;
    uint32_t (*timer)(void);  /* enabled only for a profiling window */
    RenderStats stats;
    uint32_t color[SPANS];
} Renderer;

void renderInit(Renderer *r, Surface front, Surface back, Surface third,
                Surface background, Surface offscreen);
/* The caller acquires back once before BEGIN_FRAME and queues it only after
 * END_FRAME and the cache clean. Intermediate batches keep the same target. */
bool renderBatch(Renderer *r, const Batch *batch);
