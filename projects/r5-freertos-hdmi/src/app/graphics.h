#pragma once

#include "gfx.h"
#include <stddef.h>

/* Allocate once in application memory. The sink copies each populated batch
 * before returning. Only the last batch requests a framebuffer swap. */
typedef bool (*BatchSink)(void *context, const Batch *batch);
typedef struct {
    Batch batch;
    BatchSink submit;
    void *context;
} Graphics;

void gfxBegin(Graphics *g, BatchSink submit, void *context);
bool gfxClear(Graphics *g, Canvas canvas, uint32_t rgb);
bool gfxLine(Graphics *g, Canvas canvas, Point a, Point b, uint32_t rgb, unsigned width);
bool gfxPolyline(Graphics *g, Canvas canvas, const Point *points, size_t count,
                 uint32_t rgb, unsigned width);
bool gfxText(Graphics *g, Canvas canvas, Point at, const char *text,
             unsigned font, unsigned align, uint32_t rgb);
/* Save the current contents of a screen rectangle as its static background. */
bool gfxCache(Graphics *g, Canvas canvas);
bool gfxBlit(Graphics *g, Canvas destination, Canvas source);
bool gfxPresent(Graphics *g);
