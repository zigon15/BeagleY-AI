#include "rgb.h"
#include "color.h"
#include <string.h>

/* Keep the series contiguous for plotLine. Extend the GTC low word using
 * differences between successive captures, even across a counter wrap. */
static void record(RgbHistory *s, const FrameInfo *f, const uint32_t *sum, uint32_t hz)
{
    uint64_t now = s->count ? s->ticks[s->count-1]+(uint32_t)(f->timestamp-s->timestamp) : 0;
    unsigned first = s->count == RGB_HISTORY ? 1 : 0;
    while (first < s->count && now-s->ticks[first] > (uint64_t)RGB_SECONDS*hz) ++first;
    s->count -= first;
    if (first) {
        memmove(s->ticks,s->ticks+first,s->count*sizeof(*s->ticks));
        for (unsigned ch = 0; ch < RGB_CHANNELS; ++ch)
            memmove(s->means[ch],s->means[ch]+first,s->count*sizeof(float));
    }
    s->ticks[s->count] = now;
    for (unsigned ch = 0; ch < RGB_CHANNELS; ++ch)
        s->means[ch][s->count] = (float)sum[ch]/RGB_SAMPLES;
    ++s->count;
    float scale = -1.0f/hz;
    for (unsigned j = 0; j < s->count; ++j)
        s->seconds[j] = (float)(now-s->ticks[j])*scale;
    s->timestamp = f->timestamp;
    s->id = f->id;
}

bool rgbUpdate(RgbHistory *s, FrameStore *frames, SceneClock clock)
{
    if (!clock.hz || frames->bank[VIDEO].latest == s->generation) return false;
    FrameHandle h = frameAcquireLatest(frames,VIDEO,APPLICATION);
    if (!h.generation) return false;
    const FrameInfo *info = frameInfo(frames,h);
    if (!info || info->format != NV12 || info->width != WIDTH || info->height != HEIGHT ||
        h.generation == s->generation) {
        frameRelease(frames,h,APPLICATION);
        return false;
    }
    FrameInfo f = *info;
    uint32_t sum[RGB_CHANNELS] = {0}, row[RGB_COLS];
    uint32_t (*timer)(void) = clock.sample ? clock.now : NULL;
    uint32_t start = timer ? timer() : 0, convert = 0;
    memset(s->bins,0,sizeof(s->bins));
    /* Read the frame once, invalidating just the sampled Y and UV rows.
     * Staging 120 pixels keeps profiling calls outside the pixel loops. */
    for (unsigned j = 0; j < RGB_ROWS; ++j) {
        uint32_t before = timer ? timer() : 0;
        unsigned y = 4+16*j;
        const uint8_t *luma = frameReadRange(frames,h,y*f.stride,WIDTH);
        const uint8_t *uv = frameReadRange(frames,h,(HEIGHT+y/2)*f.stride,WIDTH);
        for (unsigned i = 0; i < RGB_COLS; ++i) {
            unsigned x = 8+16*i;
            row[i] = yuvToRgb(luma[x],uv[x],uv[x+1]);
        }
        if (timer) convert += timer()-before;
        for (unsigned i = 0; i < RGB_COLS; ++i) {
            for (unsigned ch = 0; ch < RGB_CHANNELS; ++ch) {
                unsigned value = (row[i]>>(16-8*ch))&255;
                ++s->bins[ch][value];
                sum[ch] += value;
            }
        }
    }
    frameRelease(frames,h,APPLICATION);
    s->generation = h.generation;
    record(s,&f,sum,clock.hz);
    if (timer) {
        clock.sample->ticks[RGB_CONVERT] = convert;
        clock.sample->ticks[RGB_BINS] = timer()-start-convert;
    }
    return true;
}
