#pragma once
#include <stdint.h>
#include <stdbool.h>
enum { SCANOUT_BUFFERS = 3 };
enum PresentMode { PRESENT_FIFO, PRESENT_MAILBOX };

static inline uint32_t fifoFence(uint32_t submittedFrames)
{
    return submittedFrames - 1U;
}

static inline bool sequenceReached(uint32_t current, uint32_t target)
{
    return current-target < 0x80000000U;
}
