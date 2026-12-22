#pragma once

#include "render.h"
#include <string.h>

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
    if (r->sample.diagnostics) {
        uint32_t *v = r->stats.value;
        v[DIRTY_SPANS] += count;
        v[color == MIXED_SPAN ? MIXED_SPANS : color ? SOLID_SPANS : BLACK_SPANS] += count;
        ++v[RESTORE_RUNS];
        v[FB_WRITE] += pixels * 4;
        if (color == MIXED_SPAN) v[BG_READ] += pixels * 4;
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
