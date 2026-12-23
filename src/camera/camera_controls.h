#pragma once

#include <stdbool.h>
#include <stdint.h>

enum CameraAction {
    PROBE_SENSOR, START_CAMERA, STOP_CAMERA, SENSOR_BARS, VIDEO_BARS, RAW_ONLY, VIDEO_GRAY,
    SET_EXPOSURE, SET_GAIN, SET_AUTO, SET_WB, SET_SATURATION, SET_CONTRAST, SET_GAMMA,
    SET_CCM, SET_METER, SET_DPC, SET_NOISE, SET_RESPONSE
};
enum NoiseMode { NOISE_OFF, NOISE_MINIMAL, NOISE_LOW, NOISE_MEDIUM, NOISE_HIGH, NOISE_AUTO };
/* Preserve the original SET_DPC 0/1 values for off and TI's unscaled curve. */
enum DpcMode { DPC_OFF, DPC_HIGH, DPC_MEDIUM, DPC_LOW, DPC_AUTO };
enum Response { RESPONSE_NORMAL, RESPONSE_FAST };
enum FitPhase { FIT_IDLE, FIT_MANUAL, FIT_ACQUIRE, FIT_TRACK, FIT_LIMIT, FIT_WAIT_WB };
enum {
    AUTO_EXPOSURE = 1, AUTO_GAIN = 2, AUTO_WB = 4,
    AUTO_ALL = AUTO_EXPOSURE | AUTO_GAIN | AUTO_WB,
    GAIN_ONE = 256, WB_ONE = 512,
    EXPOSURE_MIN = 20, EXPOSURE_MAX = 33250, GAIN_MAX = 10,
    WB_MIN = 50, WB_MAX = 400, SATURATION_MAX = 200,
    CONTRAST_MIN = 50, CONTRAST_MAX = 150, GAMMA_MIN = 50, GAMMA_MAX = 200
};

typedef struct {
    unsigned automatic, exposure, gain; /* microseconds, Q8 analog gain */
    unsigned red, green, blue;          /* Q9 gains on the RGGB sites */
    unsigned saturation, contrast, gamma; /* percentages of the TI profile */
    bool ccm, h3a;
    uint8_t dpc; /* enum DpcMode */
    bool fast;
    unsigned noise;
} CameraSettings;

typedef struct {
    unsigned luma, clipped, neutral, usec; /* Y code, permille, window count, elapsed */
    bool h3a;
} CameraReading;

static inline CameraSettings cameraDefaults(bool bars)
{
    return (CameraSettings){
        .automatic=bars ? 0 : AUTO_ALL, .exposure=10000, .gain=GAIN_ONE,
        .red=WB_ONE, .green=WB_ONE, .blue=WB_ONE,
        .saturation=100, .contrast=100, .gamma=100, .ccm=!bars,
        .dpc=bars ? DPC_OFF : DPC_AUTO, .fast=!bars, .noise=NOISE_OFF
    };
}

/* Three 9-bit percentages fit in the original single-word command argument.
 * Zero selects auto; a manual exposure or gain locks only that parameter. */
static inline unsigned packWhite(unsigned r, unsigned g, unsigned b)
{
    return r | (g<<9) | (b<<18);
}

static inline bool cameraSetting(CameraSettings *s, enum CameraAction action, unsigned value)
{
    switch (action) {
    case SET_AUTO:
        if (value > 1) return false;
        s->automatic = value ? AUTO_ALL : 0;
        break;
    case SET_EXPOSURE:
        if (!value) s->automatic |= AUTO_EXPOSURE;
        else {
            if (value < EXPOSURE_MIN || value > EXPOSURE_MAX) return false;
            s->exposure = value;
            s->automatic &= ~AUTO_EXPOSURE;
        }
        break;
    case SET_GAIN:
        if (!value) s->automatic |= AUTO_GAIN;
        else {
            if (value > GAIN_MAX) return false;
            s->gain = value*GAIN_ONE;
            s->automatic &= ~AUTO_GAIN;
        }
        break;
    case SET_WB:
        if (!value) s->automatic |= AUTO_WB;
        else {
            unsigned r = value&511, g = (value>>9)&511, b = value>>18;
            if (r < WB_MIN || g < WB_MIN || b < WB_MIN ||
                r > WB_MAX || g > WB_MAX || b > WB_MAX) return false;
            s->red = (r*WB_ONE+50)/100;
            s->green = (g*WB_ONE+50)/100;
            s->blue = (b*WB_ONE+50)/100;
            s->automatic &= ~AUTO_WB;
        }
        break;
    case SET_SATURATION:
        if (value > SATURATION_MAX) return false;
        s->saturation = value;
        break;
    case SET_CONTRAST:
        if (value < CONTRAST_MIN || value > CONTRAST_MAX) return false;
        s->contrast = value;
        break;
    case SET_GAMMA:
        if (value < GAMMA_MIN || value > GAMMA_MAX) return false;
        s->gamma = value;
        break;
    case SET_CCM:
        if (value > 1) return false;
        s->ccm = value;
        break;
    case SET_METER:
        if (value > 1) return false;
        s->h3a = value;
        break;
    case SET_DPC:
        if (value > DPC_AUTO) return false;
        s->dpc = value;
        break;
    case SET_NOISE:
        if (value > NOISE_AUTO || value == NOISE_MINIMAL) return false;
        s->noise = value;
        break;
    case SET_RESPONSE:
        if (value > RESPONSE_FAST) return false;
        s->fast = value == RESPONSE_FAST;
        s->automatic = AUTO_ALL;
        break;
    default: return false;
    }
    return true;
}
