#pragma once
#include "region.h"

enum AiStage { AI_BOOT, AI_IDLE, AI_DMA, AI_MODEL, AI_ALLOC, AI_INIT, AI_RUN, AI_PROCESS, AI_FAILED };
typedef struct {
    void *data;
    size_t bytes;
    uint32_t width, height, channels, channelPitch;
    bool floating;
} Tensor;
typedef struct {
    const void *network, *io;
    size_t networkBytes, ioBytes;
    unsigned width, height, outWidth, outHeight, secondaryWidth;
    bool floatInput, floatOutput, preferLocalOutputs;
    bool (*configure)(void *workingCopy);
} ModelDescriptor;
typedef struct {
    Arena cached, uncached;
    Tensor input, output[2];
    uint32_t outputCount, cachedBytes, uncachedBytes;
    volatile uint32_t *phase; /* optional, visible during non-preemptible calls */
    volatile uint32_t *lastLayer; /* optional diagnostic, never prints from the DSP */
} Inference;

/* One accelerator owner. Tensor storage is borrowed until the next open or
 * close. A model descriptor references immutable, already verified assets. */
int32_t networkOpen(Inference *engine, const ModelDescriptor *model, volatile uint32_t *stage);
int32_t networkClose(Inference *engine);
int32_t networkRun(Inference *engine);
static inline void *networkInput(Inference *engine) { return engine->input.data; }
static inline const void *networkOutput(const Inference *engine, unsigned i)
{
    return i < engine->outputCount ? engine->output[i].data : NULL;
}
