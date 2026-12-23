#pragma once
#include "geometry.h"
#include "frame.h"
#include "camera_controls.h"
#include "imx219.h"

/* IMX219 1080p AEWB grid from TI's linear_10b profile. H3A SUM_ONLY emits
 * eight 16-byte windows followed by a 16-byte unsaturated-count packet.
 * The final row is the black reference, outside the scene statistics. */
enum {
    GRID_X = 32, GRID_Y = 16, GRID_LEFT = 32, GRID_TOP = 2,
    WINDOW_W = 58, WINDOW_H = 64, GRID_STEP = 4, SUM_SHIFT = 2,
    GRID_COUNT = GRID_X*GRID_Y,
    H3A_SAMPLES = ((WINDOW_W+GRID_STEP-1)/GRID_STEP)*((WINDOW_H+GRID_STEP-1)/GRID_STEP),
    H3A_DIVISOR = H3A_SAMPLES>>SUM_SHIFT,
    H3A_BYTES = (GRID_Y+1)*GRID_X/8*9*16
};
_Static_assert(GRID_X%16 == 0 && H3A_DIVISOR*1023 <= UINT16_MAX, "H3A row alignment and sums");
_Static_assert(GRID_LEFT+GRID_X*WINDOW_W <= WIDTH && GRID_TOP+GRID_Y*WINDOW_H <= HEIGHT,
               "camera metering grid");

typedef struct {
    unsigned ySum, red, green, blue, neutral, clipped;
} Meter;

static inline unsigned limit(unsigned x, unsigned low, unsigned high)
{
    return x < low ? low : x > high ? high : x;
}

static inline unsigned subtractBlack(unsigned x)
{
    return x > 64 ? x-64 : 0;
}

static inline void addSite(Meter *m, unsigned red, unsigned gr, unsigned gb, unsigned blue)
{
    if (red >= 936 || gr >= 936 || gb >= 936 || blue >= 936) {
        ++m->clipped;
        return;
    }
    unsigned g = (gr+gb+1)/2;
    /* Ignore noise, hard edges and strongly colored areas. Weight accepted
     * windows by their intensity so shadow noise has little influence. */
    if (g < 24 || red < 10 || blue < 10 || gr > 2*gb || gb > 2*gr ||
        red*4 < g || blue*4 < g || red > 2*g || blue > 2*g) return;
    m->red += red;
    m->green += g;
    m->blue += blue;
    ++m->neutral;
}

static inline bool meterH3a(Meter *m, const uint16_t *data)
{
    Meter result = {0};
    unsigned green = 0;
    for (unsigned i = 0; i < GRID_COUNT; ++i) {
        const uint16_t *p = data+(i+i/8)*8;
        unsigned v[4];
        for (unsigned j = 0; j < 4; ++j) {
            if (p[j] > 1023*H3A_DIVISOR) return false;
            v[j] = (p[j]+H3A_DIVISOR/2)/H3A_DIVISOR;
        }
        green += v[1]+v[2];
        addSite(&result,v[0],v[1],v[2],v[3]);
    }
    if (!green) return false;
    *m = result;
    return true;
}

static inline void meterRaw(Meter *m, FrameStore *frames, FrameHandle h, const FrameInfo *f)
{
    for (unsigned row = 0; row < GRID_Y; ++row) {
        unsigned y = GRID_TOP+row*WINDOW_H+WINDOW_H/2;
        const uint8_t *p = frameReadRange(frames,h,y*f->stride,2*f->stride);
        for (unsigned col = 0; col < GRID_X; ++col) {
            unsigned x = GRID_LEFT+col*WINDOW_W+(WINDOW_W/2 & ~1U);
            unsigned v[4];
            for (unsigned k = 0; k < 4; ++k) {
                const uint8_t *q = p+(k/2)*f->stride+2*(x+k%2);
                v[k] = subtractBlack((q[0] | (q[1]<<8)) & 1023);
            }
            addSite(m,v[0],v[1],v[2],v[3]);
        }
    }
}

/* Called by the sole producer after VISS completion, before processing the
 * next capture. Match source IDs even if a conversion was skipped. */
