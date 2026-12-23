#pragma once
#include "ai.h"
#include "geometry.h"
#include "color.h"
#include <string.h>

/* Eight adjacent 2x2 blocks share a 16-byte row of chroma. On little-endian
 * C75 the low byte of each halfword is the left luma or the U component.
 * Use the same BT.601 rounding and saturation as yuvToRgb(). */
#ifdef BUILD_C75X
static inline __int8 clamp8(__int8 v)
{
    return __min(__max(v>>8,(__int8)0),(__int8)255);
}
#endif

static inline void previewRow(uint32_t *restrict dst, const uint8_t *row, const uint8_t *uv)
{
#ifdef BUILD_C75X
    _Static_assert(WIDTH%16 == 0,"whole preview vectors");
    for (unsigned x = 0; x < WIDTH; x += 16) {
        __int8 yy = __as_int8(__vload_unpack_int((const __ushort8 *)(row+x)));
        __int8 pair = __as_int8(__vload_unpack_int((const __ushort8 *)(uv+x)));
        __int8 a = 298*((yy & 255)-16)+128;
        __int8 u = (pair & 255)-128, v = (pair>>8)-128;
        __int8 rgb = (clamp8(a+409*v)<<16) | (clamp8(a-100*u-208*v)<<8) | clamp8(a+516*u);
        *(__uint8 *)(dst+x/2) = __as_uint8(rgb) | 0xff000000U;
    }
#else
    for (unsigned x = 0; x < WIDTH; x += 2)
        *dst++ = 0xff000000U | yuvToRgb(row[x],uv[x],uv[x+1]);
#endif
}

/* Make an opaque half-size snapshot before releasing the source to VISS. */
static inline void yoloPreview(uint32_t *restrict dst, const uint8_t *restrict src, unsigned stride)
{
    for (unsigned y = 0; y < HEIGHT/2; ++y) {
        const uint8_t *row = src+2*y*stride;
        const uint8_t *uv = src+(HEIGHT+y)*stride;
        previewRow(dst+y*(WIDTH/2),row,uv);
    }
}

static inline bool checkPreview(void)
{
    uint8_t row[WIDTH], uv[WIDTH];
    uint32_t pixels[WIDTH/2] __attribute__((aligned(32)));
    for (unsigned x = 0; x < WIDTH; ++x) {
        row[x] = (uint8_t)x;
        uv[x] = (uint8_t)(13*x+x/256);
    }
    previewRow(pixels,row,uv);
    for (unsigned x = 0; x < WIDTH; x += 2)
        if (pixels[x/2] != (0xff000000U | yuvToRgb(row[x],uv[x],uv[x+1]))) return false;
    return true;
}

/* OD-8200 already applies non-maximum suppression. Its two float outputs
 * are [x1,y1,x2,y2,score] in model pixels and zero-based COCO class IDs. */
static inline unsigned decodeDetections(const float *rows, const float *classes, YoloOverlay *overlay)
{
    *overlay = (YoloOverlay){0};
    unsigned candidates = 0;
    for (unsigned i = 0; i < YOLO_ROWS; ++i) {
        const float *p = rows+5*i;
        if (!(p[4] >= MODEL_PERCENT/100.0f && p[4] <= 1 && classes[i] >= 0 && classes[i] < YOLO_CLASSES &&
              p[0] < p[2] && p[1] < p[3] && p[2] > 0 && p[3] > 0 &&
              p[0] < YOLO_INPUT && p[1] < YOLO_HEIGHT)) continue;
        unsigned id = (unsigned)classes[i];
        if (classes[i] != id) continue;
        const float scale = (float)WIDTH/YOLO_INPUT;
        int left = p[0] <= 0 ? 0 : (int)(p[0]*scale);
        int top = p[1] <= 0 ? 0 : (int)(p[1]*scale);
        int right = p[2] >= YOLO_INPUT ? WIDTH-1 : (int)(p[2]*scale);
        int bottom = p[3] >= YOLO_HEIGHT ? HEIGHT-1 : (int)(p[3]*scale);
        if (right <= left || bottom <= top) continue;
        ++candidates;
        /* Truncate so a score just below a boundary never rounds up into
         * the next color or qualifies for a higher box threshold. */
        unsigned score = (unsigned)(p[4]*FULL_SCORE);
        if (score > overlay->scores[id]) overlay->scores[id] = score;
        unsigned j = overlay->count;
        while (j && overlay->boxes[j-1].score < score) {
            if (j < MAX_BOXES) overlay->boxes[j] = overlay->boxes[j-1];
            --j;
        }
        if (j < MAX_BOXES) overlay->boxes[j] = (Detection){left,top,right,bottom,id,score};
        if (overlay->count < MAX_BOXES) ++overlay->count;
    }
    return candidates;
}

static inline bool elephantMatch(const Detection *d)
{
    return d->category == 20 && d->score >= 9000 && d->left >= 145 && d->left <= 155 &&
           d->top >= 209 && d->top <= 219 && d->right >= 1442 && d->right <= 1452 &&
           d->bottom >= 974 && d->bottom <= 984;
}
