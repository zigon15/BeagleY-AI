#pragma once
#include "geometry.h"
#include "frame.h"
#include <string.h>

/* Independent RGB and limited-range BT.601 NV12 references, in the same
 * order as the sensor's test bars. Every edge falls on a chroma boundary. */
enum { BAR_COUNT = 8, BAR_WIDTH = WIDTH/BAR_COUNT };
_Static_assert(WIDTH % (2*BAR_COUNT) == 0 && HEIGHT % 2 == 0, "whole NV12 samples");

static inline uint32_t rgbBar(unsigned i)
{
    static const uint32_t rgb[BAR_COUNT] = {
        0xffffff,0xffff00,0x00ffff,0x00ff00,0xff00ff,0xff0000,0x0000ff,0
    };
    return rgb[i];
}

/* Width must be a multiple of 2*BAR_COUNT and height must be even. */
static inline void nv12PatternSize(uint8_t *pixels, bool gray, unsigned width, unsigned height)
{
    static const uint8_t bars[BAR_COUNT][3] = {
        {235,128,128},{210,16,146},{170,166,16},{145,54,34},
        {106,202,222},{81,90,240},{41,240,110},{16,128,128}
    };
    uint8_t *uv = pixels + width*height;
    for (unsigned x = 0; x < width; ++x) {
        const uint8_t *bar = bars[x/(width/BAR_COUNT)];
        pixels[x] = gray ? 16+(219*x+(width-1)/2)/(width-1) : bar[0];
        uv[x] = gray ? 128 : bar[1+(x&1)];
    }
    for (unsigned y = 1; y < height; ++y) memcpy(pixels+y*width,pixels,width);
    for (unsigned y = 1; y < height/2; ++y) memcpy(uv+y*width,uv,width);
}

static inline void nv12Pattern(uint8_t *pixels, bool gray)
{
    nv12PatternSize(pixels,gray,WIDTH,HEIGHT);
}

/* Sample the same eight locations before and after VISS. Keep the complete
 * RAW words so a shift in the receiver's 16-bit unpacking stays visible. */
typedef struct {
    uint32_t rawId, videoId, generation;
    uint16_t bayer[BAR_COUNT][4];
    uint8_t yuv[BAR_COUNT][3];
    bool haveRaw, haveVideo;
} BarSamples;

static inline void sampleBars(FrameStore *s, BarSamples *samples)
{
    _Static_assert(HEIGHT%4 == 0 && BAR_WIDTH%4 == 0, "even RGGB sample origins");
    *samples = (BarSamples){0};
    FrameHandle raw = frameAcquireLatest(s,RAW_CAPTURE,DIAGNOSTIC);
    FrameHandle video = frameAcquireLatest(s,VIDEO,DIAGNOSTIC);
    const FrameInfo *f = frameInfo(s,raw);
    if (f && f->format == RGGB10 && f->width == WIDTH && f->height == HEIGHT) {
        const uint8_t *p = frameReadRange(s,raw,(HEIGHT/2)*f->stride,2*f->stride);
        for (unsigned i = 0; i < BAR_COUNT; ++i) {
            unsigned x = i*BAR_WIDTH+BAR_WIDTH/2;
            for (unsigned j = 0; j < 4; ++j) {
                const uint8_t *v = p+(j/2)*f->stride+2*(x+j%2);
                samples->bayer[i][j] = v[0] | (v[1]<<8);
            }
        }
        samples->rawId = f->id;
        samples->haveRaw = true;
    }
    if (raw.generation) frameRelease(s,raw,DIAGNOSTIC);
    f = frameInfo(s,video);
    if (f && f->format == NV12 && f->width == WIDTH && f->height == HEIGHT) {
        const uint8_t *y = frameReadRange(s,video,(HEIGHT/2)*f->stride,WIDTH);
        const uint8_t *uv = frameReadRange(s,video,(HEIGHT+HEIGHT/4)*f->stride,WIDTH);
        for (unsigned i = 0; i < BAR_COUNT; ++i) {
            unsigned x = i*BAR_WIDTH+BAR_WIDTH/2;
            samples->yuv[i][0] = y[x];
            samples->yuv[i][1] = uv[x];
            samples->yuv[i][2] = uv[x+1];
        }
        samples->generation = video.generation;
        samples->videoId = f->id;
        samples->haveVideo = true;
    }
    if (video.generation) frameRelease(s,video,DIAGNOSTIC);
}
