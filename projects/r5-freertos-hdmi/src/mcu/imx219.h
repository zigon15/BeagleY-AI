#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "camera_controls.h"

/* Pi Camera V2, 24 MHz input. 182.4 Mpix/s / 3448 / 1763 = 30.0 Hz.
 * Center crop of the 3280 x 2464 active array, no mirror or binning. */
typedef bool (*SensorWrite)(uint16_t reg, uint8_t value);
static inline bool sensorPair(SensorWrite write, uint16_t reg, unsigned value)
{
    return write(reg,value>>8) && write(reg+1,value);
}

static inline unsigned exposureLines(unsigned us)
{
    unsigned lines = (us*1824+17240)/34480;
    return lines < 4 ? 4 : lines; /* IMX219 minimum coarse integration */
}

static inline bool sensorExposure(SensorWrite write, unsigned us)
{
    return us >= EXPOSURE_MIN && us <= EXPOSURE_MAX && sensorPair(write,0x015a,exposureLines(us));
}

static inline uint8_t gainCode(unsigned gain)
{
    return 256-(256*GAIN_ONE+gain/2)/gain;
}

static inline bool sensorGain(SensorWrite write, unsigned gain)
{
    return gain >= GAIN_ONE && gain <= GAIN_MAX*GAIN_ONE && write(0x0157,gainCode(gain));
}

static inline bool sensorConfigure(SensorWrite write, bool bars, unsigned exposure, unsigned gain)
{
    static const struct { uint16_t reg; uint8_t value; } setup[] = {
        {0x0100,0},{0x30eb,5},{0x30eb,12},{0x300a,255},{0x300b,255},{0x30eb,5},{0x30eb,9},
        {0x0114,1},{0x0128,0},{0x012a,24},{0x012b,0},
        {0x0301,5},{0x0303,1},{0x0304,3},{0x0305,3},{0x0306,0},{0x0307,57},
        {0x0309,10},{0x030b,1},{0x030c,0},{0x030d,114},
        {0x455e,0},{0x471e,0x4b},{0x4767,0x0f},{0x4750,0x14},{0x4540,0},{0x47b4,0x14},
        {0x4713,0x30},{0x478b,16},{0x478f,16},{0x4793,16},{0x4797,14},{0x479b,14},
        {0x0170,1},{0x0171,1},{0x0172,0},{0x0174,0},{0x0175,0},{0x018c,10},{0x018d,10}
    };
    for (unsigned i = 0; i < sizeof(setup)/sizeof(*setup); ++i)
        if (!write(setup[i].reg,setup[i].value)) return false;
    return sensorPair(write,0x0160,1763) && sensorPair(write,0x0162,3448) &&
           sensorPair(write,0x0164,680) && sensorPair(write,0x0166,2599) &&
           sensorPair(write,0x0168,692) && sensorPair(write,0x016a,1771) &&
           sensorPair(write,0x016c,1920) && sensorPair(write,0x016e,1080) &&
           sensorPair(write,0x0624,1920) && sensorPair(write,0x0626,1080) &&
           sensorPair(write,0x0600,bars ? 2 : 0) && sensorPair(write,0x0158,256) &&
           sensorExposure(write,exposure) && sensorGain(write,gain);
}
