#pragma once

#include "color.h"
#include "transform.h"

/* BT.601 studio range. RAW formats expose the original mosaic for inspection. */
static uint32_t sampleImage(const uint8_t *p, const FrameInfo *f, unsigned x, unsigned y)
{
    const uint8_t *row = p+y*f->stride;
    unsigned v;
    switch (f->format) {
    case ARGB8888:
    case XRGB8888:
        memcpy(&v,row+4*x,4);
        return f->format == ARGB8888 ? v : v | 0xff000000u;
    case RGB565:
        v = row[2*x] | (row[2*x+1]<<8);
        return 0xff000000u | ((v>>11)*255/31<<16) |
               (((v>>5)&63)*255/63<<8) | ((v&31)*255/31);
    case NV12:
    case YUYV: {
        bool nv = f->format == NV12;
        const uint8_t *uv = nv ? p+(f->height+y/2)*f->stride+(x&~1U) : row+2*(x&~1U)+1;
        return 0xff000000u | yuvToRgb(row[nv ? x : 2*x],uv[0],uv[nv ? 1 : 2]);
    }
    default:
        v = f->format == RGGB10 ? ((row[2*x] | (row[2*x+1]<<8)) & 1023)>>2 : row[x];
        return 0xff000000u | v*0x010101u;
    }
}

/* An opaque image can replace a whole panel without first restoring it. */
static bool panelFirst(const Batch *f, const FrameStore *frames)
{
    if (f->commands < 2 || f->cmd[0].op != CAMERA_VIEW || f->cmd[1].op != IMAGE)
        return false;
    const Command *cmd = &f->cmd[1];
    const ImageDraw *d = &cmd->image;
    Canvas c = cmd->canvas;
    bool half = c.y == HEIGHT/2 && c.w == WIDTH/2 && c.h == HEIGHT/2;
    bool full = (d->flags & INDEX_MAP) && !c.y && c.w == WIDTH && c.h == HEIGHT;
    return (d->flags & OPAQUE_IMAGE) && c.surface == SCREEN && !c.x && (half || full) &&
           !d->dest.x && !d->dest.y &&
           d->dest.w == c.w && d->dest.h == c.h && !(d->flags & (FIT|FLIP_X|FLIP_Y)) && d->opacity == 255 &&
           !d->crop.x && !d->crop.y &&
           ((d->flags & INDEX_MAP) ? (d->crop.w == MAP_EDGE && d->crop.h == MAP_EDGE &&
                                       (WIDTH % MAP_EDGE) == 0) :
             (d->crop.w == WIDTH/2 && d->crop.h == HEIGHT/2)) &&
           frameInfo(frames,d->frame)->format == ARGB8888;
}

static void keepPanel(Target *back)
{
    _Static_assert(WIDTH/2 % SPAN_PIXELS == 0, "panel spans");
    for (unsigned y = HEIGHT/2; y < HEIGHT; ++y) {
        unsigned first = y*WIDTH/SPAN_PIXELS;
        unsigned last = first + WIDTH/2/SPAN_PIXELS - 1;
        if ((first>>5) == (last>>5)) {
            back->dirty[first>>5] &= ~((UINT32_MAX << (first&31)) & (UINT32_MAX >> (31-(last&31))));
            continue;
        }
        back->dirty[first>>5] &= ~(UINT32_MAX << (first&31));
        back->dirty[last>>5] &= ~(UINT32_MAX >> (31-(last&31)));
        for (unsigned j = (first>>5)+1; j < (last>>5); ++j) back->dirty[j] = 0;
    }
}

