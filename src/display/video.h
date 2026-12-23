#pragma once
#include "geometry.h"
#include "frame.h"
#include "presentation.h"

/* A specific image is loaned to the scanout slot, independently of the
 * graphics submission. Unlike live NV12 it must match the annotations. */
typedef struct { FrameHandle slot[SCANOUT_BUFFERS]; } PlaneLoans;

static inline bool planeBind(PlaneLoans *p, FrameStore *s, unsigned slot, FrameHandle h)
{
    const FrameInfo *f = frameInfo(s,h);
    if (slot >= SCANOUT_BUFFERS || p->slot[slot].generation || !f) return false;
    bool rgb = f->format == ARGB8888 && f->width == WIDTH/2 && f->height == HEIGHT/2 &&
               f->stride == WIDTH*2;
    bool nv12 = f->format == NV12 && f->width == WIDTH && f->height == HEIGHT && f->stride == WIDTH;
    if ((!rgb && !nv12) || !frameRetain(s,h,DISPLAY_READER)) return false;
    p->slot[slot] = h;
    return true;
}

static inline void planeRelease(PlaneLoans *p, FrameStore *s, unsigned slot)
{
    if (slot >= SCANOUT_BUFFERS || !p->slot[slot].generation) return;
    frameRelease(s,p->slot[slot],DISPLAY_READER);
    p->slot[slot] = (FrameHandle){0};
}

/* DISPLAY_READER is serialized by the DSS IRQ mask. The most recent camera
 * frame may be replaced while the old and the programmed plane are both
 * still DMA sources. Neither loan belongs to the graphics FIFO. */
typedef struct {
    FrameHandle front, next;
    bool pending;
} VideoPlane;

static inline bool videoArm(VideoPlane *v, FrameStore *s, bool enable, bool graphicsFlip)
{
    if (v->pending) return false;
    FrameHandle h = enable ? frameAcquireLatest(s,VIDEO,DISPLAY_READER) : (FrameHandle){0};
    const FrameInfo *f = frameInfo(s,h);
    if (h.generation && (!f || f->format != NV12 || f->width != WIDTH ||
                         f->height != HEIGHT || f->stride != WIDTH)) {
        frameRelease(s,h,DISPLAY_READER);
        h = (FrameHandle){0};
    }
    if (v->front.generation == h.generation && !graphicsFlip) {
        if (h.generation) frameRelease(s,h,DISPLAY_READER);
        return false;
    }
    v->next = h;
    v->pending = true;
    return true;
}

static inline bool videoVsync(VideoPlane *v, FrameStore *s, bool busy)
{
    if (busy || !v->pending) return false;
    bool fresh = v->next.generation && v->next.generation != v->front.generation;
    if (v->front.generation) frameRelease(s,v->front,DISPLAY_READER);
    v->front = v->next;
    v->next = (FrameHandle){0};
    v->pending = false;
    return fresh;
}

static inline void videoReset(VideoPlane *v, FrameStore *s)
{
    if (v->front.generation) frameRelease(s,v->front,DISPLAY_READER);
    if (v->next.generation) frameRelease(s,v->next,DISPLAY_READER);
    *v = (VideoPlane){0};
}
