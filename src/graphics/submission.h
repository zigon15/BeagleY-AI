#pragma once
#include "gfx.h"
#include "profile.h"

/* A single producer fills isolated cached slots. The consumer advances
 * consumed only after all reads (including device reads) have retired. */
typedef struct {
    volatile uint32_t submitted, consumed, startedBatch;
    volatile uint32_t renderUs, queueUs;
    uint32_t submitTime[BATCH_SLOTS];
    FrameSample sample[BATCH_SLOTS];
} GraphicsChannel;

typedef struct {
    volatile uint32_t profileRequest, profileDone, measurement;
    Profile profile;
} ProfileChannel;

typedef struct { Batch data; } __attribute__((aligned(128))) CachedSlot;
