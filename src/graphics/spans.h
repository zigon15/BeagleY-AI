#pragma once

#include "render.h"
#include <string.h>

/* Bulk background operations must finish before classification or the next
 * draw. Very short spans keep the R5's inlined stores even in DMA mode. */
static bool backgroundTransfer(Renderer *r, uint32_t *dst, const uint32_t *src,
                               unsigned pixels, unsigned rows, unsigned pitch, uint32_t color)
{
    DmaQueue *q = r->dma;
    if (!q || !q->backend.start || q->policy == TRANSFER_CPU ||
        (pixels & (SPAN_PIXELS-1)) || ((uintptr_t)dst & 63) ||
        (uint64_t)pixels*rows*4 < (q->policy == TRANSFER_AUTO ? q->threshold : 4096)) return false;
    size_t extent = ((size_t)(rows-1)*pitch+pixels)*4;
    DmaTransfer tr = {dst,src,extent,extent,pixels*4,rows,pitch*4,pitch*4,!src,color,false};
    DmaFence fence;
    DmaResult rc = dmaSubmit(q,&tr,&fence);
    if (rc == DMA_PENDING) {
        uint32_t start = r->timer ? r->timer() : 0;
        rc = dmaWait(q,fence,50000);
        if (r->timer) r->sample.ticks[DMA_WAIT] += r->timer()-start;
        if (rc != DMA_DONE) r->copyFailed = true;
    }
    if (rc == DMA_FAULT) r->copyFailed = true;
    return rc == DMA_DONE || r->copyFailed;
}

/* CACHE may start or end halfway through a span. Inspect the complete
 * updated background so a neighboring canvas keeps its original pixels. */
static inline void classify(Renderer *r, unsigned start, unsigned width)
{
    for (unsigned s = start/SPAN_PIXELS; s <= (start+width-1)/SPAN_PIXELS; ++s) {
        const uint32_t *p = r->background + s*SPAN_PIXELS;
        uint32_t color = p[0];
        for (unsigned i = 1; i < SPAN_PIXELS; ++i) {
            if (p[i] != color) {
                color = MIXED_SPAN;
                break;
            }
        }
        /* Opaque camera-overlay panels have bit 31 set. Only the exact
         * sentinel value needs the copy path, even for a uniform span. */
        r->color[s] = color;
    }
}

static inline void markRange(uint32_t *dirty, unsigned first, unsigned last)
{
    unsigned i = first >> 5;
    uint32_t mask = UINT32_MAX << (first & 31);
    while (i < (last >> 5)) {
        dirty[i++] |= mask;
        mask = UINT32_MAX;
    }
    dirty[i] |= mask & (UINT32_MAX >> (31-(last & 31)));
}

static inline void fillPixels(uint32_t *dst, unsigned count, uint32_t color)
{
    while (count >= 8) {
        dst[0] = dst[1] = dst[2] = dst[3] = color;
        dst[4] = dst[5] = dst[6] = dst[7] = color;
        count -= 8;
        dst += 8;
    }
    for (unsigned i = 0; i < count; ++i) dst[i] = color;
}

static inline void restoreRun(Renderer *r, Target *t, unsigned first, unsigned count, uint32_t color)
{
    unsigned offset = first*SPAN_PIXELS, pixels = count*SPAN_PIXELS;
    if (r->copyFailed) return;
    if (r->sample.diagnostics) {
        uint32_t *v = r->stats.value;
        v[DIRTY_SPANS] += count;
        v[color == MIXED_SPAN ? MIXED_SPANS : color ? SOLID_SPANS : BLACK_SPANS] += count;
        ++v[RESTORE_RUNS];
        v[FB_WRITE] += pixels * 4;
        if (color == MIXED_SPAN) v[BG_READ] += pixels * 4;
    }
    if (pixels >= 1024 && r->dma) {
        unsigned row = pixels <= 16368 ? pixels : 4096;
        unsigned rows = pixels/row;
        const uint32_t *src = color == MIXED_SPAN ? r->background+offset : NULL;
        if (backgroundTransfer(r,t->pixels+offset,src,row,rows,row,color)) {
            offset += row*rows;
            pixels -= row*rows;
            if (!pixels || r->copyFailed) return;
        }
    }
    if (color == MIXED_SPAN) {
        /* Keep TI Arm Clang's inlined 64-byte LDM/STM for isolated spans. */
        if (count == 1)
            memcpy(t->pixels+offset,r->background+offset,SPAN_PIXELS*sizeof(uint32_t));
        else
            memcpy(t->pixels+offset,r->background+offset,pixels*sizeof(uint32_t));
    } else {
        fillPixels(t->pixels+offset,pixels,color);
    }
}

static void restore(Renderer *r, Target *t)
{
    if (!t->initialized) {
        if (!backgroundTransfer(r,t->pixels,r->background,WIDTH,HEIGHT,WIDTH,0))
            memcpy(t->pixels,r->background,sizeof(Surface));
        if (r->sample.diagnostics) {
            r->stats.value[BG_READ] += sizeof(Surface);
            r->stats.value[FB_WRITE] += sizeof(Surface);
        }
        memset(t->dirty,0,sizeof(t->dirty));
        t->initialized = true;
        return;
    }
    /* Consume dirty bits in address order. Runs can cross bitmap words. */
    unsigned begin = 0, count = 0;
    uint32_t color = MIXED_SPAN;
    for (unsigned i = 0; i < DIRTY_WORDS; ++i) {
        uint32_t bits = t->dirty[i];
        if (!bits) continue;
        t->dirty[i] = 0;
        while (bits) {
            unsigned span = i*32 + __builtin_ctz(bits);
            bits &= bits-1;
            uint32_t next = r->color[span];
            if (bits) {
                unsigned ahead = i*32 + __builtin_ctz(bits);
                __builtin_prefetch(r->color+ahead,0,1);
                if (r->color[ahead] == MIXED_SPAN)
                    __builtin_prefetch(r->background+ahead*SPAN_PIXELS,0,1);
            }
            if (count && (span != begin+count || color != next)) {
                restoreRun(r,t,begin,count,color);
                count = 0;
            }
            if (!count) {
                begin = span;
                color = next;
            }
            ++count;
        }
    }
    if (count) restoreRun(r,t,begin,count,color);
}
