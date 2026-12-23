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
    FrameStore *frames;
    bool overlay;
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
/* The sink must retain any images it reads asynchronously before returning.
 * The caller can release its original reference immediately after drawing. */
bool gfxDrawFrame(Graphics *g, Canvas canvas, FrameStore *frames, ImageDraw draw);
bool gfxCameraView(Graphics *g, Canvas viewport);
/* Associate a specific capture with this presentation, including when its
 * result and annotations span several command batches. */
bool gfxCameraFrame(Graphics *g, Canvas viewport, FrameStore *frames, FrameHandle source);
void gfxAbort(Graphics *g);
bool gfxPresent(Graphics *g);
