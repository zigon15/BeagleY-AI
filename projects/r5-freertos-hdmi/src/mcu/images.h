#pragma once

#include "color.h"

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
        unsigned sy = (y-top)*sh/h;
        sy = d->crop.y + ((d->flags & FLIP_Y) ? sh-1-sy : sy);
        unsigned pos = (t->clip.y+y)*WIDTH + t->clip.x+x0;
        markRow(t,pos,x1-x0);
        if (f->format == XRGB8888 && sw == (unsigned)w && !(d->flags & FLIP_X) &&
            d->opacity == 255 && !t->alpha) {
            memcpy(t->pixels+pos,p+sy*f->stride+4*(d->crop.x+x0-left),4*(x1-x0));
            continue;
        }
        for (int x = x0; x < x1; ++x, ++pos) {
            unsigned sx = (x-left)*sw/w;
            sx = d->crop.x + ((d->flags & FLIP_X) ? sw-1-sx : sx);
            uint32_t c = sampleImage(p,f,sx,sy);
            unsigned alpha = ((c>>24)*d->opacity+127)/255;
            if (alpha) shade(t,pos,c & 0xffffff,alpha);
        }
    }
}