static inline bool meterFrame(Meter *m, CameraReading *reading, FrameStore *frames,
                              unsigned id, const uint16_t *stats)
{
    FrameHandle video = frameAcquireLatest(frames,VIDEO,PROCESSOR);
    FrameHandle raw = frameAcquireLatest(frames,RAW_CAPTURE,PROCESSOR);
    const FrameInfo *v = frameInfo(frames,video), *r = frameInfo(frames,raw);
    bool ok = v && r && v->id == id && r->id == id &&
              v->format == NV12 && r->format == RGGB10 &&
              v->width == WIDTH && r->width == WIDTH && v->height == HEIGHT && r->height == HEIGHT;
    if (ok) {
        *m = (Meter){0};
        reading->h3a = stats && meterH3a(m,stats);
        if (!reading->h3a) meterRaw(m,frames,raw,r);
        /* Close the exposure loop on the actual tone-mapped Y output.
         * Only sixteen luma rows need cache maintenance. */
        for (unsigned row = 0; row < GRID_Y; ++row) {
            unsigned y = GRID_TOP+row*WINDOW_H+WINDOW_H/2;
            const uint8_t *line = frameReadRange(frames,video,y*v->stride,WIDTH);
            for (unsigned col = 0; col < GRID_X; ++col)
                m->ySum += line[GRID_LEFT+col*WINDOW_W+WINDOW_W/2];
        }
        reading->luma = (m->ySum+GRID_COUNT/2)/GRID_COUNT;
        reading->clipped = (m->clipped*1000+GRID_COUNT/2)/GRID_COUNT;
        reading->neutral = m->neutral;
    }
    if (raw.generation) frameRelease(frames,raw,PROCESSOR);
    if (video.generation) frameRelease(frames,video,PROCESSOR);
    return ok;
}

/* The sensor may already be exposing the next frame when the completed
 * one reaches VISS. Keep measuring and adjusting WB while exposure settles. */
enum { SENSOR_INTERVAL = 3, STABLE_FRAMES = 3 };
typedef struct {
    uint64_t startUs;
    uint32_t startFrame, lastWrite;
    unsigned stable, phase, elapsedMs, elapsedFrames;
    bool pending, excursion, wasLimited;
} CameraFit;

static inline void startFit(CameraFit *fit, uint64_t now, uint32_t frame, bool automatic)
{
    *fit = (CameraFit){.startUs=now, .startFrame=frame,
                       .phase=automatic ? FIT_ACQUIRE : FIT_MANUAL};
}

static inline unsigned distance(unsigned a, unsigned b)
{
    return a > b ? a-b : b-a;
}

static inline unsigned smoothWhite(unsigned old, unsigned target, bool acquire, bool fast)
{
    int delta = (int)target-(int)old;
    if (delta < 8 && delta > -8) return old;
    int step = delta/(acquire ? (fast ? 2 : 4) : 8);
    int cap = acquire && fast ? 256 : 96;
    return (unsigned)((int)old + (step > cap ? cap : step < -cap ? -cap : step));
}

static inline unsigned exposureRatio(const CameraReading *r, bool acquire, bool fast)
{
    /* Y is limited-range and gamma encoded. Blend the brightness ratio
     * with its square for large steps, then track gently near Y=112. */
    unsigned ratio = 256;
    if (distance(r->luma,112) > 6) {
        if (acquire) {
            unsigned q = 96*256/limit(r->luma > 16 ? r->luma-16 : 0,1,219);
            ratio = limit((q+q*q/256)/2,fast ? 64 : 128,fast ? 1024 : 512);
        } else {
            ratio = limit(368-r->luma,208,304);
        }
    }
    if (r->clipped > 50 && ratio > 240) ratio = 240;
    else if (r->clipped > 20 && ratio > 256) ratio = 256;
    return ratio;
}

