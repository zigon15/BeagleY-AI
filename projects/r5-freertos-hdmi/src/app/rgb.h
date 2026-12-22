#pragma once

#include "gfx.h"
#include "profile.h"

enum { RGB_CHANNELS = 3, RGB_LEVELS = 256, RGB_SECONDS = 10, RGB_HISTORY = 320,
       RGB_COLS = WIDTH/16, RGB_ROWS = (HEIGHT+15)/16, RGB_SAMPLES = RGB_COLS*RGB_ROWS };

typedef struct {
    uint32_t bins[RGB_CHANNELS][RGB_LEVELS];
    float means[RGB_CHANNELS][RGB_HISTORY], seconds[RGB_HISTORY];
    uint64_t ticks[RGB_HISTORY];
    uint32_t generation, timestamp, id;
    unsigned count;
} RgbHistory;

typedef struct {
    uint32_t hz;
    uint32_t (*now)(void);
    FrameSample *sample;
} SceneClock;

/* Returns true only when a new 1080p NV12 capture was sampled. */
bool rgbUpdate(RgbHistory *history, FrameStore *frames, SceneClock clock);
