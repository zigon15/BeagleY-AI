#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { SCANOUT_BUFFERS = 3 };
/* A zero-initialized display channel uses FIFO. */
enum PresentMode { PRESENT_FIFO = 0, PRESENT_MAILBOX };
#define DEFAULT_PRESENT_MODE PRESENT_FIFO
#define DEFAULT_DIRECT_SCALE true

static inline uint32_t fifoFence(uint32_t submittedFrames)
{
    return submittedFrames - 1U;
}

static inline bool sequenceReached(uint32_t current, uint32_t target)
{
    return current-target < 0x80000000U;
}