static void drawMask(Brush *t, Target *back, const ImageDraw *d, const FrameStore *frames)
{
    const FrameInfo *f = frameInfo(frames,d->frame);
    const uint8_t *p = frameRead(frames,d->frame);
    /* Both viewports fit a whole number of pixels per pair of labels.
     * At 960 pixels the center on the shared edge belongs to label 2. */
    unsigned w = t->clip.w, h = t->clip.h, first = t->clip.y;
    unsigned run = 2*w/MAP_EDGE;
    _Static_assert(MAP_EDGE >= 2 && MAP_EDGE % 2 == 0, "whole label pairs");
    for (unsigned sy = 0; sy < MAP_EDGE; ++sy) {
        const uint32_t *row = (const uint32_t *)(p+sy*f->stride);
        uint32_t *old = back->mask[sy];
        unsigned top = imageBoundary(sy,MAP_EDGE,h);
        unsigned bottom = imageBoundary(sy+1,MAP_EDGE,h);
        for (unsigned y = top; y < bottom; ++y) markRow(t,(first+y)*WIDTH,w);
        for (unsigned sx = 0; sx < MAP_EDGE; sx += 2) {
            uint32_t a = row[sx], b = row[sx+1];
            if (bottom <= back->intactRows && old[sx] == a && old[sx+1] == b) continue;
            old[sx] = a;
            old[sx+1] = b;
            uint32_t *dst = t->pixels+(first+top)*WIDTH+sx*run/2;
            for (unsigned y = top; y < bottom; ++y) {
                fillPixels(dst,run/2,a);
                fillPixels(dst+run/2,run-run/2,b);
                dst += WIDTH;
            }
            if (t->counts) t->counts[OPAQUE] += run*(bottom-top);
        }
    }
    back->intactRows = h;
    back->mapTop = first;
}

static void drawImage(Brush *t, const ImageDraw *d, const FrameStore *frames)
{
    const FrameInfo *f = frameInfo(frames,d->frame);
    int left = d->dest.x, top = d->dest.y, w = d->dest.w, h = d->dest.h;
    unsigned sw = d->crop.w, sh = d->crop.h;
    if (d->flags & FIT) {
        unsigned nw = h*sw/sh, nh = w*sh/sw;
        if ((unsigned)w > nw) { left += (w-(int)nw)/2; w = nw; }
        else { top += (h-(int)nh)/2; h = nh; }
    }
    int x0 = left < 0 ? 0 : left, x1 = left+w > t->clip.w ? t->clip.w : left+w;
    int y0 = top < 0 ? 0 : top, y1 = top+h > t->clip.h ? t->clip.h : top+h;
    if (x1 <= x0 || y1 <= y0 || !d->opacity) return;
    const uint8_t *p = frameRead(frames,d->frame);
    for (int y = y0; y < y1; ++y) {
        unsigned sy = d->flags & INDEX_MAP ? imageSample(y-top,sh,h) : (y-top)*sh/h;
        sy = d->crop.y + ((d->flags & FLIP_Y) ? sh-1-sy : sy);
        unsigned pos = (t->clip.y+y)*WIDTH + t->clip.x+x0;
        markRow(t,pos,x1-x0);
        if (d->flags == OPAQUE_IMAGE && f->format == ARGB8888 && t->alpha &&
            sw == WIDTH/2 && sw == (unsigned)w && x1-x0 == w && d->opacity == 255) {
            /* Fixed sizes let TI Arm Clang use LDM/STM. Prefetch the next
             * cache lines while the renderer writes the current one. */
            const uint32_t *row = (const uint32_t *)(p+sy*f->stride)+d->crop.x;
            for (unsigned x = 0; x < WIDTH/2; x += SPAN_PIXELS) {
                if (x+3*SPAN_PIXELS < WIDTH/2)
                    __builtin_prefetch(row+x+3*SPAN_PIXELS,0,1);
                memcpy(t->pixels+pos+x,row+x,SPAN_PIXELS*sizeof(*row));
            }
            if (t->counts) t->counts[OPAQUE] += w;
            continue;
        }
        if (f->format == XRGB8888 && !t->alpha &&
            sw == (unsigned)w && !(d->flags & FLIP_X) && d->opacity == 255) {
            memcpy(t->pixels+pos,p+sy*f->stride+4*(d->crop.x+x0-left),4*(x1-x0));
            if (t->counts) t->counts[OPAQUE] += x1-x0;
            continue;
        }
        for (int x = x0; x < x1; ++x, ++pos) {
            unsigned sx = d->flags & INDEX_MAP ? imageSample(x-left,sw,w) : (x-left)*sw/w;
            sx = d->crop.x + ((d->flags & FLIP_X) ? sw-1-sx : sx);
            uint32_t c = sampleImage(p,f,sx,sy);
            unsigned alpha = ((c>>24)*d->opacity+127)/255;
            if (alpha) shade(t,pos,c & 0xffffff,alpha);
        }
    }
}
