#pragma once
#include "camera_controls.h"
#include "noise_profile.h"

/* Higher analog gain makes ordinary noise more likely to trigger DPC.
 * Reduce sensitivity at 2x and 8x; allow 1/8x hysteresis on falling gain. */
static inline unsigned selectDpc(const CameraSettings *s, unsigned previous)
{
    if (s->dpc != DPC_AUTO) return s->dpc;
    if (s->gain >= 8U*GAIN_ONE - (previous == DPC_LOW ? GAIN_ONE/8 : 0)) return DPC_LOW;
    if (s->gain >= 2U*GAIN_ONE - (previous == DPC_LOW || previous == DPC_MEDIUM ? GAIN_ONE/8 : 0))
        return DPC_MEDIUM;
    return DPC_HIGH;
}

/* Keep the VPAC path enabled at low gain in auto mode. Only the threshold
 * scales change at 2x, 4x and 8x; use 1/8x hysteresis on falling gain. */
static inline unsigned selectNoise(const CameraSettings *s, unsigned previous)
{
    if (s->noise != NOISE_AUTO) return s->noise;
    unsigned level = NOISE_MINIMAL;
    for (unsigned boundary = 2; boundary <= 8; boundary *= 2) {
        unsigned threshold = boundary*GAIN_ONE;
        if (previous > level) threshold -= GAIN_ONE/8;
        if (s->gain < threshold) break;
        ++level;
    }
    return level;
}

static inline unsigned thresholdScale(unsigned band, unsigned level)
{
    /* 25/50/75/100% of the sensor-specific threshold scales. */
    return (noiseScale[band]*level+2)/4;
}
