#pragma once
#include "ai.h"
#include "frame.h"
#include "color.h"
#include "pattern.h"
#include "transform.h"

/* Both models have normalization in the network. SS-8610 takes square
 * RGB. OD-8200 takes top-left aligned 16:9 BGR with gray padding below. */
static inline bool resizeInput(uint8_t *restrict dst, const uint8_t *restrict src, FrameInfo f,
                               unsigned size, unsigned height, bool bgr)
{
    if (!src || !dst || !size || size > AI_INPUT || !height || height > size ||
        f.format != NV12 || !frameBytes(f)) return false;
    const unsigned plane = size*size;
    if (height != size) {
        for (unsigned c = 0; c < 3; ++c)
            memset(dst+c*plane+size*height,114,plane-size*height);
    }
    /* The three tensor planes are 256 KiB apart and map to the same L1D
     * sets. Stage one row locally and stream each channel out separately. */
    uint8_t channels[3][AI_INPUT] __attribute__((aligned(128)));
    uint16_t columns[AI_INPUT];
    for (unsigned x = 0; x < size; ++x)
        columns[x] = imageSample(x,f.width,size);
    for (unsigned y = 0; y < height; ++y) {
        unsigned sy = imageSample(y,f.height,height);
        const uint8_t *row = src+sy*f.stride;
        const uint8_t *uv = src+(f.height+sy/2)*f.stride;
        for (unsigned x = 0; x < size; ++x) {
            unsigned sx = columns[x];
            uint32_t rgb = yuvToRgb(row[sx],uv[sx&~1U],uv[sx|1U]);
            channels[0][x] = rgb>>16;
            channels[1][x] = rgb>>8;
            channels[2][x] = rgb;
        }
        for (unsigned c = 0; c < 3; ++c)
            memcpy(dst+c*plane,channels[bgr ? 2-c : c],size);
        dst += size;
    }
    return true;
}

static inline bool prepareInput(uint8_t *dst, const uint8_t *src, FrameInfo f)
{
    return resizeInput(dst,src,f,AI_INPUT,AI_INPUT,false);
}

static inline bool prepareYolo(uint8_t *dst, const uint8_t *src, FrameInfo f)
{
    return resizeInput(dst,src,f,YOLO_INPUT,YOLO_HEIGHT,true);
}

/* The eight vertical bars resize identically from 16x2 or 1920x1080. */
static inline void prepareBars(uint8_t *tensor)
{
    uint8_t bars[16*3];
    nv12PatternSize(bars,false,16,2);
    prepareInput(tensor,bars,(FrameInfo){16,2,16,NV12,0,0});
}

static inline uint32_t maskChecksum(const uint8_t *labels)
{
    uint32_t result = 2166136261U;
    for (unsigned i = 0; i < AI_OUTPUT*AI_OUTPUT; ++i)
        result = (result^labels[i])*16777619U;
    return result;
}

static inline uint32_t maskColor(unsigned id)
{
    /* ADE20K32 class order. The display plane requires opaque alpha. */
    static const uint32_t palette[AI_CLASSES] = {
        0x85899c,0xc25e51,0x56bbfc,0xb49b78,0x48a15d,0xc7cddb,0x7668b1,0xba69bd,
        0x3495aa,0x92d156,0xb87846,0xd6a9ba,0xff5266,0x9a733f,0x88b9c0,0xffbb45,
        0x516779,0x24c78a,0x9764de,0x1fa0ff,0x3244c7,0x12d0db,0xe77951,0x984563,
        0x657fb3,0xe4a69b,0x347db4,0xabebf7,0x935c7d,0xe1d457,0x6e36d1,0x149787
    };
    return 0xff000000U | palette[id];
}

static inline bool colorMask(uint32_t *pixels, const uint8_t *labels, uint16_t *counts)
{
    _Static_assert(AI_OUTPUT*AI_OUTPUT <= UINT16_MAX, "mask count capacity");
    /* Accumulate locally on C75, then write the uncached result slot once. */
    uint16_t bins[AI_CLASSES] = {0};
    for (unsigned i = 0; i < AI_OUTPUT*AI_OUTPUT; ++i) {
        unsigned id = labels[i];
        if (id >= AI_CLASSES) return false;
        ++bins[id];
        pixels[i] = maskColor(id);
    }
    memcpy(counts,bins,sizeof(bins));
    return true;
}