static inline void adjustExposure(CameraSettings *s, unsigned ratio)
{
    bool shutter = s->automatic & AUTO_EXPOSURE, gain = s->automatic & AUTO_GAIN;
    if (ratio == 256) return;
    if (shutter && gain) {
        uint32_t total = ((uint64_t)s->exposure*s->gain*ratio+128)/256;
        s->exposure = limit((total+GAIN_ONE/2)/GAIN_ONE,EXPOSURE_MIN,EXPOSURE_MAX);
        s->gain = limit((total+s->exposure/2)/s->exposure,GAIN_ONE,GAIN_MAX*GAIN_ONE);
    } else if (shutter) {
        s->exposure = limit((s->exposure*ratio+128)/256,EXPOSURE_MIN,EXPOSURE_MAX);
    } else if (gain) {
        s->gain = limit((s->gain*ratio+128)/256,GAIN_ONE,GAIN_MAX*GAIN_ONE);
    }
}

static inline bool sensorChanged(const CameraSettings *old, const CameraSettings *next)
{
    return exposureLines(old->exposure) != exposureLines(next->exposure) ||
           gainCode(old->gain) != gainCode(next->gain);
}

static inline void adjustCamera(CameraFit *fit, CameraSettings *s, const Meter *m,
                                const CameraReading *r, uint32_t frame, uint64_t now)
{
    if (!s->automatic) return;
    bool ae = s->automatic & (AUTO_EXPOSURE|AUTO_GAIN);
    bool wb = s->automatic & AUTO_WB;
    bool valid = wb && m->neutral >= GRID_COUNT/16 && m->red && m->blue;
    unsigned red = valid ? limit(WB_ONE*m->green/m->red,WB_ONE/2,WB_ONE*4) : s->red;
    unsigned blue = valid ? limit(WB_ONE*m->green/m->blue,WB_ONE/2,WB_ONE*4) : s->blue;
    bool whiteOK = !wb || (valid && distance(s->red,red) <= red/24 &&
        distance(s->blue,blue) <= blue/24 && distance(s->green,WB_ONE) <= WB_ONE/24);
    bool exposureOK = !ae || (distance(r->luma,112) <= 6 && r->clipped <= 50);
    if (fit->pending && frame-fit->lastWrite >= SENSOR_INTERVAL) fit->pending = false;

    bool tracking = fit->phase == FIT_TRACK || fit->phase == FIT_LIMIT;
    bool large = (ae && (distance(r->luma,112) >= 24 || r->clipped > 100)) ||
                 (valid && (distance(red,s->red) > red/4 || distance(blue,s->blue) > blue/4));
    /* A flash or one unusual metering sample shouldn't send a settled
     * camera through a fourfold correction. Confirm the change once. */
    if (tracking && !fit->pending && large && !fit->excursion) {
        fit->excursion = true;
        return;
    }
    fit->excursion = large && !fit->pending;
    bool acquire = !tracking || (large && !fit->pending);
    if (valid) {
        s->red = smoothWhite(s->red,red,acquire,s->fast);
        s->green = smoothWhite(s->green,WB_ONE,acquire,s->fast);
        s->blue = smoothWhite(s->blue,blue,acquire,s->fast);
    }
    bool changed = false;
    if (ae && !fit->pending) {
        CameraSettings old = *s;
        adjustExposure(s,exposureRatio(r,acquire,s->fast));
        changed = sensorChanged(&old,s);
    }
    /* A scene remaining too dark at maximum gain is limited, not converged.
     * Don't restart its timer on every frame at the same physical limit. */
    bool limited = !exposureOK && !changed && !fit->pending;
    if (tracking && ((acquire && (changed || (valid && !whiteOK))) ||
                     (!fit->pending && (limited != (fit->phase == FIT_LIMIT))))) {
        startFit(fit,now,frame-1,true);
        tracking = false;
    }
    if (changed) {
        fit->pending = true;
        fit->lastWrite = frame;
    }
    if (tracking) return;
    fit->phase = wb && !valid && !limited ? FIT_WAIT_WB : FIT_ACQUIRE;
    if (fit->pending || (!whiteOK && !(limited && !valid))) {
        fit->stable = 0;
        return;
    }
    if (limited != fit->wasLimited) fit->stable = 0;
    fit->wasLimited = limited;
    if (++fit->stable >= STABLE_FRAMES) {
        fit->phase = limited ? FIT_LIMIT : FIT_TRACK;
        fit->elapsedMs = (unsigned)((now-fit->startUs)/1000);
        fit->elapsedFrames = frame-fit->startFrame;
    }
}
