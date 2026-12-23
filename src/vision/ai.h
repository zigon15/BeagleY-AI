#pragma once
#include "cpu_load.h"
#include "network.h"

enum { AI_CLIENT = 5, AI_INPUT = 512, AI_OUTPUT = 128, AI_CLASSES = 32 };
enum { YOLO_INPUT = 416, YOLO_HEIGHT = 234, YOLO_ROWS = 200, YOLO_CLASSES = 80, MAX_BOXES = 16 };
enum { TOP_CLASSES = 10, MODEL_PERCENT = 1, DEFAULT_BOX_PERCENT = 50, FULL_SCORE = 10000 };
typedef struct {
    uint16_t left, top, right, bottom;
    uint16_t category, score; /* confidence in hundredths of a percent */
} Detection;

/* Protected by the same frame loan as the downscaled camera pixels.
 * WKUP can draw an older result without racing the next DSP inference. */
typedef struct {
    uint32_t count;
    Detection boxes[MAX_BOXES];
    uint16_t scores[YOLO_CLASSES]; /* strongest valid box per class, including hidden boxes */
} YoloOverlay;

/* Boxes are sorted on the DSP. Filter here so a CLI change also applies
 * to an already published image, without changing the model or ranking. */
static inline unsigned visibleBoxes(const YoloOverlay *overlay, unsigned percent)
{
    unsigned i = 0;
    while (i < overlay->count && i < MAX_BOXES && overlay->boxes[i].score >= percent*100) ++i;
    return i;
}

/* Rank nonzero scores or pixel counts, breaking ties by class ID. */
static inline unsigned topClasses(const uint16_t *values, unsigned classes, unsigned *indices)
{
    unsigned n = 0;
    for (unsigned id = 0; id < classes; ++id) {
        if (!values[id]) continue;
        unsigned j = n;
        while (j && values[indices[j-1]] < values[id]) {
            if (j < TOP_CLASSES) indices[j] = indices[j-1];
            --j;
        }
        if (j < TOP_CLASSES) indices[j] = id;
        if (n < TOP_CLASSES) ++n;
    }
    return n;
}
enum { AI_TRIALS = 10 };
#define AI_BAR_CHECKSUM UINT32_C(0xda1d148c)

/* Single writer (C75), independent readers (plot and CLI). The generation
 * in the frame pool controls image ownership, even if a sample is missed. */
typedef struct {
    uint32_t id, timestamp, prepUs, inferenceUs, latencyUs, fps10;
    uint32_t prepTotal, inferenceTotal, latencyTotal, finished, checksum;
    uint32_t detections;
} AiSample;

typedef struct {
    volatile uint32_t state, failedAt, skipped, busy, initUs, cachedBytes, uncachedBytes;
    volatile int32_t error;
    volatile uint32_t model, count;
    AiSample sample[2];
    CpuFeed cpu;
    volatile uint32_t benchRequest, benchDone, benchUs, checksum, matches;
    volatile uint32_t reportReady;
    char report[1280];
} AiReport;

static inline uint32_t aiRead(const AiReport *r, AiSample *result)
{
    uint32_t n;
    do {
        n = r->count;
        sharedFence();
        *result = r->sample[n&1];
        sharedFence();
    } while (n != r->count);
    return n;
}

static inline const char *aiStage(unsigned stage)
{
    static const char *const names[] = {
        "boot", "idle", "DRU", "model", "memory", "TIDL init", "ready", "inference", "failed"
    };
    return stage <= AI_FAILED ? names[stage] : "unknown";
}
