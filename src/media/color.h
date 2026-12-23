#pragma once
#include <stdint.h>

static inline unsigned byteClamp(int n)
{
    return n < 0 ? 0U : n > 255 ? 255U : (unsigned)n;
}

/* Same limited-range BT.601 matrix as the DSS1 video plane. */
static inline uint32_t yuvToRgb(uint8_t y, uint8_t cb, uint8_t cr)
{
    int a = 298*(y-16), u = cb-128, v = cr-128;
    return byteClamp((a+409*v+128)>>8)<<16 |
           byteClamp((a-100*u-208*v+128)>>8)<<8 | byteClamp((a+516*u+128)>>8);
}
